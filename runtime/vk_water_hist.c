// Last frame's finished scene for the water reflections (water.c, XCX_WATER_REFLECTIONS).
// The scene copy the lake and river shaders read is taken before the clouds, the spray and the mist are drawn, so the
// water cannot mirror them from it. The light target holds them when the scene is drawn and the post passes have not
// begun: the first pass into the light target alone, without depth, after the G-buffer (vk_bokeh.c vk_bokeh_pass finds
// the same point: a change to one belongs in the other). As that pass begins, the light target (linear, before bloom
// and the tonemap) is blitted to half size, together with the camera it was drawn with (scene_camera.c). The next
// frame's rewritten water draws read it through a texture of their own (gfx_shader_water adds it to the shader's
// resources with the slot GFX_SLOT_WATER_HIST) and find a hit in it with the matrix from this frame's view to the
// picture's (vk_water_fields, support buffer). It counts only when taken on the previous present, at about the same
// hour, with a camera nearby: a cut, a fast travel or a change of time starts again, fading in over a few frames.
// The picture's smaller level H.lod holds the sky map: the sky's color by world direction (shaders/water_sky.comp), which
// the open sea mirrors where its rays leave the screen. A compute pass makes it from the picture and the scene depth as
// the picture is taken, into H.sky, and a copy puts it into the level, so the water reads both through one texture.
// All of it runs on the render thread, and only while the row is not Off (the sky map only at All water);
// Off gives the images back.
#include <math.h>
#include <string.h>

#include "cfg.h"
#include "host.h"
#include "platform/platform.h"
#include "scene_camera.h"
#include "vk.h"
#include "vk_exec.h"
#include "water.h"
#include "water_sky_spv.h"

#define SCENE_MIN_W 320u
#define SKY_H 45u          // the sky map: the first level this tall or less
#define SKY_DIST 3500.0f   // meters: nothing of the world is drawn this far off
#define SKY_EASE 0.35      // seconds a direction takes to follow the sky (63%)
#define SKY_HOLD 20.0      // seconds a direction off the screen takes to drift to its neighbors' color (63%)
#define SKY_JUMP 100.0     // meters the camera moves between two pictures (a fast travel) after which the sky map starts over
#define SKY_HOURS 0.5      // hours the game's clock moves between two pictures (a change of time) after which it does
#define SKY_SETTLE 3.0     // seconds after a start in which nothing is held
#define SKY_AGAIN 1.5      // seconds after a jump when it takes the light anew: the light follows the clock a second late
#define SKY_HOLD_STEP 0.5  // seconds between its steps: a frame's share is less than a half float can add

static struct {
    int on, told;        // the row's value (vk_water_on), on a game build it was made for
    uint32_t failed_w, failed_h;   // a size whose images could not be made: not tried again until the row changes
    unsigned seen;       // cfg_version when it was read
    VkExecTarget color, depth;
    int gbuf, post;
    VkImage img;
    VmaAllocation mem;
    VkImageView view;
    uint32_t w, h;      // the half size it was made for
    VkSampler samp;
    uint64_t serial, taken;      // presents so far; the one the picture was taken in
    float pic[24];               // the picture's camera (scene_camera.h: view rows, projection rows)
    int pic_ok;
    double eye[3], hour;         // where and when it was taken: the camera's place, the game's hour (below 0: not known)
    float ramp;                  // the weight, rising while the picture stays usable
    uint64_t ramp_serial;
    // the sky map
    int sky_tried, sky_have;   // sky_have: the map holds something
    int again;                 // after a jump: the map takes the light anew at SKY_AGAIN
    uint32_t lod, sw, sh;              // its level in img and its size
    PFN_vkCmdPushDescriptorSetKHR push;
    VkDescriptorSetLayout dsl;
    VkPipelineLayout layout;
    VkPipeline pipe;
    VkSampler near;
    VkImage sky;
    VmaAllocation sky_mem;
    VkImageView sky_view;
    uint64_t sky_ns;    // when the map was last updated
    double sky_age;     // seconds since the map started over
    double hold;        // seconds since the last such step
} H = {.seen = ~0u, .hour = -1};

