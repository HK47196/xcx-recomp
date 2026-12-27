// PNG files in memory (png_pack.h).
#include <stdlib.h>
#include <string.h>

#include "mod_zip.h"
#include "png_pack.h"

typedef struct { uint8_t *p; size_t n; uint64_t bits; int nb; } Bits;

static void put(Bits *b, uint32_t v, int n) {
    b->bits |= (uint64_t)v << b->nb;
    b->nb += n;
    while (b->nb >= 8) b->p[b->n++] = (uint8_t)b->bits, b->bits >>= 8, b->nb -= 8;
}

static uint32_t rev(uint32_t v, int n) {
    uint32_t r = 0;
    while (n--) r = r << 1 | (v & 1), v >>= 1;
    return r;
}

static void put_sym(Bits *b, int v) {   // RFC 1951 3.2.6 fixed literal/length code
    if (v < 144) put(b, rev(0x30u + (uint32_t)v, 8), 8);
    else if (v < 256) put(b, rev(0x190u + (uint32_t)v - 144, 9), 9);
    else if (v < 280) put(b, rev((uint32_t)v - 256, 7), 7);
    else put(b, rev(0xC0u + (uint32_t)v - 280, 8), 8);
}

static const uint16_t lbase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115,
                                   131, 163, 195, 227, 258};
static const uint8_t lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t dbase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025,
                                   1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const uint8_t dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

#define HBITS 15
// Raw deflate of src into out (at most 9 bits a byte, and 64 bytes): one fixed-Huffman block, greedy matches through a hash of the last position of each 3-byte key.
static size_t deflate_fixed(const uint8_t *src, size_t n, uint8_t *out, int32_t *head) {
    Bits b = {out, 0, 0, 0};
    put(&b, 1, 1), put(&b, 1, 2);
    for (int i = 0; i < 1 << HBITS; i++) head[i] = -1;
    size_t i = 0;
    while (i < n) {
        size_t len = 0, dist = 0;
        if (i + 3 <= n) {
            uint32_t h = ((uint32_t)src[i] << 16 | (uint32_t)src[i + 1] << 8 | src[i + 2]) * 2654435761u >> (32 - HBITS);
            int32_t c = head[h];
            head[h] = (int32_t)i;
            if (c >= 0 && i - (size_t)c <= 32768) {
                size_t m = 0, lim = n - i < 258 ? n - i : 258;
                while (m < lim && src[(size_t)c + m] == src[i + m]) m++;
                if (m >= 3) len = m, dist = i - (size_t)c;
            }
        }
        if (!len) {
            put_sym(&b, src[i++]);
            continue;
        }
        int k = 28;
        while (lbase[k] > len) k--;
        put_sym(&b, 257 + k);
        if (lext[k]) put(&b, (uint32_t)(len - lbase[k]), lext[k]);
        int j = 29;
        while (dbase[j] > dist) j--;
        put(&b, rev((uint32_t)j, 5), 5);
        if (dext[j]) put(&b, (uint32_t)(dist - dbase[j]), dext[j]);
        for (size_t s = i + 1; s < i + len && s + 3 <= n; s++)
            head[((uint32_t)src[s] << 16 | (uint32_t)src[s + 1] << 8 | src[s + 2]) * 2654435761u >> (32 - HBITS)] = (int32_t)s;
        i += len;
    }
    put_sym(&b, 256);
    if (b.nb) put(&b, 0, 8 - b.nb);
    return b.n;
}

static void be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v;
}

// A chunk whose n bytes of data are already at at + 8; returns the end.
static uint8_t *chunk(uint8_t *at, const char type[4], size_t n) {
    be32(at, (uint32_t)n);
    memcpy(at + 4, type, 4);
    be32(at + 8 + n, mod_crc32(at + 4, n + 4));
    return at + 12 + n;
}

static uint8_t paeth(int a, int b, int c) {   // left, up, up left
    int pa = abs(b - c), pb = abs(a - c), pc = abs(a + b - 2 * c);
    return (uint8_t)(pa <= pb && pa <= pc ? a : pb <= pc ? b : c);
}

static uint32_t adler32(const uint8_t *p, size_t n) {
    uint32_t a = 1, b = 0;
    while (n) {
        size_t k = n < 5552 ? n : 5552;   // the most sums that fit 32 bits
        n -= k;
        while (k--) a += *p++, b += a;
        a %= 65521, b %= 65521;
    }
    return b << 16 | a;
}

uint8_t *png_pack(const uint8_t *rgba, uint32_t w, uint32_t h, size_t *n) {
    size_t row = 1 + 3 * (size_t)w, raw_n = row * h, cap = raw_n + raw_n / 8 + 64;   // the fixed codes: 9 bits a byte at most
    uint8_t *raw = malloc(raw_n), *out = malloc(cap + 128);
    int32_t *head = malloc(sizeof *head << HBITS);
    if (!raw || !out || !head) {
        free(raw);
        free(out);
        free(head);
        return NULL;
    }
    uint8_t *f = raw;
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t *p = rgba + 4 * (size_t)w * y, *up = y ? p - 4 * (size_t)w : NULL;
        *f++ = 4;   // Paeth
        for (uint32_t x = 0; x < w; x++, p += 4)
            for (int c = 0; c < 3; c++)
                *f++ = (uint8_t)(p[c] - paeth(x ? p[c - 4] : 0, up ? up[4 * (size_t)x + (size_t)c] : 0,
                                              x && up ? up[4 * (size_t)x + (size_t)c - 4] : 0));
    }
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    memcpy(out, sig, 8);
    uint8_t *at = out + 8;
    be32(at + 8, w), be32(at + 12, h);
    memcpy(at + 16, (const uint8_t[5]){8, 2, 0, 0, 0}, 5);   // 8 bits, RGB, deflate, adaptive filters, not interlaced
    at = chunk(at, "IHDR", 13);
    at[8] = 0;
    at = chunk(at, "sRGB", 1);
    at[8] = 0x78, at[9] = 0x01;   // zlib's header: a 32 KiB window
    size_t z = deflate_fixed(raw, raw_n, at + 10, head);
    be32(at + 10 + z, adler32(raw, raw_n));
    at = chunk(at, "IDAT", 2 + z + 4);
    at = chunk(at, "IEND", 0);
    *n = (size_t)(at - out);
    free(raw);
    free(head);
    return out;
}
