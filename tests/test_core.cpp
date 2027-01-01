// Native tests for the pure logic in src/core.h. Build and run: sh tests/run.sh
#include "../src/core.h"
#include "ct_text.h"
#include <cstdio>
#include <cstdlib>
#include <string>

static int g_fail = 0, g_n = 0;
#define CHECK(cond) do { g_n++; if (!(cond)) { g_fail++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)
static bool Near(float a, float b, float e = 1e-5f) { return fabsf(a - b) <= e; }

static void TestKernels() {
    for (int kind : {K_CATMULL, K_BALANCED, K_SMOOTH}) {
        for (float t = 0; t < 1.0f; t += 0.0625f) {
            float w[4];
            KernelWeights(t, kind, w);
            CHECK(Near(w[0] + w[1] + w[2] + w[3], 1.0f));
        }
    }
    float w[4];
    KernelWeights(0.0f, K_CATMULL, w);  // exactly on a sample: identity
    CHECK(Near(w[0], 0) && Near(w[1], 1) && Near(w[2], 0) && Near(w[3], 0));
    KernelWeights(0.5f, K_CATMULL, w);  // Catmull-Rom half-way: (-1, 9, 9, -1) / 16
    CHECK(Near(w[0], -1 / 16.0f) && Near(w[1], 9 / 16.0f) && Near(w[2], 9 / 16.0f) && Near(w[3], -1 / 16.0f));
    KernelWeights(0.5f, K_SMOOTH, w);  // symmetric about the half-way point
    CHECK(Near(w[0], w[3]) && Near(w[1], w[2]));
    int base;
    ChannelTaps(0.0f, K_CATMULL, base, w);
    CHECK(base == -1 && Near(w[1], 1));
    ChannelTaps(-1.5f, K_CATMULL, base, w);  // floor(-1.5) = -2, taps start at -3
    CHECK(base == -3);
    ChannelTaps(5.0f, K_CATMULL, base, w);   // clamped to +2
    CHECK(base == 1 && Near(w[1], 1));
    ChannelTaps(-9.0f, K_CATMULL, base, w);  // clamped to -2
    CHECK(base == -3 && Near(w[1], 1));
}

static void TestVersions() {
    CHECK(IsNewerVersion("v1.2.0", "1.1.9"));
    CHECK(IsNewerVersion("1.10", "1.9"));
    CHECK(!IsNewerVersion("v1.2", "1.2.0"));      // equal after padding
    CHECK(!IsNewerVersion("1.1.0", "1.2.0"));
    CHECK(!IsNewerVersion("garbage", "1.0.0"));
    CHECK(!IsNewerVersion("1.0.1", "garbage"));
    CHECK(IsNewerVersion("1.0.1", "1.0"));
    std::vector<int> v;
    CHECK(ParseVersion("V2.3.4-beta", v) && v.size() == 3 && v[0] == 2 && v[2] == 4);
    CHECK(!ParseVersion("", v));
}

static void TestWoledNames() {
    CHECK(NameIsWoled(L"27\" 1440p 480 Hz WOLED — RGWB (2024-2025)"));
    CHECK(NameIsWoled(L"Any WOLED — RWBG"));
    CHECK(!NameIsWoled(L"RGB stripe (Tandem RGB WOLED / QD-OLED V-Stripe) — no correction"));
    CHECK(!NameIsWoled(L"27\" 1440p QD-OLED"));
    CHECK(!NameIsWoled(L"My preset"));
}

// ---- ClearType colour-removal gate

static float Lum(const float* c) { return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2]; }
static float Chroma(const float* c) {
    float y = Lum(c), a = c[0] - y, b = c[1] - y, d = c[2] - y;
    return sqrtf(a * a + b * b + d * d);
}