static int depth32(VkFormat f) { return f == VK_FORMAT_D32_SFLOAT || f == VK_FORMAT_D32_SFLOAT_S8_UINT; }

static void full_barrier(VkCommandBuffer cb) {
    VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                           .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
                           .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
    vkCmdPipelineBarrier2(cb, &di);
}

static void image_free(void) {
    if (H.view) vk_defer_view(H.view);
    if (H.img) vk_defer_image(H.img, H.mem);
    if (H.sky_view) vk_defer_view(H.sky_view);
    if (H.sky) vk_defer_image(H.sky, H.sky_mem);
    H.sky_view = VK_NULL_HANDLE, H.sky = VK_NULL_HANDLE, H.sky_have = 0;
    H.view = VK_NULL_HANDLE, H.img = VK_NULL_HANDLE, H.w = H.h = 0;
}

static int sky_init(void) {
    if (H.sky_tried) return H.pipe != VK_NULL_HANDLE;
    H.sky_tried = 1;
    VkCtx *c = vk_ctx();
    H.push = vk_pipeline_push_fn();
    if (!H.push) goto fail;
    VkDescriptorSetLayoutBinding b[3];
    for (uint32_t i = 0; i < 3; i++)
        b[i] = (VkDescriptorSetLayoutBinding){i, i == 2 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                                                        : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                              1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                           .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR,
                                           .bindingCount = 3, .pBindings = b};
    if (vkCreateDescriptorSetLayout(c->device, &dci, NULL, &H.dsl) != VK_SUCCESS) goto fail;
    VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 80};
    VkPipelineLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                     .pSetLayouts = &H.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
    if (vkCreatePipelineLayout(c->device, &li, NULL, &H.layout) != VK_SUCCESS) goto fail;
    VkSamplerCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_NEAREST,
                              .minFilter = VK_FILTER_NEAREST, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                              .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                              .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    if (vkCreateSampler(c->device, &si, NULL, &H.near) != VK_SUCCESS) goto fail;
    VkShaderModuleCreateInfo mi = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                   .codeSize = sizeof water_sky_spv, .pCode = water_sky_spv};
    VkShaderModule m = VK_NULL_HANDLE;
    if (vkCreateShaderModule(c->device, &mi, NULL, &m) != VK_SUCCESS) goto fail;
    VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                      .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"},
                                      .layout = H.layout};
    if (vkCreateComputePipelines(c->device, VK_NULL_HANDLE, 1, &ci, NULL, &H.pipe) != VK_SUCCESS) H.pipe = VK_NULL_HANDLE;
    vkDestroyShaderModule(c->device, m, NULL);
    if (!H.pipe) goto fail;
    return 1;
fail:
    rt_log("water reflections: the sky map could not be set up: the open sea keeps the game's sky picture where the screen ends");
    if (H.near) vkDestroySampler(c->device, H.near, NULL);
    if (H.layout) vkDestroyPipelineLayout(c->device, H.layout, NULL);
    if (H.dsl) vkDestroyDescriptorSetLayout(c->device, H.dsl, NULL);
    H.near = VK_NULL_HANDLE, H.layout = VK_NULL_HANDLE, H.dsl = VK_NULL_HANDLE;
    return 0;
}

