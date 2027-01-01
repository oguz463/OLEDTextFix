// Pure logic shared by OLEDTextFix (src/main.cpp) and the native tests (tests/test_core.cpp): no Windows headers.
#pragma once
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <vector>

// Filters (all bicubic). Values are stored in the INI file: 0 and 1 were Bilinear and Mitchell in earlier builds.
enum Kernel { K_OLD_BILINEAR = 0, K_OLD_MITCHELL = 1, K_CATMULL = 2, K_BALANCED = 3, K_SMOOTH = 4, K_COUNT };

// Presets for LG-style white-subpixel panels. The RGB-stripe entry mentions WOLED in its name but needs no correction.
static inline bool NameIsWoled(const wchar_t* n) { return wcsstr(n, L"WOLED") && wcsncmp(n, L"RGB stripe", 10) != 0; }

static inline void KernelWeights(float t, int kind, float w[4]) {
    // taps: floor(position) + (-1, 0, 1, 2). Mitchell-Netravali bicubic with parameters (B, C):
    // B adds smoothing (less fringing, softer), C sharpens.
    float B = 0.0f, C = 0.5f;                       // Sharp: Catmull-Rom
    if (kind == K_BALANCED) { B = 0.2f; C = 0.6f; }
    else if (kind == K_SMOOTH) { B = 0.3f; C = 0.5f; }
    auto k = [&](float x) {
        x = fabsf(x);
        if (x < 1) return ((12 - 9 * B - 6 * C) * x * x * x + (-18 + 12 * B + 6 * C) * x * x + (6 - 2 * B)) / 6;
        if (x < 2) return ((-B - 6 * C) * x * x * x + (6 * B + 30 * C) * x * x + (-12 * B - 48 * C) * x + (8 * B + 24 * C)) / 6;
        return 0.0f;
    };
    w[0] = k(t + 1); w[1] = k(t); w[2] = k(1 - t); w[3] = k(2 - t);
    float s = w[0] + w[1] + w[2] + w[3];
    for (int i = 0; i < 4; i++) w[i] /= s;
}

static inline void ChannelTaps(float d, int kind, int& base, float w[4]) {
    if (d < -2) d = -2;
    if (d > 2) d = 2;
    float fl = floorf(d);
    base = (int)fl - 1;
    KernelWeights(d - fl, kind, w);
}


static inline bool ParseVersion(const char* s, std::vector<int>& v) {
    v.clear();
    if (*s == 'v' || *s == 'V') s++;
    if (!isdigit((unsigned char)*s)) return false;
    while (*s) {
        if (!isdigit((unsigned char)*s)) break;
        int n = 0;
        while (isdigit((unsigned char)*s) && n < 100000) n = n * 10 + (*s++ - '0');
        v.push_back(n);
        if (*s != '.') break;
        s++;
    }
    return !v.empty();
}
static inline bool IsNewerVersion(const char* tag, const char* cur) {
    std::vector<int> a, b;
    if (!ParseVersion(tag, a) || !ParseVersion(cur, b)) return false;
    size_t n = std::max(a.size(), b.size());
    a.resize(n, 0);
    b.resize(n, 0);
    return std::lexicographical_compare(b.begin(), b.end(), a.begin(), a.end());
}


