// Synthetic text lines for the ClearType tests: thin strokes at 1/3-pixel positions, drawn like ClearType (each channel
// samples its own third of the pixel after a short filter: sharper than the smooth signal the per-pixel test expects)
// or greyscale-antialiased (all channels get the average).
#pragma once
#include <algorithm>
#include <cstdint>
#include <vector>

struct CtImage {
    int w, h;
    std::vector<uint32_t> px;
    CtImage(int w_, int h_, uint32_t bg) : w(w_), h(h_), px((size_t)w_ * h_, bg) {}
};

static inline void DrawTextLine(CtImage& im, int x0, int y0, int x1, uint32_t fg, bool clearType) {
    const int n = (x1 - x0) * 3;
    for (int row = 0; row < 11; row++) {
        std::vector<float> ink(n + 4, 0.0f);
        for (int g = 0; g * 20 + 20 < n - 6; g++) {  // glyphs are 20 thirds (6 2/3 px) wide
            unsigned s = (unsigned)(g * 104729 + y0 * 7919 + 12345);
            s ^= s >> 7; s *= 2654435761u; s ^= s >> 13;
            if (s % 7 == 0) continue;  // space
            const int left = 3 + g * 20, right = left + 9 + (int)(s >> 5) % 3, bar = (int)(s >> 9) % 11;
            for (int k = 0; k < 4; k++) {
                ink[left + k] = 1;
                if (s >> 14 & 1) ink[right + k] = 1;
            }
            if (row == bar || row == (bar + 5) % 11) for (int k = left; k < right + 4; k++) ink[k] = 1;
            if (s >> 16 & 1) for (int k = 0; k < 4; k++) ink[left + 2 + row * 10 / 11 + k] = 1;  // a diagonal
        }
        for (int x = 0; x < x1 - x0; x++) {
            float a[3];
            for (int k = 0; k < 3; k++) {
                const int i = x * 3 + k;
                a[k] = ((i ? ink[i - 1] : 0) + 2 * ink[i] + ink[i + 1]) / 4;
            }
            if (!clearType) a[0] = a[1] = a[2] = (ink[x * 3] + ink[x * 3 + 1] + ink[x * 3 + 2]) / 3;
            uint32_t& p = im.px[(size_t)(y0 + row) * im.w + x0 + x];
            uint32_t r = 0;
            for (int k = 0; k < 3; k++) {
                const int sh = 16 - 8 * k, b = p >> sh & 255, f = fg >> sh & 255;
                r |= (uint32_t)(int)(b + (f - b) * a[k] + 0.5f) << sh;
            }
            p = r;
        }
    }
}

// An icon: flat coloured blocks with hard edges
static inline void DrawIcon(CtImage& im, int x0, int y0, int size) {
    static const uint32_t col[5] = {0xE04030, 0x30A040, 0x3060E0, 0xF0C020, 0xF0F0F0};
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) im.px[(size_t)(y0 + y) * im.w + x0 + x] = col[(x / 5 + y / 5 * 2) % 5];
}