static int image_for(VkCommandBuffer cb, uint32_t w, uint32_t h) {
    if (H.img && H.w == w && H.h == h) return 1;
    image_free();
    VkCtx *c = vk_ctx();
    if (!H.samp) {
        VkSamplerCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_LINEAR,
                                  .minFilter = VK_FILTER_LINEAR, .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
                                  .maxLod = VK_LOD_CLAMP_NONE, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                  .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                  .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
        if (vkCreateSampler(c->device, &si, NULL, &H.samp) != VK_SUCCESS) return H.samp = VK_NULL_HANDLE, 0;
    }
    H.lod = 1;
    while (h >> H.lod > SKY_H) H.lod++;
    H.sw = w >> H.lod, H.sh = h >> H.lod;
    if (!H.sw) H.sw = 1;
    if (!H.sh) H.sh = 1;
    VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
                            .format = VK_FORMAT_R16G16B16A16_SFLOAT, .extent = {w, h, 1}, .mipLevels = H.lod + 1,
                            .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (vmaCreateImage(c->vma, &ii, &ai, &H.img, &H.mem, NULL) != VK_SUCCESS) {
        H.img = VK_NULL_HANDLE;
        return 0;
    }
    VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = H.img,
                                .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = ii.format,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, H.lod + 1, 0, 1}};
    if (vkCreateImageView(c->device, &vi, NULL, &H.view) != VK_SUCCESS) {
        H.view = VK_NULL_HANDLE;
        image_free();
        return 0;
    }
    ii.extent = (VkExtent3D){H.sw, H.sh, 1}, ii.mipLevels = 1;
    ii.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (vmaCreateImage(c->vma, &ii, &ai, &H.sky, &H.sky_mem, NULL) != VK_SUCCESS) H.sky = VK_NULL_HANDLE;
    vi.image = H.sky, vi.subresourceRange.levelCount = 1;
    if (!H.sky || vkCreateImageView(c->device, &vi, NULL, &H.sky_view) != VK_SUCCESS) {
        H.sky_view = VK_NULL_HANDLE;
        image_free();
        return 0;
    }
    VkImageMemoryBarrier2 ib[2] = {{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                                .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = H.img,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, H.lod + 1, 0, 1}}};
    ib[1] = ib[0];
    ib[1].image = H.sky, ib[1].subresourceRange.levelCount = 1;
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 2,
                           .pImageMemoryBarriers = ib};
    vkCmdPipelineBarrier2(cb, &di);
    H.w = w, H.h = h;
    rt_log("water reflections: pictures of %ux%u", w, h);
    return 1;
}

// The minute of the game's day, read once a frame on the thread that presents, where the clock's own checks run
// (day_length.c), for the sky map on the thread that replays. -60: no clock to read.
static int clock_min = -60;
void rt_water_clock(void) {
    if (!__atomic_load_n(&H.on, __ATOMIC_RELAXED)) return;
    double h = rt_day_length_hours();
    __atomic_store_n(&clock_min, h < 0 ? -60 : (int)(h * 60), __ATOMIC_RELAXED);
}

static double clock_hour(void) { return __atomic_load_n(&clock_min, __ATOMIC_RELAXED) / 60.0; }   // below 0: none

static void eye_of(const float *view, double eye[3]) {   // the camera's place, from its view rows
    for (int c = 0; c < 3; c++) {
        eye[c] = 0;
        for (int r = 0; r < 3; r++) eye[c] -= (double)view[r * 4 + c] * view[r * 4 + 3];
    }
}

// Another time or place than the last picture's: neither it nor the sky map fits, and the directions off the screen
// would hold the old sky for as long as SKY_HOLD. The clock is read as a frame is presented, so a change of time can count
// a frame early (SKY_AGAIN covers that, as it does the light's own delay) or late (that frame still reads the old map).
static int elsewhere(const double eye[3], double hour) {
    double moved = 0, turned = fabs(hour - H.hour);
    for (int c = 0; c < 3; c++) moved += (eye[c] - H.eye[c]) * (eye[c] - H.eye[c]);
    return moved > SKY_JUMP * SKY_JUMP || (hour >= 0 && H.hour >= 0 && fmin(turned, 24 - turned) > SKY_HOURS);
}