// CPU reference of the ClearType colour-removal gate (PSCancel in kShader). Same maths, used by the tests.
// c[0..6] are linear RGB pixels of a horizontal 7-px window centred on c[3]; returns the filtered centre pixel.
struct CtParams { float q0 = 0.50f, q1 = 0.80f, luma = 0.25f, r0 = 1.00f, r1 = 1.30f, amount = 1.0f; bool bgr = false; };
static inline float CtSmoothstep(float a, float b, float x) {
    float t = std::min(std::max((x - a) / (b - a), 0.0f), 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
static inline float CtLinToSrgb(float l) {
    l = std::max(l, 0.0f);
    return l <= 0.0031308f ? l * 12.92f : 1.055f * powf(l, 1.0f / 2.4f) - 0.055f;
}
// returns the gate value g in [0,1] (1 = fully ClearType text) and writes the filtered pixel to out
static inline float CtGate(const float c[7][3], const CtParams& P, float out[3]) {
    static const float LW[3] = {0.2126f, 0.7152f, 0.0722f};
    float Y[7], Cm[3] = {0, 0, 0}, A = 0, Lmin = 1e9f, Lmax = -1e9f;
    for (int i = 0; i < 7; i++) {
        Y[i] = LW[0] * c[i][0] + LW[1] * c[i][1] + LW[2] * c[i][2];
        float d0 = c[i][0] - Y[i], d1 = c[i][1] - Y[i], d2 = c[i][2] - Y[i];
        Cm[0] += d0; Cm[1] += d1; Cm[2] += d2;
        A += sqrtf(d0 * d0 + d1 * d1 + d2 * d2);
        float L = powf(std::min(std::max(Y[i], 0.0f), 1.0f), 1.0f / 2.2f);
        Lmin = std::min(Lmin, L);
        Lmax = std::max(Lmax, L);
    }
    for (float& v : Cm) v /= 7.0f;
    A /= 7.0f;
    float g = 1.0f - CtSmoothstep(P.q0, P.q1, sqrtf(Cm[0] * Cm[0] + Cm[1] * Cm[1] + Cm[2] * Cm[2]) / (A + 1e-4f));
    g *= CtSmoothstep(P.luma, 2.0f * P.luma, Lmax - Lmin);
    if (g > 0.0f) {
        float e[5][3];
        for (int i = 0; i < 5; i++)
            for (int k = 0; k < 3; k++)
                e[i][k] = CtLinToSrgb(std::min(std::max(c[i + 1][k], 0.0f), 1.0f));
        if (P.bgr)
            for (int i = 0; i < 5; i++) std::swap(e[i][0], e[i][2]);
        float sg[11] = {e[0][2], e[1][0], e[1][1], e[1][2], e[2][0], e[2][1], e[2][2], e[3][0], e[3][1], e[3][2], e[4][0]};
        float D1 = 0, D2 = 0;
        for (int k = 1; k <= 9; k++) {
            D1 += fabsf(sg[k] - sg[k - 1]);
            D2 += fabsf(sg[k + 1] - 2.0f * sg[k] + sg[k - 1]);
        }
        g *= 1.0f - CtSmoothstep(P.r0, P.r1, D2 / (D1 + 3e-3f));
    }
    g *= P.amount;
    for (int k = 0; k < 3; k++) out[k] = c[3][k] + (Y[3] - c[3][k]) * g;
    return g;
}

// Per-pixel ClearType/grayscale mode (from the Aspw-w/OLEDTextFix-NoGhosting fork, MIT). CPU reference of
// CtText in kShader: was the centre pixel v[3] of a 7-px row (sRGB-encoded) drawn by
// ClearType? Each channel is normalised to its own range (text of any colour then looks like white on black) before
// the tests of CtGate: fringes cancel along the row, text-like contrast, smooth 3x-rate subpixel signal.
// `text` receives how much the pixel looks like an edge of coloured text at all (see ClearTypeWeights).
static inline float ClearTypeGate(const float v[7][3], bool bgr, float* text = nullptr) {
    if (text) *text = 0;
    float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f}, ylo = 1e9f, yhi = -1e9f;
    for (int i = 0; i < 7; i++) {
        for (int k = 0; k < 3; k++) { lo[k] = std::min(lo[k], v[i][k]); hi[k] = std::max(hi[k], v[i][k]); }
        float y = 0.2126f * v[i][0] + 0.7152f * v[i][1] + 0.0722f * v[i][2];
        ylo = std::min(ylo, y);
        yhi = std::max(yhi, y);
    }
    bool has[3];
    int nh = 0;
    for (int k = 0; k < 3; k++) nh += (has[k] = hi[k] - lo[k] > 0.08f);
    if (!nh) return 0.0f;
    float n[7][3], Cm[3] = {0, 0, 0}, A = 0;
    for (int i = 0; i < 7; i++) {
        float sum = 0;
        for (int k = 0; k < 3; k++) sum += has[k] ? (v[i][k] - lo[k]) / (hi[k] - lo[k]) : 0.0f;
        for (int k = 0; k < 3; k++) n[i][k] = has[k] ? (v[i][k] - lo[k]) / (hi[k] - lo[k]) : sum / nh;
        float avg = (n[i][0] + n[i][1] + n[i][2]) / 3.0f, l2 = 0;
        for (int k = 0; k < 3; k++) { float c = n[i][k] - avg; Cm[k] += c; l2 += c * c; }
        A += sqrtf(l2);
    }
    for (float& c : Cm) c /= 7.0f;
    A /= 7.0f;
    const float edge = CtSmoothstep(0.02f, 0.06f, A) * CtSmoothstep(0.10f, 0.25f, yhi - ylo);
    if (text) *text = edge;
    float g = (1.0f - CtSmoothstep(0.5f, 0.8f, sqrtf(Cm[0] * Cm[0] + Cm[1] * Cm[1] + Cm[2] * Cm[2]) / (A + 1e-3f))) * edge;
    if (g > 0.0f) {
        float e[5][3];
        for (int i = 0; i < 5; i++)
            for (int k = 0; k < 3; k++) e[i][k] = n[i + 1][bgr ? 2 - k : k];
        float sg[11] = {e[0][2], e[1][0], e[1][1], e[1][2], e[2][0], e[2][1], e[2][2], e[3][0], e[3][1], e[3][2], e[4][0]};
        float D1 = 0, D2 = 0;
        for (int k = 1; k <= 9; k++) {
            D1 += fabsf(sg[k] - sg[k - 1]);
            D2 += fabsf(sg[k + 1] - 2.0f * sg[k] + sg[k - 1]);
        }
        g *= 1.0f - CtSmoothstep(1.0f, 1.3f, D2 / (D1 + 3e-3f));
    }
    return g;
}

// How much each pixel of a picture (0xRRGGBB) is treated as ClearType text, 0..1. CPU reference of PSCancel, PSCtSum
// and PSMain in kShader. ClearTypeGate alone only recognises about half of the pixels of real (sharp) ClearType text, so
// parts of one letter got the wrong correction. Nothing else scores more than a few percent, though, so the 8x8 cells
// around a pixel (5 x 3) decide together: where enough of the coloured edges pass, all of them are ClearType. Greyscale
// text has no coloured edges and stays out, also right next to ClearType text.
static inline float ClearTypeVote(float gates, float edges) { return CtSmoothstep(0.08f, 0.16f, gates / std::max(edges, 1e-4f)); }
static inline std::vector<float> ClearTypeWeights(const uint32_t* px, int w, int h, bool bgr) {
    const int cw = (w + 7) / 8, ch = (h + 7) / 8;
    std::vector<float> out((size_t)w * h), edge(out.size()), sumG((size_t)cw * ch), sumE(sumG.size());
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            float v[7][3], e;
            for (int i = 0; i < 7; i++) {
                const uint32_t c = px[(size_t)y * w + std::min(std::max(x + i - 3, 0), w - 1)];
                for (int k = 0; k < 3; k++) v[i][k] = (float)(c >> (16 - 8 * k) & 255) / 255.0f;
            }
            const size_t i = (size_t)y * w + x, c = (size_t)(y / 8) * cw + x / 8;
            out[i] = floorf(ClearTypeGate(v, bgr, &e) * 31.0f + 0.5f) / 31.0f;  // the shader packs both into one value
            edge[i] = floorf(e * 31.0f + 0.5f) / 31.0f;
            sumG[c] += out[i] / 64.0f;
            sumE[c] += edge[i] / 64.0f;
        }
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            float g = 0, e = 0;
            for (int v = std::max(0, y / 8 - 1); v <= std::min(ch - 1, y / 8 + 1); v++)
                for (int u = std::max(0, x / 8 - 2); u <= std::min(cw - 1, x / 8 + 2); u++) {
                    g += sumG[(size_t)v * cw + u];
                    e += sumE[(size_t)v * cw + u];
                }
            float& o = out[(size_t)y * w + x];
            o = std::max(o, edge[(size_t)y * w + x] * ClearTypeVote(g, e));
        }
    return out;
}