// Grey text in RGB ClearType: subpixel coverage low-passed with the FIR [1 2 3 2 1]/9 (the classic ClearType filter),
// then read as R,G,B of consecutive subpixels. A white 2-px stem on black, optionally with a coloured foreground.
static void MakeText(float px[24][3], float x0sub, float widthSub, const float fg[3], bool bgr) {
    float cov[3 * 24 + 8] = {};
    for (int k = 0; k < 3 * 24; k++) cov[k + 4] = (k >= x0sub && k < x0sub + widthSub) ? 1.0f : 0.0f;
    static const float f[5] = {1, 2, 3, 2, 1};
    for (int x = 0; x < 24; x++)
        for (int ch = 0; ch < 3; ch++) {
            int k = 3 * x + ch;
            float s = 0;
            for (int j = 0; j < 5; j++) s += f[j] * cov[k + 4 - 2 + j];
            s /= 9.0f;
            int outCh = bgr ? 2 - ch : ch;
            px[x][outCh] = s * fg[outCh];
        }
}

static void TestGate() {
    const float white[3] = {1, 1, 1};
    CtParams P;
    float px[24][3], win[7][3], o[3];

    // 1. Pure grey input is returned unchanged for every window position.
    float grey[24][3];
    for (int x = 0; x < 24; x++) grey[x][0] = grey[x][1] = grey[x][2] = (x % 5) * 0.2f;
    for (int x = 3; x < 21; x++) {
        for (int i = 0; i < 7; i++) memcpy(win[i], grey[x + i - 3], sizeof win[i]);
        CtGate(win, P, o);
        CHECK(Near(o[0], grey[x][0], 1e-4f) && Near(o[1], grey[x][1], 1e-4f) && Near(o[2], grey[x][2], 1e-4f));
    }

    // 2. ClearType text: the gate fires on edge pixels and chroma shrinks; luminance of every pixel is preserved.
    for (int bgr = 0; bgr < 2; bgr++) {
        MakeText(px, 30.0f, 6.0f, white, bgr != 0);
        P.bgr = bgr != 0;
        float maxG = 0, chromaBefore = 0, chromaAfter = 0;
        for (int x = 3; x < 21; x++) {
            for (int i = 0; i < 7; i++) memcpy(win[i], px[x + i - 3], sizeof win[i]);
            float g = CtGate(win, P, o);
            maxG = std::max(maxG, g);
            chromaBefore += Chroma(px[x]);
            chromaAfter += Chroma(o);
            CHECK(Near(Lum(o), Lum(px[x]), 1e-4f));
            for (int k = 0; k < 3; k++) CHECK(o[k] >= -1e-4f && o[k] <= 1.0001f);
        }
        printf("  ClearType %s: max gate %.2f, chroma sum %.3f -> %.3f\n", bgr ? "BGR" : "RGB", maxG, chromaBefore, chromaAfter);
        CHECK(maxG > 0.5f);
        CHECK(chromaAfter < 0.5f * chromaBefore);
    }

    // 3. Wrong orientation: ClearType BGR text read as RGB must not be 'cleaned' better than the right orientation.
    {
        MakeText(px, 30.0f, 6.0f, white, true);
        float afterRight = 0, afterWrong = 0;
        for (int wrong = 0; wrong < 2; wrong++) {
            P.bgr = wrong == 0;
            for (int x = 3; x < 21; x++) {
                for (int i = 0; i < 7; i++) memcpy(win[i], px[x + i - 3], sizeof win[i]);
                CtGate(win, P, o);
                (wrong ? afterWrong : afterRight) += Chroma(o);
            }
        }
        CHECK(afterRight <= afterWrong + 1e-4f);
    }

    // 4. Saturated coloured UI (1-px red/blue checkerboard, coloured 1-px lines) is left untouched.
    {
        float ui[24][3];
        for (int x = 0; x < 24; x++) {
            bool a = x % 2 == 0;
            ui[x][0] = a ? 0.9f : 0.0f; ui[x][1] = 0.05f; ui[x][2] = a ? 0.0f : 0.9f;
        }
        P.bgr = false;
        for (int x = 3; x < 21; x++) {
            for (int i = 0; i < 7; i++) memcpy(win[i], ui[x + i - 3], sizeof win[i]);
            float g = CtGate(win, P, o);
            CHECK(g < 0.05f);
            CHECK(Near(o[0], ui[x][0], 0.05f) && Near(o[2], ui[x][2], 0.05f));
        }
    }

    // 5. A flat saturated colour field (no luma contrast) is untouched.
    {
        float c[7][3];
        for (auto& p : c) { p[0] = 0.8f; p[1] = 0.2f; p[2] = 0.1f; }
        float g = CtGate(c, P, o);
        CHECK(g == 0.0f && Near(o[0], 0.8f) && Near(o[1], 0.2f) && Near(o[2], 0.1f));
    }

    // 6. amount = 0 disables the effect.
    {
        MakeText(px, 30.0f, 6.0f, white, false);
        P.amount = 0;
        P.bgr = false;
        for (int x = 3; x < 21; x++) {
            for (int i = 0; i < 7; i++) memcpy(win[i], px[x + i - 3], sizeof win[i]);
            CtGate(win, P, o);
            CHECK(Near(o[0], px[x][0]) && Near(o[1], px[x][1]) && Near(o[2], px[x][2]));
        }
    }
}