// The sky map from the picture just taken and the scene depth it was drawn with.
static void sky_update(VkExec *ex) {
    if (!sky_init()) return;
    const VkExecTarget *z = &H.depth;
    VkImageView zv = vk_exec_target_view(z->img, z->format, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_DEPTH_BIT, z->level,
                                         z->base_layer, 1, 0);
    if (!zv) return;
    uint64_t now = plat_now_ns();
    double dt = (double)(now - H.sky_ns) * 1e-9;
    if (dt > 0.1) dt = 0.1;
    H.sky_age = H.sky_have ? H.sky_age + dt : 0;
    float start = H.sky_have ? 0.0f : 1.0f;
    if (H.again && H.sky_age >= SKY_AGAIN) start = 2, H.again = 0;
    H.sky_ns = now;
    float step = 0;
    if ((H.hold += dt) >= SKY_HOLD_STEP) step = (float)(1 - exp(-H.hold / SKY_HOLD)), H.hold = 0;
    if (H.sky_age < SKY_SETTLE) step = (float)(1 - exp(-dt / SKY_EASE));
    const float *f = H.pic;
    float pc[20] = {f[0], f[1], f[2], (float)H.lod, f[4], f[5], f[6], (float)(1 - exp(-dt / SKY_EASE)),
                    f[8], f[9], f[10], start, f[12], f[17], f[14], f[18],
                    f[22], f[23], SKY_DIST, step};
    VkDescriptorImageInfo ii[3] = {{H.near, zv, VK_IMAGE_LAYOUT_GENERAL}, {H.samp, H.view, VK_IMAGE_LAYOUT_GENERAL},
                                   {VK_NULL_HANDLE, H.sky_view, VK_IMAGE_LAYOUT_GENERAL}};
    VkWriteDescriptorSet wr[3];
    for (uint32_t i = 0; i < 3; i++)
        wr[i] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = i,
                                       .descriptorCount = 1,
                                       .descriptorType = i == 2 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                                                                : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                       .pImageInfo = &ii[i]};
    vkCmdBindPipeline(ex->cb, VK_PIPELINE_BIND_POINT_COMPUTE, H.pipe);
    rec_push(H.push, ex->cb, VK_PIPELINE_BIND_POINT_COMPUTE, H.layout, 0, 3, wr);
    vkCmdPushConstants(ex->cb, H.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
    vkCmdDispatch(ex->cb, (H.sw + 7) / 8, (H.sh + 7) / 8, 1);
    full_barrier(ex->cb);
    VkImageCopy cp = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                      .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, H.lod, 0, 1}, .extent = {H.sw, H.sh, 1}};
    vkCmdCopyImage(ex->cb, H.sky, VK_IMAGE_LAYOUT_GENERAL, H.img, VK_IMAGE_LAYOUT_GENERAL, 1, &cp);
    full_barrier(ex->cb);
    ex->recorded += 7;
    vk_exec_draw_new_cb();   // our compute pipeline and descriptors: the next draw binds everything again
    H.sky_have = 1;
}

static void capture(VkExec *ex) {
    const VkExecTarget *t = &H.color;
    uint32_t w = (t->width + 1) / 2, h = (t->height + 1) / 2;
    vk_exec_barrier(ex);
    if (w == H.failed_w && h == H.failed_h) {
        image_free();   // another size's, with its sky
        return;
    }
    if (!image_for(ex->cb, w, h)) {
        rt_log("water reflections: pictures of %ux%u could not be made: the water mirrors without clouds and spray, the sea "
               "without its map of the sky", w, h);
        H.failed_w = w, H.failed_h = h;
        return;
    }
    VkImageBlit r = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, t->level, t->base_layer, 1},
                     .srcOffsets = {{0, 0, 0}, {(int32_t)t->width, (int32_t)t->height, 1}},
                     .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                     .dstOffsets = {{0, 0, 0}, {(int32_t)w, (int32_t)h, 1}}};
    vkCmdBlitImage(ex->cb, t->image, VK_IMAGE_LAYOUT_GENERAL, H.img, VK_IMAGE_LAYOUT_GENERAL, 1, &r, VK_FILTER_LINEAR);
    full_barrier(ex->cb);
    ex->recorded += 3;
    H.taken = H.serial, H.pic_ok = scene_camera_now(H.pic);
    if (!H.pic_ok) return;
    double eye[3], hour = clock_hour();
    eye_of(H.pic, eye);
    if (elsewhere(eye, hour)) H.sky_have = 0, H.again = 1;
    memcpy(H.eye, eye, sizeof eye);
    if (hour >= 0) H.hour = hour;   // a moment without a clock keeps the last one
    if (H.on > 1) sky_update(ex);   // only the open sea reads it
}