// Change refinement: Windows often reports (nearly) the whole screen as one dirty rectangle although only a few
// pixels changed (a blinking caret, a small animation). `changed` has one byte per tile x tile block (tw x th,
// row-major), non-zero where a pixel really changed. Returns the parts of `rects` that fall in changed tiles;
// horizontal runs of changed tiles are merged. Rect is any struct with left/top/right/bottom.
template <class Rect>
static inline std::vector<Rect> RefineRects(const std::vector<Rect>& rects, const std::vector<unsigned char>& changed,
                                            int tw, int th, int tile, long w, long h) {
    std::vector<Rect> out;
    if (tw <= 0 || th <= 0 || (int)changed.size() < tw * th) return rects;
    for (int ty = 0; ty < th; ty++) {
        for (int tx = 0; tx < tw;) {
            if (!changed[(size_t)ty * tw + tx]) { tx++; continue; }
            int tx1 = tx;
            while (tx1 + 1 < tw && changed[(size_t)ty * tw + tx1 + 1]) tx1++;
            long L = (long)tx * tile, T = (long)ty * tile;
            long R = std::min<long>((long)(tx1 + 1) * tile, w), B = std::min<long>((long)(ty + 1) * tile, h);
            for (const Rect& r : rects) {
                Rect c = r;
                c.left = std::max<long>(r.left, L);
                c.top = std::max<long>(r.top, T);
                c.right = std::min<long>(r.right, R);
                c.bottom = std::min<long>(r.bottom, B);
                if (c.left < c.right && c.top < c.bottom) out.push_back(c);
            }
            tx = tx1 + 1;
        }
    }
    return out;
}

