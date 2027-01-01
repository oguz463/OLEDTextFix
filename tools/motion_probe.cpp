// Measures, on the live desktop, how often the motion bypass would switch the correction off and on.
// Captures the primary display like the app does and runs the same rules on every frame (nothing is shown or changed).
//   g++ -std=c++17 -O2 -static -o motion_probe.exe tools/motion_probe.cpp -ld3d11 -ldxgi && motion_probe 15
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include "../src/core.h"

// The rule of v1.3.1: every 64x64 tile touched by a reported rectangle counts as changed
struct OldTiles {
    int tw, th;
    std::vector<double> first, until;
    std::vector<int> count, flips;
    std::vector<uint8_t> on;
    OldTiles(int w, int h) : tw((w + 63) / 64), th((h + 63) / 64), first(tw * th, -1e9), until(tw * th, -1e9), count(tw * th), flips(tw * th), on(tw * th) {}
    void Mark(const std::vector<RECT>& rects, double now) {
        for (const RECT& r : rects)
            for (int y = r.top / 64; y <= (r.bottom - 1) / 64; y++)
                for (int x = r.left / 64; x <= (r.right - 1) / 64; x++) {
                    int i = y * tw + x;
                    if (now < until[i]) { until[i] = now + 250; continue; }
                    if (now - first[i] > 120) { first[i] = now; count[i] = 1; }
                    else if (++count[i] >= 3) until[i] = now + 250;
                }
    }
    void Step(double now) {
        for (size_t i = 0; i < on.size(); i++) {
            uint8_t v = now < until[i];
            if (v != on[i]) { on[i] = v; flips[i]++; }
        }
    }
};