// Each pass begin, before any of the pass is recorded (vk_exec.c vk_exec_pass_begin).
void vk_water_hist_pass(VkExec *ex) {
    if (!H.on || H.post) return;
    const VkExecTarget *c = &ex->color[0], *z = &ex->depth;
    if (ex->pass_ncolor >= 5 && z->image && depth32(z->format) && z->width >= SCENE_MIN_W && z->samples <= 1) {
        for (uint32_t i = 0; i < ex->pass_ncolor; i++) {
            const VkExecTarget *t = &ex->color[i];
            if (t->image && t->format == VK_FORMAT_B10G11R11_UFLOAT_PACK32 && t->width == z->width &&
                t->height == z->height && !t->is3d && t->samples <= 1) {
                H.color = *t, H.depth = *z, H.gbuf = 1;
                break;
            }
        }
        return;
    }
    if (H.gbuf && ex->pass_ncolor == 1 && !z->image && c->image == H.color.image) {
        H.post = 1;
        capture(ex);
    }
}

// A rewritten water draw's history texture (bind_resources): the picture, once there is one (the weight is 0 until then).
void vk_water_hist_swap(VkDescriptorImageInfo *d) {
    if (H.view) *d = (VkDescriptorImageInfo){H.samp, H.view, VK_IMAGE_LAYOUT_GENERAL};
}

// The fields (water.h) of a water draw with vertex camera block f; 0: draw the game's own shader. The rotation to the
// picture's view goes through world space in double, and the translation is the difference of the camera positions, so
// coordinates of ten kilometers cancel before they meet a float.
int vk_water_fields(const float *f, float o[WATER_FLOATS]) {
    if (!water_fields(f, o)) return 0;
    double eye[3];
    eye_of(f, eye);
    if (elsewhere(eye, clock_hour())) return 1;   // the scene copy alone, until this frame's picture. Only this draw: H stays
    if (H.sky_have) o[3] = (float)H.lod;   // the sky map holds over a cut
    if (!H.view || !H.pic_ok || H.taken + 1 != H.serial) return 1;   // weight 0: the scene copy alone
    const float *h = H.pic;
    double M[3][3], t[3], turn = 0, move = 0;
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++) {
            M[r][c] = 0;
            for (int k = 0; k < 3; k++) M[r][c] += (double)h[r * 4 + k] * f[c * 4 + k];   // V_pic * transpose(V_now)
        }
    for (int r = 0; r < 3; r++) {
        t[r] = h[r * 4 + 3];
        for (int c = 0; c < 3; c++) t[r] -= M[r][c] * f[c * 4 + 3];
        turn += M[r][r], move += t[r] * t[r];
    }
    if (!(turn > 2.4) || !(move < 20.0 * 20.0)) return 1;   // a cut: more than about 45 degrees or 20 m in one frame
    if (H.ramp_serial != H.serial) {
        H.ramp = H.ramp_serial + 1 == H.serial ? fminf(H.ramp + 0.25f, 1.0f) : 0.25f;
        H.ramp_serial = H.serial;
    }
    o[7] = H.ramp;
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) o[16 + r * 4 + c] = (float)M[r][c];
        o[16 + r * 4 + 3] = (float)t[r];
    }
    o[28] = h[12], o[29] = h[17], o[30] = h[14], o[31] = h[18], o[32] = h[15], o[33] = h[19];
    return 1;
}

// Which water is drawn rewritten now: 0 none, 1 lakes and rivers, 2 the open sea too. Render thread.
int vk_water_on(void) {
    const unsigned ver = cfg_version();
    if (ver == H.seen) return H.on;
    H.seen = ver;
    const char *v = cfg_value("XCX_WATER_REFLECTIONS");
    int on = !strcmp(v, "2") ? 2 : !strcmp(v, "1");   // any other word is the default, off
    if (on && !rt_effects_available()) {   // as the menu grays the row: only 2.0.0's water was checked
        if (!H.told++) rt_log("water reflections: asked for, but this game build is not the 2.0.0 update: off");
        on = 0;
    }
    if (on == H.on) return on;
    rt_log("water reflections: %s", on > 1 ? "all water" : on ? "lakes and rivers" : "off");
    if (!on) image_free();
    H.failed_w = H.failed_h = 0, H.sky_have = 0;
    __atomic_store_n(&H.on, on, __ATOMIC_RELAXED);
    return on;
}

void vk_water_hist_frame(void) {   // every present, in replay order
    H.gbuf = H.post = 0, H.serial++;
    if (vk_water_on()) scene_camera_want_now();
}
