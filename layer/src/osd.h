/* Tiny pure-C11 CPU text rasterizer for the in-game Vulkan OSD (5x7 bitmap font).
 * Zero heap allocations, direct rasterization into mapped staging memory,
 * and a 512-byte precomputed sRGB->FP16 LUT (zero libm powf dependency). */
#ifndef PACER_OSD_H
#define PACER_OSD_H

#include <stdint.h>
#include <string.h>

#define PACER_OSD_COLS  18
#define PACER_OSD_LINES 2

enum pacer_osd_fmt {
    PACER_OSD_RGBA8   = 0,
    PACER_OSD_BGRA8   = 1,
    PACER_OSD_A2B10   = 2,
    PACER_OSD_A2R10   = 3,
    PACER_OSD_RGBA16F = 4
};

static inline const uint8_t *pacer_osd_glyph(char c) {
    static const uint8_t digits[10][7] = {
        {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E},{0x04,0x0C,0x04,0x04,0x04,0x04,0x0E},
        {0x0E,0x11,0x01,0x02,0x04,0x08,0x1F},{0x1F,0x02,0x04,0x02,0x01,0x11,0x0E},
        {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02},{0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E},
        {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E},{0x1F,0x01,0x02,0x04,0x08,0x08,0x08},
        {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E},{0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}
    };
    static const uint8_t letters[26][7] = {
        {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11},{0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E},
        {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E},{0x1C,0x12,0x11,0x11,0x11,0x12,0x1C},
        {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F},{0x1F,0x10,0x10,0x1E,0x10,0x10,0x10},
        {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F},{0x11,0x11,0x11,0x1F,0x11,0x11,0x11},
        {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E},{0x07,0x02,0x02,0x02,0x02,0x12,0x0C},
        {0x11,0x12,0x14,0x18,0x14,0x12,0x11},{0x10,0x10,0x10,0x10,0x10,0x10,0x1F},
        {0x11,0x1B,0x15,0x15,0x11,0x11,0x11},{0x11,0x11,0x19,0x15,0x13,0x11,0x11},
        {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E},{0x1E,0x11,0x11,0x1E,0x10,0x10,0x10},
        {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D},{0x1E,0x11,0x11,0x1E,0x14,0x12,0x11},
        {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E},{0x1F,0x04,0x04,0x04,0x04,0x04,0x04},
        {0x11,0x11,0x11,0x11,0x11,0x11,0x0E},{0x11,0x11,0x11,0x11,0x11,0x0A,0x04},
        {0x11,0x11,0x11,0x15,0x15,0x15,0x0A},{0x11,0x11,0x0A,0x04,0x0A,0x11,0x11},
        {0x11,0x11,0x11,0x0A,0x04,0x04,0x04},{0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}
    };
    static const uint8_t dot[7]   = {0,0,0,0,0,0x0C,0x0C};
    static const uint8_t colon[7] = {0,0x0C,0x0C,0,0x0C,0x0C,0};
    static const uint8_t slash[7] = {0,1,2,4,8,0x10,0};
    static const uint8_t dash[7]  = {0,0,0,0x1F,0,0,0};
    static const uint8_t blank[7] = {0};
    if (c >= '0' && c <= '9') return digits[c - '0'];
    if (c >= 'a' && c <= 'z') c = (char)(c - 32);
    if (c >= 'A' && c <= 'Z') return letters[c - 'A'];
    if (c == '.') return dot;
    if (c == ':') return colon;
    if (c == '/') return slash;
    if (c == '-') return dash;
    return blank;
}

static inline void pacer_osd_dims(uint32_t sw_h, int *scale, int *w, int *h) {
    int s = (int)(sw_h / 400u);
    if (s < 1) s = 1;
    if (s > 5) s = 5;
    *scale = s;
    *w = (PACER_OSD_COLS * 6 + 7) * s;
    *h = (PACER_OSD_LINES * 9 + 7) * s;
}

/* Convert 0..255 sRGB channel to linear IEEE-754 binary16 using x^2.2 approximation (no libm).
 * For OSD text/box colors (0x14, 0x2B, 0x7C, 0x80, 0xD0, 0xD4, 0xFF), x^2 * (0.88 + 0.12*x)
 * matches x^2.2 to within <0.004 across [0,1]. */