int main(int argc, char** argv) {
    const double secs = argc > 1 ? atof(argv[1]) : 15;
    IDXGIFactory1* f = nullptr;
    CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&f);
    IDXGIAdapter1* ad = nullptr;
    IDXGIOutput* out = nullptr;
    for (UINT a = 0; f && !out && f->EnumAdapters1(a, &ad) == S_OK; a++)
        for (UINT o = 0; ad->EnumOutputs(o, &out) == S_OK; o++) {
            DXGI_OUTPUT_DESC d{};
            out->GetDesc(&d);
            if (d.DesktopCoordinates.left == 0 && d.DesktopCoordinates.top == 0) break;
            out->Release();
            out = nullptr;
        }
    if (!out) { puts("no primary output"); return 1; }
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    IDXGIAdapter* oad = nullptr;
    out->GetParent(__uuidof(IDXGIAdapter), (void**)&oad);
    if (FAILED(D3D11CreateDevice(oad, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx))) return 1;
    IDXGIOutput1* o1 = nullptr;
    out->QueryInterface(__uuidof(IDXGIOutput1), (void**)&o1);
    IDXGIOutputDuplication* dup = nullptr;
    HRESULT hr = o1->DuplicateOutput(dev, &dup);
    if (FAILED(hr)) { printf("DuplicateOutput 0x%08lx\n", (unsigned long)hr); return 1; }
    DXGI_OUTDUPL_DESC dd{};
    dup->GetDesc(&dd);
    const int w = (int)dd.ModeDesc.Width, h = (int)dd.ModeDesc.Height;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w; td.Height = h; td.MipLevels = td.ArraySize = 1; td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_STAGING; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* stage = nullptr;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &stage))) return 1;

    std::vector<uint32_t> shadow((size_t)w * h);
    std::vector<uint8_t> meta;
    OldTiles old(w, h);
    MotionMap neu;
    neu.Resize(w, h);
    std::vector<int> newFlips(neu.Mask().size());
    std::vector<uint8_t> newLast = neu.Mask();
    int newSwitches = 0, newMax = 0;
    std::vector<uint32_t> before;
    std::vector<int> really(old.on.size());  // frames in which a pixel of the tile really changed
    bool have = false;
    int updates = 0, overReported = 0;
    double reported = 0, changedPx = 0;
    RECT worst{};
    double worstWaste = 0;
    LARGE_INTEGER fq, t0, t;
    QueryPerformanceFrequency(&fq);
    QueryPerformanceCounter(&t0);
    for (;;) {
        QueryPerformanceCounter(&t);
        const double now = (t.QuadPart - t0.QuadPart) * 1000.0 / fq.QuadPart;
        if (now > secs * 1000) break;
        old.Step(now);
        if (neu.Update(now)) {
            int on = 0;
            for (size_t i = 0; i < newLast.size(); i++) {
                if (newLast[i] != neu.Mask()[i]) { newFlips[i]++; newSwitches++; }
                on += neu.Mask()[i] != 0;
            }
            if (on > newMax) newMax = on;
            newLast = neu.Mask();
        }
        DXGI_OUTDUPL_FRAME_INFO fi{};
        IDXGIResource* res = nullptr;
        hr = dup->AcquireNextFrame(5, &fi, &res);
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) continue;
        if (FAILED(hr)) { printf("capture lost 0x%08lx\n", (unsigned long)hr); break; }
        std::vector<RECT> rects;
        if (!have) rects.push_back(RECT{0, 0, w, h});
        else if (fi.LastPresentTime.QuadPart && fi.TotalMetadataBufferSize) {
            meta.resize(fi.TotalMetadataBufferSize);
            UINT n = 0;
            if (SUCCEEDED(dup->GetFrameMoveRects((UINT)meta.size(), (DXGI_OUTDUPL_MOVE_RECT*)meta.data(), &n)))
                for (UINT i = 0; i < n / sizeof(DXGI_OUTDUPL_MOVE_RECT); i++) rects.push_back(((DXGI_OUTDUPL_MOVE_RECT*)meta.data())[i].DestinationRect);
            if (SUCCEEDED(dup->GetFrameDirtyRects((UINT)meta.size(), (RECT*)meta.data(), &n)))
                for (UINT i = 0; i < n / sizeof(RECT); i++) rects.push_back(((RECT*)meta.data())[i]);
        }
        if (!rects.empty()) {
            ID3D11Texture2D* tex = nullptr;
            res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&tex);
            double area = 0;
            for (RECT& r : rects) {
                r.left = std::max(0L, r.left); r.top = std::max(0L, r.top);
                r.right = std::min<LONG>(w, r.right); r.bottom = std::min<LONG>(h, r.bottom);
                if (r.right <= r.left || r.bottom <= r.top) { r = RECT{0, 0, 1, 1}; }
                D3D11_BOX b{(UINT)r.left, (UINT)r.top, 0, (UINT)r.right, (UINT)r.bottom, 1};
                ctx->CopySubresourceRegion(stage, 0, r.left, r.top, 0, tex, 0, &b);
                area += (double)(r.right - r.left) * (r.bottom - r.top);
            }
            D3D11_MAPPED_SUBRESOURCE m;
            if (SUCCEEDED(ctx->Map(stage, 0, D3D11_MAP_READ, 0, &m))) {
                std::vector<uint8_t> hit(old.on.size());
                double px = 0;
                before = shadow;
                for (const RECT& r : rects) {
                    double rpx = 0;
                    for (LONG y = r.top; y < r.bottom; y++) {
                        const uint32_t* sp = (const uint32_t*)((const uint8_t*)m.pData + (size_t)y * m.RowPitch);
                        uint32_t* dp = &shadow[(size_t)y * w];
                        for (LONG x = r.left; x < r.right; x++)
                            if ((sp[x] ^ dp[x]) & 0xffffff) { dp[x] = sp[x]; rpx++; hit[(y / 64) * old.tw + x / 64] = 1; }
                    }
                    double waste = (double)(r.right - r.left) * (r.bottom - r.top) - rpx;
                    if (have && waste > worstWaste && (r.right - r.left) < w * 0.9) { worstWaste = waste; worst = r; }
                    px += rpx;
                }
                ctx->Unmap(stage, 0);
                if (have) {
                    std::vector<uint8_t> cells(neu.Mask().size(), CELL_SAME);
                    for (int cy = 0; cy < neu.H(); cy++)
                        for (int cx = 0; cx < neu.W(); cx++)
                            if (hit[(cy / 8) * old.tw + cx / 8])
                                cells[(size_t)cy * neu.W() + cx] = (uint8_t)ClassifyCell(&before[(size_t)cy * 8 * w + cx * 8], &shadow[(size_t)cy * 8 * w + cx * 8], w, std::min(8, w - cx * 8), std::min(8, h - cy * 8));
                    neu.Add(cells.data(), now, 3, 120, 250);
                    updates++;
                    reported += area;
                    changedPx += px;
                    if (area > 20 * px) overReported++;
                    for (size_t i = 0; i < hit.size(); i++) really[i] += hit[i];
                    if (area < 0.25 * w * h) old.Mark(rects, now);  // v1.3.1 takes these as reported
                    else {                                           // and narrows the large ones to the changed tiles
                        std::vector<unsigned char> ch(hit.begin(), hit.end());
                        auto fine = RefineRects(rects, ch, old.tw, old.th, 64, (long)w, (long)h);
                        old.Mark(fine, now);
                    }
                }
                have = true;
            }
            tex->Release();
        }
        res->Release();
        dup->ReleaseFrame();
    }
    int oldFlips = 0, oldTiles = 0, stillFlips = 0, stillTiles = 0;
    for (size_t i = 0; i < old.flips.size(); i++) {
        oldFlips += old.flips[i];
        oldTiles += old.flips[i] > 0;
        if (old.flips[i] && !really[i]) { stillFlips += old.flips[i]; stillTiles++; }
    }
    printf("%.0f s, %d desktop updates (%.0f/s)\n", secs, updates, updates / secs);
    printf("average update: %.0f px reported, %.0f px really changed; %d updates report more than 20x too much\n",
           updates ? reported / updates : 0, updates ? changedPx / updates : 0, overReported);
    printf("most over-reported rectangle: x%ld y%ld %ldx%ld\n", worst.left, worst.top, worst.right - worst.left, worst.bottom - worst.top);
    printf("v1.3.1 rule: %d off/on switches in %d squares of 64x64\n", oldFlips, oldTiles);
    printf("   of those, in squares where NO pixel changed at all: %d switches in %d squares\n", stillFlips, stillTiles);
    int cellsHit = 0, worstCell = 0;
    for (int f : newFlips) { cellsHit += f > 0; worstCell = std::max(worstCell, f); }
    int worstOld = 0;
    for (int f : old.flips) worstOld = std::max(worstOld, f);
    printf("screen area switched, in 64x64 squares: v1.3.1 %d, per-object rule %.1f (%d cells of 8x8, largest %d cells at once)\n",
           oldFlips, newSwitches / 64.0, cellsHit, newMax);
    printf("most switches at one place: v1.3.1 %d, per-object rule %d\n", worstOld, worstCell);
    return 0;
}
