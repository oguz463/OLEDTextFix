// Windows only: runs the real shaders of src/main.cpp on the GPU and compares them with core.h: PSClassify with
// ClassifyCell, and the ClearType weights (PSCancel, PSCtSum, PSMain) with ClearTypeWeights.
//   g++ -std=c++17 -O2 -static -o test_shader_win.exe tests/test_shader_win.cpp -ld3d11 -ldxgi -ld3dcompiler_47 && test_shader_win
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include "../src/core.h"
#include "ct_text.h"

#define OK(x) do { HRESULT hr_ = (x); if (FAILED(hr_)) { printf("FAILED 0x%08lx: %s\n", (unsigned long)hr_, #x); return 1; } } while (0)

// The weight of the ClearType samples in the corrected picture: with no weight on the first set of samples and the plain
// pixel as the second set, PSMain returns pixel * weight.
static int TestWeights(ID3D11Device* d, ID3D11DeviceContext* c, ID3D11VertexShader* vs, const std::string& s) {
    CtImage im(405, 62, 0x404040);  // not a multiple of 8
    int y = 2;
    for (uint32_t fg : {0xFFFFFFu, 0xA0A0A0u, 0x60F080u}) {
        DrawTextLine(im, 3, y, 180, fg, true);
        DrawTextLine(im, 190, y, 370, fg, false);
        y += 20;
    }
    DrawIcon(im, 375, 20, 25);
    const UINT W = im.w, H = im.h, CW = (W + 7) / 8, CH = (H + 7) / 8;
    struct Pass { const char* name; DXGI_FORMAT fmt; UINT w, h; ID3D11PixelShader* ps; ID3D11Texture2D* t; ID3D11RenderTargetView* rtv; ID3D11ShaderResourceView* srv; };
    Pass P[3] = {{"PSCancel", DXGI_FORMAT_R16G16B16A16_FLOAT, W, H, 0, 0, 0, 0}, {"PSCtSum", DXGI_FORMAT_R16G16_UNORM, CW, CH, 0, 0, 0, 0}, {"PSMain", DXGI_FORMAT_R8G8B8A8_UNORM, W, H, 0, 0, 0, 0}};
    for (Pass& p : P) {
        ID3DBlob *o = nullptr, *e = nullptr;
        OK(D3DCompile(s.data(), s.size(), p.name, nullptr, nullptr, p.name, "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &o, &e));
        OK(d->CreatePixelShader(o->GetBufferPointer(), o->GetBufferSize(), nullptr, &p.ps));
        D3D11_TEXTURE2D_DESC t{p.w, p.h, 1, 1, p.fmt, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0, 0};
        OK(d->CreateTexture2D(&t, nullptr, &p.t));
        OK(d->CreateRenderTargetView(p.t, nullptr, &p.rtv));
        OK(d->CreateShaderResourceView(p.t, nullptr, &p.srv));
    }
    ID3D11Texture2D *src, *st;
    ID3D11ShaderResourceView* in;
    D3D11_TEXTURE2D_DESC t{W, H, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    D3D11_SUBRESOURCE_DATA sd{im.px.data(), W * 4, 0};
    OK(d->CreateTexture2D(&t, &sd, &src));
    OK(d->CreateShaderResourceView(src, nullptr, &in));
    struct { int base[3][4]; float wx[3][4], wy[3][4]; int size[4], tile[4], base2[3][4]; float wx2[3][4], wy2[3][4]; } cb{};
    cb.size[0] = W - 1; cb.size[1] = H - 1; cb.size[2] = 1; cb.tile[0] = 8;
    for (int k = 0; k < 3; k++) cb.wx2[k][0] = cb.wy2[k][0] = 1;
    struct { float gate[4], rough[4]; int mode[4], size[4]; } ct{{0.5f, 0.8f, 0.25f, 1}, {1, 1.3f, 1, 1}, {1, 1, 0, 0}, {(int)W - 1, (int)H - 1, 0, 0}};
    ID3D11Buffer* b[2];
    D3D11_BUFFER_DESC bd{sizeof cb, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    sd.pSysMem = &cb;
    OK(d->CreateBuffer(&bd, &sd, &b[0]));
    bd.ByteWidth = sizeof ct;
    sd.pSysMem = &ct;
    OK(d->CreateBuffer(&bd, &sd, &b[1]));
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetShader(vs, nullptr, 0);
    c->PSSetConstantBuffers(0, 2, b);
    for (int i = 0; i < 3; i++) {
        D3D11_VIEWPORT vp{0, 0, (float)P[i].w, (float)P[i].h, 0, 1};
        c->RSSetViewports(1, &vp);
        c->OMSetRenderTargets(1, &P[i].rtv, nullptr);
        c->PSSetShader(P[i].ps, nullptr, 0);
        c->PSSetShaderResources(0, 1, i ? &P[0].srv : &in);
        if (i == 2) c->PSSetShaderResources(7, 1, &P[1].srv);
        c->Draw(3, 0);
    }
    ID3D11ShaderResourceView* none[8] = {};
    c->PSSetShaderResources(0, 8, none);
    t.Format = P[2].fmt; t.Usage = D3D11_USAGE_STAGING; t.BindFlags = 0; t.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    OK(d->CreateTexture2D(&t, nullptr, &st));
    c->CopyResource(st, P[2].t);
    D3D11_MAPPED_SUBRESOURCE m;
    OK(c->Map(st, 0, D3D11_MAP_READ, 0, &m));
    const std::vector<float> want = ClearTypeWeights(im.px.data(), W, H, false);
    int bad = 0, full = 0;
    for (UINT yy = 0; yy < H; yy++)
        for (UINT x = 0; x < W; x++) {
            const uint32_t v = im.px[yy * W + x];
            const uint8_t* g = (const uint8_t*)m.pData + yy * m.RowPitch + x * 4;
            full += want[yy * W + x] > 0.9f;
            for (int k = 0; k < 3; k++) {
                const float e = (float)(v >> (16 - 8 * k) & 255) * want[yy * W + x];
                if (fabsf(e - (float)g[k]) > 3.0f && bad++ < 10) printf("pixel %u,%u channel %d: GPU %d, CPU %.1f\n", x, yy, k, g[k], e);
            }
        }
    printf("ClearType weights: %u pixels (%d ClearType), %d channel values differ\n", W * H, full, bad);
    return bad || !full ? 1 : 0;
}

int main(int argc, char** argv) {
    std::ifstream f("src/main.cpp", std::ios::binary);
    std::string s((std::istreambuf_iterator<char>(f)), {});
    const std::string open = "kShader[] = R\"HLSL(";
    size_t a = s.find(open), b = s.find(")HLSL\";");
    if (a == s.npos || b == s.npos) { puts("kShader not found"); return 1; }
    s = s.substr(a + open.size(), b - a - open.size());

    const int W = 648, H = 403;  // not a multiple of 8: partial cells at the edges
    ID3D11Device* d; ID3D11DeviceContext* c;
    OK(D3D11CreateDevice(nullptr, argc > 1 ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &d, nullptr, &c));
    ID3DBlob *vb = nullptr, *pb = nullptr, *e = nullptr;
    for (const char* n : {"VSMain", "PSMain", "PSCancel", "PSDiff", "PSReduce8", "PSKeep", "PSCtSum", "PSClassify"}) {
        ID3DBlob* o = nullptr;
        HRESULT hr = D3DCompile(s.data(), s.size(), n, nullptr, nullptr, n, n[0] == 'V' ? "vs_5_0" : "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &o, &e);
        printf("%s: %s\n", n, SUCCEEDED(hr) ? "OK" : e ? (char*)e->GetBufferPointer() : "?");
        if (FAILED(hr)) return 1;
        if (n[0] == 'V') vb = o;
        pb = o;
    }
    ID3D11VertexShader* vs; ID3D11PixelShader* ps;
    OK(d->CreateVertexShader(vb->GetBufferPointer(), vb->GetBufferSize(), nullptr, &vs));
    OK(d->CreatePixelShader(pb->GetBufferPointer(), pb->GetBufferSize(), nullptr, &ps));

    // old picture: noise, strokes and flat areas; new picture: per block one of several changes
    std::vector<uint32_t> o(W * H), n(W * H);
    std::mt19937 rnd(7);
    auto grey = [](int v) { v = std::min(std::max(v, 0), 255); return (uint32_t)(v << 16 | v << 8 | v); };
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            o[y * W + x] = (x / 64 + y / 64) % 4 == 0 ? grey(40) : ((x * 7 / 3 + y / 9) % 5 == 0 || (y * 3 + x / 7) % 11 == 0) ? grey(210) : (rnd() % 9 == 0 ? rnd() & 0xffffff : grey(30));
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            const uint32_t v = o[y * W + x];
            const int g = v & 255;
            uint32_t r = v;
            switch ((x / 32 + 3 * (y / 32)) % 8) {
                case 1: r = grey(60 + g * 6 / 10); break;                            // recoloured
                case 2: r = o[((y + 3) % H) * W + x]; break;                         // moved up
                case 3: r = o[y * W + (x + 1) % W]; break;                           // moved left by one pixel
                case 4: r = x % 32 < 13 ? grey(90 + g / 2) : v; break;              // selection border inside a cell
                case 5: r = grey(30); break;                                         // content gone
                case 6: r = y % 32 < 11 ? grey(250 - g) : v; break;                  // inverted selection border
                case 7: if (rnd() % 40 == 0) r = v ^ 0x010101; break;                // noise
            }
            n[y * W + x] = r;
        }
    ID3D11ShaderResourceView* srv[2];
    const std::vector<uint32_t>* img[2] = {&n, &o};
    for (int i = 0; i < 2; i++) {
        D3D11_TEXTURE2D_DESC t{W, H, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
        D3D11_SUBRESOURCE_DATA sd{img[i]->data(), W * 4, 0};
        ID3D11Texture2D* x;
        OK(d->CreateTexture2D(&t, &sd, &x));
        OK(d->CreateShaderResourceView(x, nullptr, &srv[i]));
    }
    int cbuf[256] = {};
    cbuf[36] = W - 1; cbuf[37] = H - 1;  // sz follows 9 registers
    D3D11_BUFFER_DESC bd{sizeof cbuf, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    D3D11_SUBRESOURCE_DATA cd{cbuf, 0, 0};
    ID3D11Buffer* cb;
    OK(d->CreateBuffer(&bd, &cd, &cb));
    const int cw = (W + 7) / 8, ch = (H + 7) / 8;
    D3D11_TEXTURE2D_DESC t{(UINT)cw, (UINT)ch, 1, 1, DXGI_FORMAT_R8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    ID3D11Texture2D *rt, *st;
    ID3D11RenderTargetView* rtv;
    OK(d->CreateTexture2D(&t, nullptr, &rt));
    OK(d->CreateRenderTargetView(rt, nullptr, &rtv));
    t.Usage = D3D11_USAGE_STAGING; t.BindFlags = 0; t.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    OK(d->CreateTexture2D(&t, nullptr, &st));
    D3D11_VIEWPORT vp{0, 0, (float)cw, (float)ch, 0, 1};
    c->RSSetViewports(1, &vp);
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetShader(vs, nullptr, 0);
    c->PSSetShader(ps, nullptr, 0);
    c->PSSetConstantBuffers(0, 1, &cb);
    c->PSSetShaderResources(2, 2, srv);
    c->OMSetRenderTargets(1, &rtv, nullptr);
    c->Draw(3, 0);
    c->CopyResource(st, rt);
    D3D11_MAPPED_SUBRESOURCE m;
    OK(c->Map(st, 0, D3D11_MAP_READ, 0, &m));
    int bad = 0, kinds[3] = {};
    for (int y = 0; y < ch; y++)
        for (int x = 0; x < cw; x++) {
            const int g = ((const uint8_t*)m.pData)[y * m.RowPitch + x];
            const int r = ClassifyCell(&o[y * 8 * W + x * 8], &n[y * 8 * W + x * 8], W, std::min(8, W - x * 8), std::min(8, H - y * 8));
            kinds[r]++;
            if (g != r && bad++ < 10) printf("cell %d,%d: GPU %d, CPU %d\n", x, y, g, r);
        }
    printf("%d cells (%d same, %d recoloured, %d moved), %d differ\n", cw * ch, kinds[0], kinds[1], kinds[2], bad);
    c->PSSetShaderResources(2, 2, std::vector<ID3D11ShaderResourceView*>(2, nullptr).data());
    return TestWeights(d, c, vs, s) || bad ? 1 : 0;
}