struct TRect { long left, top, right, bottom; };
static void TestRefine() {
    const int tile = 64, tw = 4, th = 3;  // 250 x 150 screen: last column/row tiles are partial
    std::vector<unsigned char> ch(tw * th, 0);
    std::vector<TRect> full{{0, 0, 250, 150}};
    CHECK(RefineRects(full, ch, tw, th, tile, 250, 150).empty());  // nothing changed
    ch[1 * tw + 1] = ch[1 * tw + 2] = 1;                            // a run of two tiles in row 1
    auto r = RefineRects(full, ch, tw, th, tile, 250, 150);
    CHECK(r.size() == 1 && r[0].left == 64 && r[0].top == 64 && r[0].right == 192 && r[0].bottom == 128);
    ch.assign(tw * th, 0);
    ch[2 * tw + 3] = 1;                                             // partial corner tile is clipped to the screen
    r = RefineRects(full, ch, tw, th, tile, 250, 150);
    CHECK(r.size() == 1 && r[0].left == 192 && r[0].top == 128 && r[0].right == 250 && r[0].bottom == 150);
    // the result never leaves the reported rects (outside them the new capture was not copied)
    std::vector<TRect> two{{10, 10, 70, 70}, {100, 0, 120, 20}};
    ch.assign(tw * th, 1);
    r = RefineRects(two, ch, tw, th, tile, 250, 150);
    long area = 0;
    for (auto& q : r) {
        bool inside = false;
        for (auto& o : two) inside |= q.left >= o.left && q.top >= o.top && q.right <= o.right && q.bottom <= o.bottom;
        CHECK(inside);
        area += (q.right - q.left) * (q.bottom - q.top);
    }
    CHECK(area == 60 * 60 + 20 * 20);
    CHECK(RefineRects(two, std::vector<unsigned char>(2, 1), tw, th, tile, 250, 150).size() == 2);  // bad mask: unchanged
}

static void TestMark() {
    // per-pixel ClearType detection on sRGB-encoded rows: white and coloured ClearType text, never grey text
    const float white[3] = {1, 1, 1}, blue[3] = {0.25f, 0.55f, 1.0f};
    float px[24][3], win[7][3];
    for (const float* col : {white, blue}) {
        MakeText(px, 30.0f, 6.0f, col, false);
        float maxCt = 0, maxGrey = 0;
        for (int x = 3; x < 21; x++) {
            for (int i = 0; i < 7; i++)
                for (int k = 0; k < 3; k++) win[i][k] = CtLinToSrgb(px[x + i - 3][k]);
            maxCt = std::max(maxCt, ClearTypeGate(win, false));
            for (int i = 0; i < 7; i++) {
                const float v = (x + i - 3) >= 8 && (x + i - 3) < 14 ? 1.0f : 0.0f;
                for (int k = 0; k < 3; k++) win[i][k] = v * col[k];
            }
            maxGrey = std::max(maxGrey, ClearTypeGate(win, false));
        }
        CHECK(maxCt > 0.8f);
        CHECK(maxGrey == 0.0f);
    }
}