// ---------------------------------------------------------------- per-object motion
// What happened to one 8x8 cell of the screen between two captures. Same maths as PSClassify in kShader.
enum CellChange { CELL_SAME = 0, CELL_RECOLOR = 1, CELL_MOVED = 2 };

struct CellFit {  // sums for a least-squares fit new = a * old + b
    float n = 0, x = 0, y = 0, xx = 0, yy = 0, xy = 0;
    void Add(float o, float w) { n += 1; x += o; y += w; xx += o * o; yy += w * w; xy += o * w; }
    CellFit Plus(const CellFit& o, float s) const {
        CellFit r;
        r.n = n + s * o.n; r.x = x + s * o.x; r.y = y + s * o.y;
        r.xx = xx + s * o.xx; r.yy = yy + s * o.yy; r.xy = xy + s * o.xy;
        return r;
    }
    float VarOld() const { return n > 0 ? std::max(xx - x * x / n, 0.0f) : 0; }
    float VarNew() const { return n > 0 ? std::max(yy - y * y / n, 0.0f) : 0; }
    float Residual() const {  // what the fit leaves unexplained
        const float vo = VarOld(), c = n > 0 ? xy - x * y / n : 0;
        return std::max(VarNew() - (vo > 1e-4f ? c * c / vo : 0), 0.0f);
    }
};