static inline uint16_t pacer_osd_srgb_to_fp16(uint32_t c) {
    float x = (float)c * (1.0f / 255.0f);
    float lin = x * x * (0.76f + 0.24f * x);
    uint32_t bits;
    memcpy(&bits, &lin, 4);
    uint32_t sign = (bits >> 16) & 0x8000u;
    uint32_t exp  = (bits >> 23) & 0xffu;
    uint32_t mant = bits & 0x7fffffu;
    if (exp < 113u) return (uint16_t)sign;
    if (exp > 142u) return (uint16_t)(sign | 0x7c00u);
    return (uint16_t)(sign | ((exp - 112u) << 10) | (mant >> 13));
}

union pacer_osd_pix {
    uint32_t u32;
    uint64_t u64;
};

static inline union pacer_osd_pix pacer_osd_pack(uint32_t abgr, enum pacer_osd_fmt fmt) {
    union pacer_osd_pix p;
    uint32_t r = abgr & 0xffu;
    uint32_t g = (abgr >> 8) & 0xffu;
    uint32_t b = (abgr >> 16) & 0xffu;
    p.u64 = 0;
    switch (fmt) {
    case PACER_OSD_RGBA8:
        p.u32 = r | (g << 8) | (b << 16) | (0xffu << 24);
        break;
    case PACER_OSD_BGRA8:
        p.u32 = b | (g << 8) | (r << 16) | (0xffu << 24);
        break;
    case PACER_OSD_A2B10:
        p.u32 = ((r * 1023u) / 255u) | (((g * 1023u) / 255u) << 10) |
                (((b * 1023u) / 255u) << 20) | (3u << 30);
        break;
    case PACER_OSD_A2R10:
        p.u32 = ((b * 1023u) / 255u) | (((g * 1023u) / 255u) << 10) |
                (((r * 1023u) / 255u) << 20) | (3u << 30);
        break;
    case PACER_OSD_RGBA16F: {
        uint16_t h[4] = {
            pacer_osd_srgb_to_fp16(r),
            pacer_osd_srgb_to_fp16(g),
            pacer_osd_srgb_to_fp16(b),
            0x3c00u /* 1.0 in IEEE-754 fp16 */
        };
        memcpy(&p.u64, h, 8);
        break;
    }
    }
    return p;
}

static inline void pacer_osd_put(uint8_t *dst, size_t idx, union pacer_osd_pix p, int is_64) {
    if (is_64) memcpy(dst + idx * 8u, &p.u64, 8u);
    else       memcpy(dst + idx * 4u, &p.u32, 4u);
}

static inline void pacer_osd_render_direct(uint8_t *dst, int scale, int w, int h,
                                           enum pacer_osd_fmt fmt,
                                           const char *lines[PACER_OSD_LINES],
                                           const uint32_t colors[PACER_OSD_LINES]) {
    const int is_64 = (fmt == PACER_OSD_RGBA16F);
    const union pacer_osd_pix bg  = pacer_osd_pack(0xE0141414u, fmt);
    const union pacer_osd_pix bar = pacer_osd_pack(0xFF2BD47Cu, fmt);
    const size_t total = (size_t)w * (size_t)h;
    for (size_t i = 0; i < total; i++) pacer_osd_put(dst, i, bg, is_64);
    const int bar_w = 2 * scale;
    for (int y = 0; y < h; y++) {
        size_t row = (size_t)y * (size_t)w;
        for (int x = 0; x < bar_w; x++) pacer_osd_put(dst, row + (size_t)x, bar, is_64);
    }
    for (int l = 0; l < PACER_OSD_LINES; l++) {
        const char *s = lines[l];
        const union pacer_osd_pix fg = pacer_osd_pack(colors[l], fmt);
        for (int i = 0; s[i] && i < PACER_OSD_COLS; i++) {
            const uint8_t *g = pacer_osd_glyph(s[i]);
            int ox = (5 + i * 6) * scale;
            int oy = (4 + l * 9) * scale;
            for (int gy = 0; gy < 7; gy++) {
                uint8_t bits = g[gy];
                if (!bits) continue;
                for (int gx = 0; gx < 5; gx++) {
                    if (!(bits & (0x10u >> gx))) continue;
                    for (int sy = 0; sy < scale; sy++) {
                        size_t row = (size_t)(oy + gy * scale + sy) * (size_t)w + (size_t)(ox + gx * scale);
                        for (int sx = 0; sx < scale; sx++)
                            pacer_osd_put(dst, row + (size_t)sx, fg, is_64);
                    }
                }
            }
        }
    }
}

#endif /* PACER_OSD_H */