// A piece of text gets one treatment: every letter pixel of ClearType text counts as ClearType (not about half of them,
// which left coloured fringes), and neither greyscale text right next to it nor icons are drawn into it.
static void TestWholeText() {
    const uint32_t bg = 0x1a1a1a;
    auto share = [&](const CtImage& im, const std::vector<float>& wt, int x0, int y0, int x1, int y1) {
        double sum = 0, n = 0;
        for (int y = y0; y < y1; y++)
            for (int x = x0; x < x1; x++)
                if (im.px[(size_t)y * im.w + x] != bg) { sum += wt[(size_t)y * im.w + x]; n++; }
        return n ? sum / n : -1.0;
    };
    for (uint32_t fg : {0xE8E8E8u, 0x909090u, 0x40C060u, 0xF07070u}) {
        CtImage im(400, 60, bg);
        DrawTextLine(im, 10, 10, 200, fg, true);
        DrawTextLine(im, 204, 10, 390, fg, false);  // greyscale text continues the line
        DrawIcon(im, 300, 36, 20);
        const std::vector<float> wt = ClearTypeWeights(im.px.data(), im.w, im.h, false);
        const double ct = share(im, wt, 10, 10, 200, 21), grey = share(im, wt, 210, 10, 390, 21), icon = share(im, wt, 300, 36, 320, 56);
        if (ct <= 0.95 || grey != 0 || icon >= 0.05) printf("text %06x: ClearType %.2f, grey %.2f, icon %.2f\n", (unsigned)fg, ct, grey, icon);
        CHECK(ct > 0.95);
        CHECK(grey == 0);
        CHECK(icon < 0.05);
    }
}

// ---- per-object motion (MotionMap): small synthetic screens run through the same steps as the live capture
struct Screen {
    static const int W = 1280, H = 720;
    std::vector<uint32_t> px = std::vector<uint32_t>((size_t)W * H, 0x1a1a1a);
    static uint32_t Grey(int v) { v = std::min(std::max(v, 0), 255); return (uint32_t)(v << 16 | v << 8 | v); }
    // Text-like coverage 0..1 at a position of an endless page: 20-px lines with 11-px glyphs made of thin strokes
    static float Ink(int x, int y) {
        const int line = y / 20, row = y % 20, col = x / 8, in = x % 8;
        if (y < 0 || x < 0 || row < 4 || row > 14) return 0;
        unsigned s = (unsigned)(line * 7919 + col * 104729 + 12345);
        s ^= s >> 7; s *= 2654435761u; s ^= s >> 13;
        if (s % 7 == 0) return 0;  // space between words
        const int v1 = (int)(s >> 3) % 3, v2 = 4 + (int)(s >> 6) % 3, hb = 4 + (int)(s >> 9) % 11;
        float a = 0;
        if (in == v1 || ((s >> 14 & 1) && in == v2)) a = 1;
        else if (in == v1 + 1) a = 0.35f;
        if (row == hb && in < 7) a = 1;
        return a;
    }
    void Text(int x0, int y0, int w, int h, int sx, int sy, int bg, int fg) {
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) px[(size_t)(y0 + y) * W + x0 + x] = Grey((int)lroundf(bg + (fg - bg) * Ink(x + sx, y + sy)));
    }
    void Fill(int x0, int y0, int w, int h, int v) {
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) px[(size_t)(y0 + y) * W + x0 + x] = Grey(v);
    }
    // a ring with a bright arc that turns (loading circle)
    void Spinner(int cx, int cy, float r, float angle) {
        for (int y = -(int)r - 2; y <= r + 2; y++)
            for (int x = -(int)r - 2; x <= r + 2; x++) {
                float d = sqrtf((float)(x * x + y * y)), a = std::max(0.0f, 1 - fabsf(d - r));
                float c = 0.5f + 0.5f * cosf(atan2f((float)y, (float)x) - angle);
                px[(size_t)(cy + y) * W + cx + x] = Grey((int)(26 + 200 * a * c));
            }
    }
};
struct MotionSim {
    Screen s;
    std::vector<uint32_t> old = s.px;
    MotionMap m;
    double now = 0;
    std::vector<int> flips;
    std::vector<uint8_t> last;
    MotionSim() { m.Resize(Screen::W, Screen::H); flips.assign(m.Mask().size(), 0); last = m.Mask(); }
    void Start() { old = s.px; }
    void Frame(double dt) {
        now += dt;
        std::vector<uint8_t> cells(m.Mask().size(), CELL_SAME);
        for (int cy = 0; cy < m.H(); cy++)
            for (int cx = 0; cx < m.W(); cx++)
                cells[(size_t)cy * m.W() + cx] = ClassifyCell(&old[(size_t)cy * 8 * Screen::W + cx * 8], &s.px[(size_t)cy * 8 * Screen::W + cx * 8], Screen::W, 8, 8);
        m.Add(cells.data(), now, 3, 120, 250);
        m.Update(now);
        for (size_t i = 0; i < last.size(); i++) flips[i] += last[i] != m.Mask()[i];
        last = m.Mask();
        old = s.px;
    }
    int On(int x, int y, int w, int h) const {  // suspended cells that touch this area
        int n = 0;
        for (int cy = y / 8; cy <= (y + h - 1) / 8; cy++)
            for (int cx = x / 8; cx <= (x + w - 1) / 8; cx++) n += m.Mask()[(size_t)cy * m.W() + cx] != 0;
        return n;
    }
    int Flips() const { int n = 0; for (int f : flips) n += f; return n; }
};

