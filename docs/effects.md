# Effects

Five settings change effects the game draws. They are the **Effects** group on the F1 menu's Graphics tab and the
`[graphics]` section of `xcx.ini`. All five apply at once while playing, change no game files and save nothing, and
need game version 2.0.0: on another version the rows stay in the menu, grayed out with "Needs game version 2.0.0.".

| Row | Key | Values | Default |
|---|---|---|---|
| Ambient occlusion | `ao` | `original`, `light`, `medium`, `strong`, `ray` | `original` (*Original*) |
| Bloom | `bloom` | `off`, `soft`, `original`, `strong`, `intense` | `original` (*Original*) |
| Camera rain droplets | `rain_droplets` | `0` (*Off*), `1` (*On*) | `1` |
| Depth of field | `bokeh` | `off`, `horizon`, `vista`, `portrait` | `off` |
| ↳ Sky (while on) | `bokeh_sky` | `0` (*Sharp*), `1` (*Soft*) | `0` |
| ↳ Clouds (while on) | `bokeh_clouds` | `0` (*Sharp*), `1` (*Soft*) | `0` |
| Water reflections | `water_reflections` | `0` (*Off*), `1` (*Lakes and rivers*), `2` (*All water*) | `0` |

At the defaults none of these run: no pass, no copy, no skipped draw. An unknown word means the default; the words
are lowercase, as above.

The game's draws these settings change are recognized by a hash of their guest shader code, and the water's by the
structure of its shaders, so they are found the same way on every continent, indoors and in cities. On another game
version the game's own picture stays (see [Limits](#limits)).

## Ambient occlusion

The soft shading where surfaces meet: in corners, under ledges, between grass clumps and in leaves.

- **Original:** the game's own. It samples only six depth points per pixel and blurs across edges, which gives the
  soft dark halos around characters and grass and a shimmer at a distance.
- **Light:** our own occlusion with a 1 m radius: sharper, in creases only.
- **Medium:** a 4 m radius on half the samples and 1 m on the rest: broad shade under bushes and foliage, with the
  creases kept.
- **Strong:** the 4 m radius on every sample, at the full scene size instead of half: the deepest shade.
- **Screen-space rays** (`ao = ray`) give sharper shadows where objects meet the ground and lighter shade
  than Medium. In a grass field on an RTX 4090 at 2560x1440 they cost about 0.13 ms more per frame than Medium.
  Hidden or off-screen objects cannot cast shade, and thin leaves may flicker as the camera moves.
  This runs on Vulkan compute shaders without requiring hardware ray queries.