// Selecting text, a hover colour or a fade only recolours a cell: every pixel goes through the same brightness curve,
// so the new picture is a linear function of the old one. An axis-aligned border (the edge of a selection) may split
// the cell into two such parts. Anything else means that the picture itself is a different one: it moved.
static inline int ClassifyCell(const uint32_t* o, const uint32_t* w, int stride, int cw, int ch) {
    auto luma = [](uint32_t c) {
        return (0.299f * ((c >> 16) & 255) + 0.587f * ((c >> 8) & 255) + 0.114f * (c & 255)) / 255.0f;
    };
    CellFit rows[8], cols[8], all;
    bool same = true;
    for (int y = 0; y < ch; y++)
        for (int x = 0; x < cw; x++) {
            const uint32_t a = o[y * stride + x], b = w[y * stride + x];
            same = same && ((a ^ b) & 0xffffff) == 0;
            const float la = luma(a), lb = luma(b);
            rows[y].Add(la, lb);
            cols[x].Add(la, lb);
            all.Add(la, lb);
        }
    if (same) return CELL_SAME;
    const float noise = all.n * (2.0f / 255) * (2.0f / 255), vo = all.VarOld(), vn = all.VarNew();
    if (vo > 4 * noise && vn < 0.02f * vo) return CELL_MOVED;  // the content is gone
    const float limit = std::max(noise, 0.10f * vn);
    float best = all.Residual();
    CellFit top, left;
    for (int k = 0; k < 7; k++) {
        top = top.Plus(rows[k], 1);
        left = left.Plus(cols[k], 1);
        best = std::min(best, top.Residual() + all.Plus(top, -1).Residual());
        best = std::min(best, left.Residual() + all.Plus(left, -1).Residual());
    }
    return best > limit ? CELL_MOVED : CELL_RECOLOR;
}

// Decides which cells show the live desktop instead of the (slightly late) corrected picture. Only objects that are
// large enough and whose picture keeps moving are handed over, as a whole; spinners, carets, typing, recoloured text
// and everything that merely lies near something moving keep the correction all the time.
class MotionMap {
public:
    static const int CELL = 8;
    static const int START = 48, KEEP = 24;  // moving cells an object needs to be handed over / to stay so
    static const int GAP = 2;                // moving cells up to 2 * GAP cells apart belong to the same object

    void Resize(int w, int h) {
        cw = (w + CELL - 1) / CELL;
        ch = (h + CELL - 1) / CELL;
        const size_t n = (size_t)cw * ch;
        first.assign(n, -1e18);
        until.assign(n, -1e18);
        count.assign(n, 0);
        mask.assign(n, 0);
        active = false;
        on = switched = 0;
    }
    int W() const { return cw; }
    int H() const { return ch; }
    const std::vector<uint8_t>& Mask() const { return mask; }
    bool Active() const { return active; }
    int Count() const { return on; }           // cells currently handed over
    int Switched() const { return switched; }  // cells changed by the last Update that returned true

    // Result of one capture: a CellChange per cell
    void Add(const uint8_t* cells, double now, int frames, double windowMs, double settleMs) {
        for (int y = 0; y < ch; y++)
            for (int x = 0; x < cw; x++) {
                const size_t i = (size_t)y * cw + x;
                if (cells[i] == CELL_SAME) continue;
                if (mask[i] || now < until[i]) { until[i] = now + settleMs; active = true; continue; }
                if (cells[i] != CELL_MOVED) continue;
                if (now - first[i] > windowMs) { first[i] = now; count[i] = 1; }
                else count[i]++;
                // the front of an object that is already handed over joins it at once
                if (count[i] >= frames || NearMask(x, y)) { until[i] = now + settleMs; active = true; }
            }
    }

    // Brings the mask up to date. True if it changed; box = changed cells (left, top, right, bottom; exclusive).
    bool Update(double now, int box[4] = nullptr) {
        if (!active) return false;
        const size_t n = mask.size();
        hot.assign(n, 0);
        bool any = false;
        for (size_t i = 0; i < n; i++)
            if (now < until[i]) hot[i] = 1, any = true;
        active = any;
        next.assign(n, 0);
        if (any) {
            Spread(hot, area, 1);    // closing: fills the gaps between the moving cells of an object,
            Spread(area, area, 0);   // never grows past its outline
            Objects();
        }
        int b[4] = {cw, ch, 0, 0};
        on = switched = 0;
        for (int y = 0; y < ch; y++)
            for (int x = 0; x < cw; x++) {
                const size_t i = (size_t)y * cw + x;
                on += next[i] != 0;
                if (next[i] == mask[i]) continue;
                switched++;
                b[0] = std::min(b[0], x); b[1] = std::min(b[1], y);
                b[2] = std::max(b[2], x + 1); b[3] = std::max(b[3], y + 1);
            }
        mask.swap(next);
        if (box) memcpy(box, b, sizeof b);
        return b[2] > 0;
    }