static void TestClassifyCell() {
    Screen a, b;
    a.Text(0, 0, 320, 200, 0, 0, 26, 200);
    auto moved = [&](Screen& n) {
        int mv = 0, all = 0;
        for (int y = 0; y < 200; y += 8)
            for (int x = 0; x < 320; x += 8) {
                int c = ClassifyCell(&a.px[(size_t)y * Screen::W + x], &n.px[(size_t)y * Screen::W + x], Screen::W, 8, 8);
                all += c != CELL_SAME;
                mv += c == CELL_MOVED;
            }
        return all ? (float)mv / all : 0.0f;
    };
    CHECK(moved(a) == 0.0f);                                                            // identical
    b.Text(0, 0, 320, 200, 0, 0, 26, 120);  CHECK(moved(b) == 0.0f);                    // text fades
    b.Text(0, 0, 320, 200, 0, 0, 90, 200);  CHECK(moved(b) == 0.0f);                    // selection colour behind it
    b.Text(0, 0, 320, 200, 0, 0, 200, 26);  CHECK(moved(b) == 0.0f);                    // inverted selection
    b.Text(0, 0, 320, 200, 0, 1, 26, 200);  CHECK(moved(b) > 0.6f);                     // scrolled by one pixel
    b.Text(0, 0, 320, 200, 0, 9, 26, 200);  CHECK(moved(b) > 0.8f);                     // scrolled further
    b.Text(0, 0, 320, 200, 3, 0, 26, 200);  CHECK(moved(b) > 0.9f);                     // moved sideways
}