![A grassy scene with the game's own ambient occlusion.](images/effects-ao-original.webp)
*Ambient occlusion Original (grass distance 3x)*

![The same scene with Strong ambient occlusion and deeper shade.](images/effects-ao-strong.webp)
*Ambient occlusion Strong (grass distance 3x)*

<details>
<summary>Light and Medium</summary>

![The same scene with Light ambient occlusion.](images/effects-ao-light.webp)
*Ambient occlusion Light (grass distance 3x)*

![The same scene with Medium ambient occlusion.](images/effects-ao-medium.webp)
*Ambient occlusion Medium (grass distance 3x)*

</details>

<details>
<summary>Original and Screen-space rays in a second clearing</summary>

Look at the shade under the bushes in the foreground and around the rock beside the party.

![A grassy clearing with the game's own ambient occlusion.](images/effects-ao-ray-original.webp)
*Ambient occlusion Original (grass distance 3x)*

![The same view with Screen-space rays shading the bushes and the base of the rock.](images/effects-ao-ray.webp)
*Ambient occlusion Screen-space rays (grass distance 3x)*

</details>

There is no Off: the game lets its occlusion take at most about half of the ambient light, so without it the picture
looks the same as Original.

### How it works

`runtime/vk_ao.c`. After the G-buffer, the game draws its occlusion at half size into a two-channel target and blurs
it twice; the lighting pass then reads it. With Light, Medium or Strong, those three draws are skipped and our compute
passes take their place: 16 samples on a spiral disc from the scene depth, oriented by the surface normal
(`shaders/ao_main.comp`), then a depth-aware blur across and down (`shaders/ao_blur.comp`) so the shading doesn't bleed
over edges. Light and Medium write the result into the game's target, where the lighting reads it as before. Strong
works at the scene size, and the lighting pass's binding for that target is pointed at the full-size image instead.

Screen-space rays use the same half-size target and depth-aware blur as Medium. For each sample,
`runtime/shaders/ao_main.comp` reconstructs a position and normal from the depth buffer. It traces six
cosine-weighted rays over the surface hemisphere. Each ray tests up to seven positions against visible
depth, with shorter steps near the origin. The first hit darkens the ambient light according to distance.
The shader treats surfaces as thin layers to limit halos behind foreground objects. It uses no frame history.

Because the game caps occlusion at about half of the ambient light, a better occlusion alone barely shows. All four
custom modes also halve that cap in the lighting programs (a copy of their constants, bound in place of the
game's), which is what makes bushes, plants and corners read darker. In direct sunlight the change stays small, since
occlusion only darkens ambient light.

## Bloom

The glow around bright light: the sun, lamps, glowing parts. The game blurs the bright parts of the picture at three
sizes and adds them up with fixed weights before adding the glow to the scene.

- **Off:** no glow.
- **Soft:** half the game's glow, for a clearer picture (above all with HDR on).
- **Original:** the game's own.
- **Strong:** half again as much.
- **Intense:** twice the game's: big halos at night, and it can wash out a bright sunset sky.

![Primordia at dusk with no bloom glow.](images/effects-bloom-off.webp)
*Bloom Off, Primordia at 18:40*

![The same view with intense bloom and large halos.](images/effects-bloom-intense.webp)
*Bloom Intense, Primordia at 18:40*

<details>
<summary>Every value</summary>

![The same view with soft bloom.](images/effects-bloom-soft.webp)
*Bloom Soft, Primordia at 18:40*

![The same view with the game's own bloom.](images/effects-bloom-original.webp)
*Bloom Original, Primordia at 18:40*

![The same view with strong bloom.](images/effects-bloom-strong.webp)
*Bloom Strong, Primordia at 18:40*

</details>

### How it works

The draw that sums the three blur sizes reads their weights from its constants (0.2, 0.1, 0.1 in the field). For any
level other than Original, a copy of those constants with the weights scaled (0, 0.5, 1.5 or 2) is bound in place of
the game's for that draw (`bloom_scale` and `bloom_copy` in `runtime/vk_exec_draw.c`). No pass is added.

## Camera rain droplets

In rain the game draws round droplets in a small space just in front of the camera. They follow the view, and on
screen they land on distant ledges and cliffs as big blobs. **Off** leaves those draws out; the falling rain and the
splashes on the ground near you stay. A New LA effect that uses the same shader with a different texture is not
affected.

![A far ledge in the rain, the brightest of 12 frames, with a spray of round droplets on it.](images/effects-rain-on.webp)
*Camera rain droplets On: the brightest of 12 frames, droplets on the far ledge*

![The same ledge, the brightest of the same 12 frames, with no droplets.](images/effects-rain-off.webp)
*Camera rain droplets Off: the brightest of 12 frames*

## Depth of field

Softens what is far away while you play, with disc-shaped bokeh on far lights, so the background feels further away.

| Step | Starts softening at | Fully soft from |
|---|---|---|
| Horizon | about 800 m | about 3000 m |
| Vista | about 300 m | about 1500 m |
| Portrait | about 100 m | about 600 m |

![A view of Kings Falls with everything sharp.](images/effects-dof-off.webp)
*Depth of field Off, Kings Falls*

![The same view with Portrait depth of field, the far land strongly blurred.](images/effects-dof-portrait.webp)
*Depth of field Portrait, Kings Falls*

<details>
<summary>Every value</summary>

![The same view with Horizon depth of field.](images/effects-dof-horizon.webp)
*Depth of field Horizon, Kings Falls*

![The same view with Vista depth of field.](images/effects-dof-vista.webp)
*Depth of field Vista, Kings Falls*

</details>

- **Sky:** Sharp (default) keeps the sky (space, the moons, the stars) as the game draws it while the far land softens
  into it; Soft blurs it too.
- **Clouds:** Sharp (default) keeps the clouds sharp, also over far land; Soft blurs them.

![A night sky with clouds and stars, no depth of field.](images/effects-dof-sky-off.webp)
*Depth of field Off, midnight*

![The same night sky with Portrait depth of field and a blurred sky and clouds.](images/effects-dof-sky-soft.webp)
*Portrait, Sky and Clouds Soft, midnight*

<details>
<summary>Every value</summary>

![The same night sky with Portrait depth of field and a sharp sky and clouds.](images/effects-dof-sky-sharp.webp)
*Portrait, Sky and Clouds Sharp, midnight*

</details>

The interface is drawn after this, so menus, the map and the HUD are never blurred; markers the game draws into the
scene itself are. Cutscenes get it too, on top of the game's own depth of field there, which is left as it is.

### How it works

`runtime/vk_bokeh.c`, at the point in the frame where DLSS runs: the light target holds the finished picture and the
depth buffer still holds the frame's scene. Three compute passes: the picture at half size in linear light, with each
pixel's blur radius from its distance (`shaders/bokeh_down.comp`); a disc gather at half size that keeps sharp near
objects out of the blur behind them (`shaders/bokeh_blur.comp`); back to full size, keeping the game's own pixel wherever
the radius is under half a pixel (`shaders/bokeh_comp.comp`). The radius follows the scene height, so the look is the
same at every resolution, render scale and console mode.

The game projects with an infinite far plane, so the sky is where nothing wrote depth. The clouds are one shader drawn
in their own pass after the sky; with Sky or Clouds at Sharp, the light target is copied just before and after it to
keep the clouds apart.

## Water reflections

The game's lakes and rivers reflect a small picture of the area made in advance, and its open sea a flat picture of
the sky. Neither shows what is around you. This row makes the water mirror what is on screen: the sky, the clouds,
cliffs, waterfalls, and creatures and people on the shore. Two steps, because the two change the picture in different
ways:

- *Lakes and rivers* adds what stands around the water to a reflection that is already there. The open sea stays the
  game's own.
- *All water* does the open sea too. It takes the colors of the sky toward the horizon and stays the game's dark blue
  where you look down into it.

![A river with the game's own dark water under rock pillars.](images/effects-water-river-off.webp)
*Water reflections Off, Biahno River*

![The same river mirroring the rock pillars and the cliffs behind them.](images/effects-water-river-on.webp)
*Lakes and rivers, Biahno River*

![The open sea at dusk, evenly dark under an orange sky.](images/effects-water-sea-off.webp)
*Water reflections Off, the open sea at 17:30*

![The same sea, orange toward the horizon and dark blue up close.](images/effects-water-sea-on.webp)
*All water, the open sea at 17:30*

![The sea at night under a cliff, evenly dark blue.](images/effects-water-moon-off.webp)
*Water reflections Off, the camera pitched down until the moon leaves the top of the picture*

![The same sea with the moon's bright streak on it.](images/effects-water-moon-on.webp)
*All water, the same view: the moon's streak stays*

![A river between orange cliffs that ends in spray, with the dark sea behind it at dusk.](images/effects-water-mouth-off.webp)
*Water reflections Off, a river mouth in Oblivia at 17:30*

![The river mirrors the cliffs; the sea behind the spray is still dark.](images/effects-water-mouth-inland.webp)
*Lakes and rivers, the same river mouth: the sea is the game's own*

![The river mirrors the cliffs, and the sea takes some of the evening sky's color.](images/effects-water-mouth-all.webp)
*All water, the same river mouth*

<details>
<summary>Two lakes</summary>

![Lake Ciel with the game's own reflection.](images/effects-water-ciel-off.webp)
*Water reflections Off, Lake Ciel*

![The same lake mirroring the pale trunks and the trees behind it.](images/effects-water-ciel-on.webp)
*Lakes and rivers, Lake Ciel*

![Biahno Lake with the game's own reflection.](images/effects-water-lake-off.webp)
*Water reflections Off, Biahno Lake*

![The same lake mirroring the creature in it, the waterfalls and the sky.](images/effects-water-lake-on.webp)
*Lakes and rivers, Biahno Lake*

</details>

- **Lakes and rivers** keep part of the game's own reflection under the new one, and all of it where the mirrored spot
  is not on screen.
- **The open sea** mirrors mostly sky, and the more so the flatter you look across it. Up close only what is brighter
  than the rest of the sky shines in it: the sun's glow, lit clouds, the moon. Where a reflection would leave the
  screen it goes on with the sky you have seen in that direction, so the color doesn't break off at the edge of the
  picture. The moon's streak stays in the water when the camera pitches down and leaves the moon above the picture,
  and fades over some 20 seconds. A change of time or a fast travel starts that memory over. Land shows faintly, as
  moving water scatters it.

### How it works

The water's fragment shaders already hold what a reflection needs: the pixel's position, the eye direction, the
rippled normal, the depth of the scene behind the water and a copy of its color. While the row is not *Off*,
`runtime/water.c` makes a second version of each such shader, and `runtime/vk_exec_draw.c` draws the water with it
once its pipeline is built. The new version follows the mirrored eye ray over the screen (24 steps on lakes, 12 at
sea), compares each step with the scene's depth, and blends the color it hits into the game's reflection before the
shader's own fresnel, foam and light. The game's own shader stays as it is, and *Off* draws with that one. The open
sea's shader is told from the others by having no picture of the area to read, only the flat one of the sky; *Lakes
and rivers* leaves it alone.

The scene copy is made before clouds and spray are drawn. So `runtime/vk_water_hist.c` keeps the last frame's finished
scene at half size, and the water reads the hit from there, moved to where it was a frame ago. From the same picture
with *All water* a small compute pass (`runtime/shaders/water_sky.comp`) keeps a map of the sky by direction, which
the sea reads where its rays leave the screen. One corner of the map holds the sky's average, which tells the shader
what counts as bright.

## Cost

Measured on an RTX 4090 at 2560x1440 with a 144 fps limit unless the table names another, the GPU's own time per frame
(timestamps), each level against the default on the same save:

| Setting | GPU time per frame |
|---|---|
| Ambient occlusion Light, Medium | +0.13 ms (3.52 → 3.65 ms) |
| Ambient occlusion Screen-space rays (grass field, compared with Medium) | +0.13 ms (2.73 → 2.86 ms) |
| Ambient occlusion Strong | +0.62 ms (3.52 → 4.14 ms, about +18 %) |
| Depth of field Horizon, Vista | +0.11 to +0.12 ms (3.11 → 3.22-3.23 ms) |
| Depth of field Portrait | +0.17 ms (3.11 → 3.28 ms) |
| Bloom (any level) | none: three constants of a draw the game makes anyway |
| Camera rain droplets Off | none (draws left out) |
| Water reflections, open sea | +0.20 to +0.37 ms (1.97 → 2.34 ms with the camera level), +0.57 ms with no limit (2.04 → 2.61 ms) |
| Water reflections, a lake | +0.08 ms with no limit (2.53 → 2.61 ms) |

All of them held 144 fps. At the game's 60 fps cap none of them changed the frame rate or the frame time. With no
limit, water reflections took the open sea from 344 to 328 fps and a lake from 251 to 246 fps. Depth of field's work
images (at 1440p about 83 MB, or 44 MB with Sky and Clouds both Soft), ambient occlusion's (about 11 MB at Light,
Medium and Screen-space rays, 44 MB at Strong) and water reflections' (about 10 MB) are freed when they are turned
off.

On a Steam Deck ambient occlusion and depth of field cost more of the GPU (Ambient occlusion Strong about +4.4 ms,
depth of field about +1 ms) but hardly any frames. At the Deck's 40 fps limit, which it held, water reflections took
0.4 to 0.9 ms at a lake and a river, and *All water* about 1.5 ms at sea. The recommended values and the measurements
are in the Steam Deck guide: [step 4](steam-deck.md#recommended-setup) and
[Graphics rows](steam-deck.md#graphics-rows).

## Limits

- **Game version 2.0.0 only.** Ambient occlusion, bloom and the rain droplets find the game's shaders by their guest
  code; on another version nothing is found and the game's own picture stays. Depth of field and water
  reflections find what they need another way, so on another version they stay off in code too, also when `xcx.ini` or
  the environment sets them.
- **Ambient occlusion** shows most on vegetation and in shade; in sunlit streets and open vistas it changes little.
- **Depth of field** also softens markers the game draws into the scene (not the HUD).
- **Water reflections** show only what is on screen: a cliff above the top edge or behind the camera does not mirror.
  Lakes and rivers fall back to the game's own reflection there, the sea to the sky.
- **Some water changes little or not at all.** New Los Angeles' water goes with *Lakes and rivers*: in the city it
  looks much the same, and the water under the city mirrors the pillars. Some colored pools keep the game's look.
- **The game's own band of light at the horizon**, on the sea and on lakes, comes and goes as the camera tilts, in
  every setting: it is part of the game's highlight, which this row leaves alone.