    void Clear() {
        std::fill(until.begin(), until.end(), -1e18);
        std::fill(count.begin(), count.end(), (uint16_t)0);
        active = true;  // the next Update empties the mask
    }

    // True if every rectangle, grown by the reach of the filter, lies on handed-over cells: nothing to draw
    template <class Rect>
    bool Covers(const std::vector<Rect>& rects, long w, long h, long mx, long my) const {
        for (const Rect& r : rects) {
            const int x0 = (int)(std::max(0L, r.left - mx) / CELL), x1 = (int)((std::min(w, r.right + mx) - 1) / CELL);
            const int y0 = (int)(std::max(0L, r.top - my) / CELL), y1 = (int)((std::min(h, r.bottom + my) - 1) / CELL);
            for (int y = y0; y <= y1; y++)
                for (int x = x0; x <= x1; x++)
                    if (!mask[(size_t)y * cw + x]) return false;
        }
        return !rects.empty();
    }

private:
    bool NearMask(int x, int y) const {
        for (int v = std::max(0, y - GAP); v <= std::min(ch - 1, y + GAP); v++)
            for (int u = std::max(0, x - GAP); u <= std::min(cw - 1, x + GAP); u++)
                if (mask[(size_t)v * cw + u]) return true;
        return false;
    }

    // Sets dst to 1 within GAP cells (a square) of any cell of value v, else to the other value. Outside the screen
    // counts as neither value.
    void Spread(const std::vector<uint8_t>& src, std::vector<uint8_t>& dst, uint8_t v) {
        tmp.assign(src.size(), (uint8_t)!v);
        for (int y = 0; y < ch; y++) {
            int last = -1000;
            const uint8_t* s = &src[(size_t)y * cw];
            uint8_t* d = &tmp[(size_t)y * cw];
            for (int x = 0; x < cw; x++) { if (s[x] == v) last = x; if (x - last <= GAP) d[x] = v; }
            last = cw + 1000;
            for (int x = cw - 1; x >= 0; x--) { if (s[x] == v) last = x; if (last - x <= GAP) d[x] = v; }
        }
        dst.assign(src.size(), (uint8_t)!v);
        for (int y = 0; y < ch; y++)
            for (int k = std::max(0, y - GAP); k <= std::min(ch - 1, y + GAP); k++) {
                const uint8_t* s = &tmp[(size_t)k * cw];
                uint8_t* d = &dst[(size_t)y * cw];
                for (int x = 0; x < cw; x++) if (s[x] == v) d[x] = v;
            }
    }

    // Copies the connected areas that are large enough to `next`
    void Objects() {
        for (int i0 = 0; i0 < (int)area.size(); i0++) {
            if (area[i0] != 1) continue;
            stack.assign(1, i0);
            area[i0] = 2;
            int moving = 0;
            bool was = false;
            for (size_t k = 0; k < stack.size(); k++) {
                const int i = stack[k], x = i % cw, y = i / cw;
                moving += hot[i];
                was = was || mask[i];
                for (int v = std::max(0, y - 1); v <= std::min(ch - 1, y + 1); v++)
                    for (int u = std::max(0, x - 1); u <= std::min(cw - 1, x + 1); u++) {
                        const int j = v * cw + u;
                        if (area[j] == 1) { area[j] = 2; stack.push_back(j); }
                    }
            }
            if (moving >= (was ? KEEP : START))
                for (int i : stack) next[i] = 255;
        }
    }

    int cw = 0, ch = 0, on = 0, switched = 0;
    bool active = false;
    std::vector<double> first, until;
    std::vector<uint16_t> count;
    std::vector<uint8_t> mask, hot, area, next, tmp;
    std::vector<int> stack;
};