static void TestMotionObjects() {
    {   // Two small animations far apart with still text between them (Claude while it works): nothing is ever suspended
        MotionSim t;
        t.s.Text(100, 100, 900, 480, 0, 0, 26, 200);
        t.Start();
        for (int i = 0; i < 240; i++) {
            t.s.Spinner(60, 120, 9, i * 0.3f);
            t.s.Spinner(1100, 620, 9, i * 0.3f);
            t.s.Text(100, 600, 400, 20, 0, 0, 26, 110 + (int)(60 * sinf(i * 0.2f)));  // shimmering status line
            t.Frame(1000.0 / 60);
        }
        CHECK(t.Flips() == 0);
    }
    {   // A page scrolls: it is suspended as one object, still text beside it never is, and it ends cleanly
        MotionSim t;
        t.s.Text(40, 40, 600, 600, 0, 0, 26, 200);
        t.s.Text(660, 40, 400, 600, 500, 0, 26, 200);
        t.Start();
        for (int i = 1; i <= 120; i++) {
            t.s.Text(40, 40, 600, 600, 0, i * 3, 26, 200);
            t.Frame(1000.0 / 120);
            if (i > 10) CHECK(t.On(48, 56, 576, 560) > 0.97f * 73 * 71);
            CHECK(t.On(664, 40, 390, 600) == 0);
        }
        for (int i = 0; i < 60; i++) t.Frame(1000.0 / 120);
        CHECK(t.On(0, 0, Screen::W, Screen::H) == 0);
        int most = 0;
        for (int f : t.flips) most = std::max(most, f);
        CHECK(most <= 2);  // once off, once on again
    }
    {   // Dragging a selection over text, down and back up: the text keeps its correction all the time
        MotionSim t;
        t.s.Text(40, 40, 800, 400, 0, 0, 26, 200);
        t.Start();
        for (int i = 0; i < 360; i++) {
            const int px = (int)(8000 + 7500 * sinf(i * 0.035f)) / 8 * 8;  // selected length in pixels along the lines
            for (int l = 0; l < 20; l++) {
                const int sel = std::min(std::max(px - l * 800, 0), 800);
                if (sel) t.s.Text(40, 40 + l * 20, sel, 20, 0, l * 20, 90, 200);
                if (sel < 800) t.s.Text(40 + sel, 40 + l * 20, 800 - sel, 20, sel, l * 20, 26, 200);
            }
            t.Frame(1000.0 / 120);
        }
        CHECK(t.Flips() == 0);
    }
    {   // One moving picture 12 px from still text: only the picture is suspended, steadily
        MotionSim t;
        t.s.Text(40, 40, 400, 400, 0, 0, 26, 200);
        t.Start();
        for (int i = 1; i <= 240; i++) {
            t.s.Text(456, 200, 128, 128, i * 5, i * 2, 60, 250);
            t.Frame(1000.0 / 60);
            if (i > 10) CHECK(t.On(456, 200, 128, 128) > 200);
            CHECK(t.On(40, 40, 400, 400) == 0);
        }
        struct R { long left, top, right, bottom; };
        CHECK(t.m.Covers(std::vector<R>{{480, 224, 560, 300}}, Screen::W, Screen::H, 10, 10));   // nothing to draw
        CHECK(!t.m.Covers(std::vector<R>{{460, 224, 560, 300}}, Screen::W, Screen::H, 10, 10));  // the filter reaches out
        CHECK(!t.m.Covers(std::vector<R>{}, Screen::W, Screen::H, 10, 10));
        int most = 0;
        for (int f : t.flips) most = std::max(most, f);
        CHECK(most <= 1);
    }
    {   // A window is dragged across the screen: suspended where it is, released where it was
        MotionSim t;
        for (int i = 0; i < 120; i++) {
            t.s.Fill(0, 0, Screen::W, Screen::H, 26);
            t.s.Text(20 + i * 5, 100, 400, 300, 0, 0, 40, 220);
            t.Frame(1000.0 / 120);
        }
        CHECK(t.On(640, 120, 360, 260) > 0.9f * 45 * 33);
        CHECK(t.On(20, 100, 200, 300) == 0);
    }
    {   // Blinking caret and typing: never suspended
        MotionSim t;
        for (int i = 0; i < 240; i++) {
            if (i % 30 == 0) t.s.Fill(300, 300, 2, 18, i % 60 ? 26 : 220);
            if (i % 8 == 0) t.s.Text(40, 300, 8 + i, 20, 0, 0, 26, 200);
            t.Frame(1000.0 / 60);
        }
        CHECK(t.Flips() == 0);
    }
}

int main() {
    TestKernels();
    TestVersions();
    TestWoledNames();
    TestGate();
    TestRefine();
    TestMark();
    TestWholeText();
    TestClassifyCell();
    TestMotionObjects();
    printf("%d checks, %d failed\n", g_n, g_fail);
    return g_fail ? 1 : 0;
}
