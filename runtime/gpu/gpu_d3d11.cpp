// gpu_d3d11.cpp (T21): GE-Zeichnen und Anzeige mit Direct3D 11. Schnittstelle und Aufteilung: gpu.h.
// Eigener Code, keine PPSSPP-Teile (docs/decisions.md, T21): ge_soft.cpp liefert fertige Dreiecke, hier nur die
// Abbildung des GE-Zustands auf D3D11 (Shader, Blend-/Tiefen-/Rasterzustände) und die Swapchain.
// Abweichungen zur PSP/zum Software-Renderer: Blendfaktoren "2x Alpha" (6-9) ohne Verdopplung, Blend-Op "Betrag" als
// Maximum, zwei verschiedene feste Blendfarben gleichzeitig nur angenähert. 1st nutzt diese Fälle laut Statistik nicht.
#include "gpu.h"

#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "../src/rt.h"
#include "xbrz.h"

namespace rt {

void overlay_draw(HDC dc);   // overlay.cpp (Leistungsanzeige F3), zeichnet per GDI auf den Backbuffer
void cheats_draw(HDC dc, int cw, int ch);    // cheats.cpp

namespace {

template <class T> void release(T*& p) { if (p) { p->Release(); p = nullptr; } }

std::mutex g_mx;   // Immediate Context: Grafik-Thread (Zeichnen) und Spiel-Thread (Anzeige) wechseln sich ab
bool g_ok = false;
int S = 1, W = 480, H = 272;   // Skalierung, Größe der Renderziele
// Breitbild: Renderziele sind WV PSP-Pixel breit (480 = aus). 3D wird um (WV-480)/2 nach rechts geschoben und der
// Scissor über die volle Breite geöffnet: links und rechts wird mehr von der Szene sichtbar, ohne Verzerren. 2D-Bilder
// bleiben in der Mitte; was am linken oder rechten Rand klebt (HUD), bleibt an diesem Rand. Löschen geht über die volle Breite.
int WV = 480;
float WX = 0;   // (WV - 480) / 2: Versatz der Mitte
HWND g_hwnd = nullptr;

ID3D11Device* dev;
ID3D11DeviceContext* ctx;
IDXGISwapChain* sc;
ID3D11RenderTargetView* bb_rtv;
int bb_w, bb_h;
ID3D11VertexShader *vs_ge, *vs_blit;
ID3D11PixelShader *ps_ge, *ps_blit;
ID3D11InputLayout* layout;
ID3D11Buffer *vb, *cb;
UINT vb_pos;
const UINT VB_SIZE = 8u << 20;
ID3D11RasterizerState *rs_ge, *rs_blit, *rs_wire;
ID3D11SamplerState* samplers[8];   // Bit 0 linear, Bit 1 clamp u, Bit 2 clamp v
ID3D11SamplerState* samp_blit;
ID3D11BlendState* blend_none;
ID3D11DepthStencilState* depth_off;
std::unordered_map<uint32_t, ID3D11BlendState*> g_blends;
std::unordered_map<uint32_t, ID3D11DepthStencilState*> g_depths;

struct Target {
    ID3D11Texture2D* tex = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    uint64_t vram_hash = 0;   // Prüfsumme des VRAM-Bereichs beim letzten Abgleich
    bool checked = false;     // in diesem Bild schon abgeglichen
};
struct DepthBuf { ID3D11Texture2D* tex = nullptr; ID3D11DepthStencilView* dsv = nullptr; };
struct TexEntry { ID3D11Texture2D* tex = nullptr; ID3D11ShaderResourceView* srv = nullptr; uint64_t used = 0; };
std::unordered_map<uint32_t, Target> g_targets;      // je Framebuffer-Adresse
std::unordered_map<uint32_t, DepthBuf> g_depthbufs;  // je Tiefenpuffer-Adresse
std::unordered_map<uint64_t, TexEntry> g_textures;   // Texturcache
uint64_t g_frame = 0;
bool g_dirty = true;                       // Pipeline nach der Anzeige neu setzen
ID3D11RenderTargetView* g_cur_rtv = nullptr;
ID3D11Texture2D *g_vram_tex, *g_staging;   // VRAM-Bild (Framebuffer ohne GPU-Zeichnung), Rücklesen
ID3D11ShaderResourceView* g_vram_srv;
ID3D11Texture2D* g_up_tex;                 // VRAM-Inhalt (RGBA, von der CPU geschrieben) zum Übernehmen ins Renderziel
ID3D11ShaderResourceView* g_up_srv;

struct CB {
    float screen[4];   // 2/WV, 2/272, x-Versatz in PSP-Pixeln, -
    float texsize[4];  // 1/w, 1/h, Textur an, -
    float tenv[4];     // Umgebungsfarbe 0..1
    int32_t tf[4];     // Texturfunktion, Alpha aus Textur, Farbverdopplung, Löschmodus
    int32_t at[4];     // Alphatest an, Funktion, Referenz, Maske
};

const char* SHADERS = R"(
cbuffer C : register(b0) { float4 screen; float4 texsize; float4 tenv; int4 tf; int4 at; };
Texture2D T : register(t0);
SamplerState S : register(s0);
struct VI { float4 p : POSITION; float2 uv : TEXCOORD0; float4 c : COLOR0; };
struct VO { float4 p : SV_Position; float2 uv : TEXCOORD0; float4 c : COLOR0; };
VO vs_ge(VI i) {
    VO o;
    float cw = 1.0 / i.p.w;   // Clip-w zurück: GPU interpoliert perspektivisch korrekt wie der Software-Renderer
    o.p = float4(((i.p.x + screen.z) * screen.x - 1.0) * cw, (1.0 - i.p.y * screen.y) * cw, (i.p.z / 65535.0) * cw, cw);
    o.uv = i.uv;
    o.c = i.c;
    return o;
}
bool cmpi(int f, int a, int b) {
    if (f == 0) return false;
    if (f == 1) return true;
    if (f == 2) return a == b;
    if (f == 3) return a != b;
    if (f == 4) return a < b;
    if (f == 5) return a <= b;
    if (f == 6) return a > b;
    return a >= b;
}
float4 ps_ge(VO i) : SV_Target {
    float4 s = i.c;
    if (tf.w != 0) return s;   // Löschmodus: nur Farbe schreiben
    if (texsize.z > 0) {
        float4 t = T.Sample(S, i.uv * texsize.xy);
        bool ta = tf.y != 0;
        if (tf.x == 0) { s.rgb *= t.rgb; if (ta) s.a *= t.a; }
        else if (tf.x == 1) { s.rgb = ta ? s.rgb + (t.rgb - s.rgb) * t.a : t.rgb; }
        else if (tf.x == 2) { s.rgb = s.rgb * (1.0 - t.rgb) + tenv.rgb * t.rgb; if (ta) s.a *= t.a; }
        else if (tf.x == 3) { s.rgb = t.rgb; if (ta) s.a = t.a; }
        else { s.rgb = min(1.0, s.rgb + t.rgb); if (ta) s.a *= t.a; }
        if (tf.z != 0) s.rgb = min(1.0, s.rgb * 2.0);
    }
    if (at.x != 0) {
        int a = (int)floor(s.a * 255.0 + 0.01) & at.w;
        if (!cmpi(at.y, a, at.z & at.w)) discard;
    }
    return s;
}
struct BO { float4 p : SV_Position; float2 uv : TEXCOORD0; };
BO vs_blit(uint id : SV_VertexID) {
    BO o;
    float2 t = float2((id << 1) & 2, id & 2);
    o.uv = t;
    o.p = float4(t.x * 2.0 - 1.0, 1.0 - t.y * 2.0, 0.0, 1.0);
    return o;
}
float4 ps_blit(BO i) : SV_Target { return float4(T.Sample(S, i.uv).rgb, 1.0); }
)";

bool compile(pD3DCompile fn, const char* entry, const char* target, ID3DBlob** out) {
    ID3DBlob* err = nullptr;
    const HRESULT hr = fn(SHADERS, strlen(SHADERS), "gpu_d3d11", nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, out, &err);
    if (FAILED(hr)) psp_log(PSP_LOG_ERROR, "GPU", "Shader %s: %s", entry, err ? (const char*)err->GetBufferPointer() : "?");
    release(err);
    return SUCCEEDED(hr);
}

bool make_backbuffer() {
    ID3D11Texture2D* bb = nullptr;
    if (FAILED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb))) return false;
    D3D11_TEXTURE2D_DESC d;
    bb->GetDesc(&d);
    bb_w = (int)d.Width;
    bb_h = (int)d.Height;
    const HRESULT hr = dev->CreateRenderTargetView(bb, nullptr, &bb_rtv);
    bb->Release();
    return SUCCEEDED(hr);
}

Target& target(uint32_t fb) {
    Target& t = g_targets[fb];
    if (!t.tex) {
        D3D11_TEXTURE2D_DESC d = {};
        d.Width = (UINT)W; d.Height = (UINT)H; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (SUCCEEDED(dev->CreateTexture2D(&d, nullptr, &t.tex))) {
            dev->CreateRenderTargetView(t.tex, nullptr, &t.rtv);
            dev->CreateShaderResourceView(t.tex, nullptr, &t.srv);
            const float black[4] = {0, 0, 0, 0};
            if (t.rtv) ctx->ClearRenderTargetView(t.rtv, black);
        }
    }
    return t;
}

DepthBuf& depthbuf(uint32_t zb) {
    DepthBuf& z = g_depthbufs[zb];
    if (!z.tex) {
        D3D11_TEXTURE2D_DESC d = {};
        d.Width = (UINT)W; d.Height = (UINT)H; d.MipLevels = 1; d.ArraySize = 1;
        d.Format = DXGI_FORMAT_D16_UNORM;   // wie der 16-Bit-Z-Puffer der PSP (Gleich-Vergleiche verhalten sich gleich)
        d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        if (SUCCEEDED(dev->CreateTexture2D(&d, nullptr, &z.tex))) {
            dev->CreateDepthStencilView(z.tex, nullptr, &z.dsv);
            if (z.dsv) ctx->ClearDepthStencilView(z.dsv, D3D11_CLEAR_DEPTH, 0.f, 0);
        }
    }
    return z;
}

D3D11_COMPARISON_FUNC cmp_func(int f) {
    static const D3D11_COMPARISON_FUNC m[8] = {D3D11_COMPARISON_NEVER, D3D11_COMPARISON_ALWAYS, D3D11_COMPARISON_EQUAL,
                                               D3D11_COMPARISON_NOT_EQUAL, D3D11_COMPARISON_LESS, D3D11_COMPARISON_LESS_EQUAL,
                                               D3D11_COMPARISON_GREATER, D3D11_COMPARISON_GREATER_EQUAL};
    return m[f & 7];
}

ID3D11DepthStencilState* depth_state(bool enable, int func, bool write) {
    const uint32_t key = (enable ? 1u : 0u) | ((uint32_t)func << 1) | ((write ? 1u : 0u) << 4);
    auto it = g_depths.find(key);
    if (it != g_depths.end()) return it->second;
    D3D11_DEPTH_STENCIL_DESC d = {};
    d.DepthEnable = enable;
    d.DepthFunc = cmp_func(func);
    d.DepthWriteMask = write ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
    ID3D11DepthStencilState* s = nullptr;
    dev->CreateDepthStencilState(&d, &s);
    return g_depths[key] = s;
}

// PSP-Blendfaktor -> D3D11. fix = feste Farbe (0xE0/0xE1); *need_bf: feste Farbe nötig (über den Blend-Faktor)
D3D11_BLEND blend_factor(int f, bool src, uint32_t fix, bool* need_bf) {
    switch (f) {
    case 0: return src ? D3D11_BLEND_DEST_COLOR : D3D11_BLEND_SRC_COLOR;
    case 1: return src ? D3D11_BLEND_INV_DEST_COLOR : D3D11_BLEND_INV_SRC_COLOR;
    case 2: case 6: return D3D11_BLEND_SRC_ALPHA;          // 6: eigentlich 2x Quell-Alpha
    case 3: case 7: return D3D11_BLEND_INV_SRC_ALPHA;
    case 4: case 8: return D3D11_BLEND_DEST_ALPHA;
    case 5: case 9: return D3D11_BLEND_INV_DEST_ALPHA;
    default:
        fix &= 0xFFFFFF;
        if (fix == 0) return D3D11_BLEND_ZERO;
        if (fix == 0xFFFFFF) return D3D11_BLEND_ONE;
        *need_bf = true;
        return D3D11_BLEND_BLEND_FACTOR;
    }
}

ID3D11BlendState* blend_state(const GpuState& st, float* bf) {
    D3D11_RENDER_TARGET_BLEND_DESC b = {};
    if (st.clear) {
        b.RenderTargetWriteMask = (UINT8)(((st.clear_mask & 0x100) ? 7 : 0) | ((st.clear_mask & 0x200) ? 8 : 0));
    } else {
        b.RenderTargetWriteMask = 7;   // RGB; Alpha (= Stencil der PSP) bleibt wie im Software-Renderer stehen
        if (st.blend) {
            b.BlendEnable = TRUE;
            bool sfix = false, dfix = false;
            b.SrcBlend = blend_factor((int)(st.blendmode & 15), true, st.fixa, &sfix);
            b.DestBlend = blend_factor((int)((st.blendmode >> 4) & 15), false, st.fixb, &dfix);
            if (sfix) {
                for (int i = 0; i < 3; i++) bf[i] = ((st.fixa >> (8 * i)) & 255) / 255.f;
                if (dfix) b.DestBlend = D3D11_BLEND_INV_BLEND_FACTOR;   // zwei feste Farben: angenähert
            } else if (dfix) {
                for (int i = 0; i < 3; i++) bf[i] = ((st.fixb >> (8 * i)) & 255) / 255.f;
            }
            static const D3D11_BLEND_OP ops[8] = {D3D11_BLEND_OP_ADD, D3D11_BLEND_OP_SUBTRACT, D3D11_BLEND_OP_REV_SUBTRACT, D3D11_BLEND_OP_MIN,
                                                  D3D11_BLEND_OP_MAX, D3D11_BLEND_OP_MAX, D3D11_BLEND_OP_ADD, D3D11_BLEND_OP_ADD};
            b.BlendOp = ops[(st.blendmode >> 8) & 7];
            b.SrcBlendAlpha = D3D11_BLEND_ONE;
            b.DestBlendAlpha = D3D11_BLEND_ZERO;
            b.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        }
    }
    const uint32_t key = (uint32_t)b.BlendEnable | ((uint32_t)b.SrcBlend << 1) | ((uint32_t)b.DestBlend << 6) | ((uint32_t)b.BlendOp << 11) |
                         ((uint32_t)b.RenderTargetWriteMask << 14);
    auto it = g_blends.find(key);
    if (it != g_blends.end()) return it->second;
    D3D11_BLEND_DESC d = {};
    d.RenderTarget[0] = b;
    if (!b.BlendEnable) {
        d.RenderTarget[0].SrcBlend = d.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        d.RenderTarget[0].DestBlend = d.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
        d.RenderTarget[0].BlendOp = d.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    }
    ID3D11BlendState* s = nullptr;
    dev->CreateBlendState(&d, &s);
    return g_blends[key] = s;
}

void set_pipeline();

// VRAM-Framebuffer mit dem Stand beim letzten Abgleich vergleichen; hat die CPU ihn geändert (Video), Inhalt ins
// Renderziel kopieren (skaliert). Einmal pro Bild und Renderziel.
void sync_vram(Target& t, uint32_t fb, const uint8_t* mem, uint32_t stride) {
    if (t.checked || !mem || !t.rtv) return;
    t.checked = true;
    if (!stride) stride = 512;
    const size_t bytes = (size_t)stride * 4 * 271 + 480 * 4;
    if (!mem_valid(fb, (uint32_t)bytes)) return;
    const uint8_t* src = mem + fb;
    uint64_t h = 0x5149F00Dull;
    for (size_t i = 0; i + 8 <= bytes; i += 8) {
        uint64_t v;
        memcpy(&v, src + i, 8);
        h = (h ^ v) * 0x9E3779B97F4A7C15ull;
        h ^= h >> 29;
    }
    if (h == t.vram_hash) return;
    const bool first = t.vram_hash == 0;
    t.vram_hash = h;
    if (first) return;   // neues Renderziel: VRAM ist der alte Stand, nicht vom Spiel neu geschrieben
    ctx->UpdateSubresource(g_up_tex, 0, nullptr, src, stride * 4, 0);   // Zeilenabstand des Framebuffers, 480 Pixel breit
    const D3D11_VIEWPORT vp = {WX * S, 0, 480.f * S, (float)H, 0, 1};   // Breitbild: Videobild in der Mitte
    ctx->OMSetRenderTargets(1, &t.rtv, nullptr);
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetState(rs_blit);
    ctx->OMSetBlendState(blend_none, nullptr, 0xFFFFFFFF);
    ctx->OMSetDepthStencilState(depth_off, 0);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vs_blit, nullptr, 0);
    ctx->PSSetShader(ps_blit, nullptr, 0);
    ctx->PSSetShaderResources(0, 1, &g_up_srv);
    ctx->PSSetSamplers(0, 1, &samp_blit);
    ctx->Draw(3, 0);
    ID3D11ShaderResourceView* none = nullptr;
    ctx->PSSetShaderResources(0, 1, &none);
    g_dirty = true;   // Pipeline der GE neu setzen
}

void set_pipeline() {
    ctx->IASetInputLayout(layout);
    const UINT stride = sizeof(GpuVtx), off = 0;
    ctx->IASetVertexBuffers(0, 1, &vb, &stride, &off);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vs_ge, nullptr, 0);
    ctx->PSSetShader(ps_ge, nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, &cb);
    ctx->PSSetConstantBuffers(0, 1, &cb);
    ctx->RSSetState(rs_ge);
    D3D11_VIEWPORT vp = {0, 0, (float)W, (float)H, 0, 1};
    ctx->RSSetViewports(1, &vp);
    g_cur_rtv = nullptr;
    g_dirty = false;
}

void fail(const char* what, HRESULT hr) {
    psp_log(PSP_LOG_ERROR, "GPU", "%s fehlgeschlagen (0x%08lX): weiter mit dem Software-Renderer", what, (unsigned long)hr);
    g_ok = false;
}

} // namespace

bool gpu_init(HWND wnd, int scale, bool warp) {
    std::lock_guard<std::mutex> lk(g_mx);
    S = std::clamp(scale, 1, 8);
    WV = g_opt.widescreen > 0 ? std::max(480, ((int)(272.f * g_opt.widescreen + 0.5f) + 1) & ~1) : 480;
    WX = (WV - 480) / 2.f;
    W = WV * S;
    H = 272 * S;
    if (WV > 480) psp_log(PSP_LOG_INFO, "GPU", "Breitbild: %dx272 (Seitenverhältnis %.2f)", WV, g_opt.widescreen);
    g_hwnd = wnd;
    HMODULE dc = LoadLibraryW(L"d3dcompiler_47.dll");   // Teil von Windows 10/11
    auto compile_fn = dc ? (pD3DCompile)GetProcAddress(dc, "D3DCompile") : nullptr;
    if (!compile_fn) {
        psp_log(PSP_LOG_ERROR, "GPU", "d3dcompiler_47.dll fehlt: weiter mit dem Software-Renderer");
        return false;
    }
    DXGI_SWAP_CHAIN_DESC sd = {};
    sd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;   // GDI-kompatibel: Leistungsanzeige per GetDC auf den Backbuffer
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 1;
    sd.OutputWindow = wnd;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_GDI_COMPATIBLE;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL got;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                               levels, 3, D3D11_SDK_VERSION, &sd, &sc, &dev, &got, &ctx);
    if (FAILED(hr)) { fail("D3D11CreateDeviceAndSwapChain", hr); return false; }
    IDXGIFactory* fac = nullptr;
    if (SUCCEEDED(sc->GetParent(__uuidof(IDXGIFactory), (void**)&fac))) {   // Alt+Enter schaltet unser eigenes Vollbild (window.cpp)
        fac->MakeWindowAssociation(wnd, DXGI_MWA_NO_ALT_ENTER);
        fac->Release();
    }
    ID3DBlob *b_vs = nullptr, *b_ps = nullptr, *b_vsb = nullptr, *b_psb = nullptr;
    const bool shaders = compile(compile_fn, "vs_ge", "vs_4_0", &b_vs) && compile(compile_fn, "ps_ge", "ps_4_0", &b_ps) &&
                         compile(compile_fn, "vs_blit", "vs_4_0", &b_vsb) && compile(compile_fn, "ps_blit", "ps_4_0", &b_psb);
    if (shaders) {
        dev->CreateVertexShader(b_vs->GetBufferPointer(), b_vs->GetBufferSize(), nullptr, &vs_ge);
        dev->CreatePixelShader(b_ps->GetBufferPointer(), b_ps->GetBufferSize(), nullptr, &ps_ge);
        dev->CreateVertexShader(b_vsb->GetBufferPointer(), b_vsb->GetBufferSize(), nullptr, &vs_blit);
        dev->CreatePixelShader(b_psb->GetBufferPointer(), b_psb->GetBufferSize(), nullptr, &ps_blit);
        const D3D11_INPUT_ELEMENT_DESC el[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0}};
        dev->CreateInputLayout(el, 3, b_vs->GetBufferPointer(), b_vs->GetBufferSize(), &layout);
    }
    release(b_vs); release(b_ps); release(b_vsb); release(b_psb);
    if (!shaders || !vs_ge || !ps_ge || !vs_blit || !ps_blit || !layout) { fail("Shader", E_FAIL); return false; }

    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = VB_SIZE; bd.Usage = D3D11_USAGE_DYNAMIC; bd.BindFlags = D3D11_BIND_VERTEX_BUFFER; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    dev->CreateBuffer(&bd, nullptr, &vb);
    bd.ByteWidth = sizeof(CB); bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    dev->CreateBuffer(&bd, nullptr, &cb);
    D3D11_RASTERIZER_DESC rd = {};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;     // wie der Software-Renderer (1st braucht kein Culling)
    rd.DepthClipEnable = FALSE;        // Tiefe wird geklemmt statt abgeschnitten (wie der 16-Bit-Z-Puffer)
    rd.ScissorEnable = TRUE;
    dev->CreateRasterizerState(&rd, &rs_ge);
    rd.FillMode = D3D11_FILL_WIREFRAME;   // Wireframe-Modus: nur 3D-Flächen, 2D bleibt gefüllt (spielbar)
    dev->CreateRasterizerState(&rd, &rs_wire);
    rd.FillMode = D3D11_FILL_SOLID;
    rd.ScissorEnable = FALSE;
    dev->CreateRasterizerState(&rd, &rs_blit);
    for (int i = 0; i < 8; i++) {
        D3D11_SAMPLER_DESC s = {};
        s.Filter = (i & 1) ? D3D11_FILTER_MIN_MAG_MIP_LINEAR : D3D11_FILTER_MIN_MAG_MIP_POINT;
        s.AddressU = (i & 2) ? D3D11_TEXTURE_ADDRESS_CLAMP : D3D11_TEXTURE_ADDRESS_WRAP;
        s.AddressV = (i & 4) ? D3D11_TEXTURE_ADDRESS_CLAMP : D3D11_TEXTURE_ADDRESS_WRAP;
        s.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        s.MaxLOD = D3D11_FLOAT32_MAX;
        dev->CreateSamplerState(&s, &samplers[i]);
    }
    D3D11_SAMPLER_DESC s = {};
    s.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    s.AddressU = s.AddressV = s.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    s.MaxLOD = D3D11_FLOAT32_MAX;
    dev->CreateSamplerState(&s, &samp_blit);
    D3D11_BLEND_DESC bl = {};
    bl.RenderTarget[0].SrcBlend = bl.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bl.RenderTarget[0].DestBlend = bl.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
    bl.RenderTarget[0].BlendOp = bl.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bl.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    dev->CreateBlendState(&bl, &blend_none);
    D3D11_DEPTH_STENCIL_DESC dd = {};
    dev->CreateDepthStencilState(&dd, &depth_off);
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = 480; td.Height = 272; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    dev->CreateTexture2D(&td, nullptr, &g_vram_tex);
    if (g_vram_tex) dev->CreateShaderResourceView(g_vram_tex, nullptr, &g_vram_srv);
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;   // VRAM-Pixel der PSP: R im niedrigsten Byte
    dev->CreateTexture2D(&td, nullptr, &g_up_tex);
    if (g_up_tex) dev->CreateShaderResourceView(g_up_tex, nullptr, &g_up_srv);
    if (!vb || !cb || !rs_ge || !rs_blit || !samp_blit || !blend_none || !depth_off || !g_vram_srv || !g_up_srv || !make_backbuffer()) {
        fail("D3D11-Ressourcen", E_FAIL);
        return false;
    }
    g_ok = true;
    g_dirty = true;
    DXGI_ADAPTER_DESC ad = {};
    IDXGIDevice* xd = nullptr;
    IDXGIAdapter* xa = nullptr;
    if (SUCCEEDED(dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&xd)) && SUCCEEDED(xd->GetAdapter(&xa))) xa->GetDesc(&ad);
    release(xa);
    release(xd);
    char name[128] = {};
    WideCharToMultiByte(CP_UTF8, 0, ad.Description, -1, name, sizeof name - 1, nullptr, nullptr);
    psp_log(PSP_LOG_INFO, "GPU", "Direct3D 11 aktiv: %s, Feature-Level %X, intern %dx%d (%dx)%s", name, (unsigned)got, W, H, S,
            warp ? " (WARP, CPU)" : "");
    return true;
}

bool gpu_active() { return g_ok; }

// xBRZ (T72): nur mit xbrz=on (Häkchen), Stufe nach interner Auflösung
static int xbrz_factor() {
    static const int f = [] {
        const bool on = g_opt.xbrz == "on";   // nur von Hand, nie automatisch
        const int x = !on ? 0 : S >= 6 ? 4 : S >= 4 ? 3 : 2;
        psp_log(PSP_LOG_INFO, "GPU", x ? "xBRZ an: Texturen %dx" : "xBRZ aus", x);
        return x;
    }();
    return f;
}

// RGBA (Bytes) -> xBRZ (ARGB als uint32) -> RGBA, in Streifen auf alle Kerne verteilt
static std::vector<uint32_t> xbrz_upscale(const uint32_t* rgba, int w, int h, int f) {
    auto swap_rb = [](uint32_t c) { return (c & 0xFF00FF00u) | ((c & 0xFF) << 16) | ((c >> 16) & 0xFF); };
    std::vector<uint32_t> src((size_t)w * h), dst((size_t)w * h * f * f);
    for (size_t i = 0; i < src.size(); i++) src[i] = swap_rb(rgba[i]);
    const int parts = std::clamp((int)std::thread::hardware_concurrency(), 1, std::max(1, h / 16));
    std::vector<std::thread> th;
    for (int p = 0; p < parts; p++)
        th.emplace_back([&, p] { xbrz::scale(f, src.data(), dst.data(), w, h, xbrz::ColorFormat::ARGB, {}, h * p / parts, h * (p + 1) / parts); });
    for (auto& t : th) t.join();
    for (auto& c : dst) c = swap_rb(c);
    return dst;
}

size_t gpu_texture_count() { return g_textures.size(); }

bool gpu_has_texture(uint64_t key) {
    std::lock_guard<std::mutex> lk(g_mx);
    return g_textures.count(key) != 0;
}

void gpu_draw(const GpuState& st, const uint32_t* rgba, const GpuVtx* v, int n) {
    if (n < 3) return;
    std::lock_guard<std::mutex> lk(g_mx);
    if (!g_ok) return;
    Target& rt = target(st.fb);
    DepthBuf& zb = depthbuf(st.zb);
    if (!rt.rtv || !zb.dsv) return;
    sync_vram(rt, st.fb, st.mem, st.fbw);   // vor dem ersten Zeichnen im Bild: hat die CPU (Video) hineingeschrieben?
    if (g_dirty) set_pipeline();
    bool wire = g_opt.wireframe && rs_wire && !st.flat && !st.clear && st.ztest;   // 2D-Bilder laufen meist ohne Tiefentest
    if (wire) {   // flach gezeichnet (alle w gleich, keine Perspektive) = Bild/Knopf über den 3D-Weg, bleibt gefüllt
        bool same_w = true;
        for (int i = 1; i < n && same_w; i++) same_w = std::abs(v[i].w - v[0].w) < 1e-6f;
        wire = !same_w;
    }
    ctx->RSSetState(wire ? rs_wire : rs_ge);
    if (g_cur_rtv != rt.rtv) {
        ctx->OMSetRenderTargets(1, &rt.rtv, zb.dsv);
        g_cur_rtv = rt.rtv;
    }
    CB c = {};
    c.screen[0] = 2.f / (float)WV;
    c.screen[1] = 2.f / 272.f;
    float off = 0;   // Breitbild: Versatz dieses Zeichenbefehls (siehe oben)
    bool stretch = false;
    const bool full_sc = st.sx1 <= 0 && st.sx2 >= 479;
    if (WV > 480) {
        bool perspective = false;
        float x0 = 1e9f, x1 = -1e9f;
        for (int i = 0; i < n; i++) {
            x0 = std::min(x0, v[i].x);
            x1 = std::max(x1, v[i].x);
            perspective = perspective || std::abs(v[i].w - v[0].w) > 1e-6f;
        }
        const bool flat2d = !perspective && st.flat;
        if (full_sc && (st.clear || (flat2d && !st.tex_on && x0 <= 1 && x1 >= 479))) {
            c.screen[0] = 2.f / 480.f;   // Löschen und einfarbige Blenden: über die ganze Breite strecken
            stretch = true;
        }
        else if (!flat2d || x1 - x0 > 400) off = WX;    // 3D und breite Bilder: Mitte
        else if (x0 < 32 && x1 - x0 < 240) off = 0;     // HUD am linken Rand
        else if (x1 > 448 && x1 - x0 < 240) off = 2 * WX;   // HUD am rechten Rand
        else off = WX;
    }
    c.screen[2] = off;
    D3D11_RECT sr = {(LONG)((st.sx1 + off) * S), st.sy1 * S, (LONG)((st.sx2 + 1 + off) * S), (st.sy2 + 1) * S};
    if (WV > 480 && full_sc && (off == WX || stretch)) { sr.left = 0; sr.right = W; }   // volle Breite
    if (sr.right <= sr.left || sr.bottom <= sr.top) return;
    ctx->RSSetScissorRects(1, &sr);
    // Textur
    if (st.tex_on && !st.clear) {
        auto it = g_textures.find(st.tex_key);
        if (it == g_textures.end() && rgba) {
            TexEntry e;
            const int f = xbrz_factor();
            std::vector<uint32_t> big;
            if (f) big = xbrz_upscale(rgba, st.tex_w, st.tex_h, f);
            const int tw = f ? st.tex_w * f : st.tex_w, th = f ? st.tex_h * f : st.tex_h;
            D3D11_TEXTURE2D_DESC d = {};
            d.Width = (UINT)tw; d.Height = (UINT)th; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_IMMUTABLE; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            const D3D11_SUBRESOURCE_DATA init = {f ? (const void*)big.data() : (const void*)rgba, (UINT)tw * 4, 0};
            if (SUCCEEDED(dev->CreateTexture2D(&d, &init, &e.tex))) dev->CreateShaderResourceView(e.tex, nullptr, &e.srv);
            it = g_textures.emplace(st.tex_key, e).first;
        }
        if (it != g_textures.end() && it->second.srv) {
            it->second.used = g_frame;
            ctx->PSSetShaderResources(0, 1, &it->second.srv);
            ctx->PSSetSamplers(0, 1, &samplers[(st.linear ? 1 : 0) | (st.clampu ? 2 : 0) | (st.clampv ? 4 : 0)]);
            c.texsize[0] = 1.f / (float)st.tex_w;
            c.texsize[1] = 1.f / (float)st.tex_h;
            c.texsize[2] = 1.f;
        }
    }
    for (int i = 0; i < 3; i++) c.tenv[i] = ((st.tenv >> (8 * i)) & 255) / 255.f;
    c.tf[0] = st.tfunc; c.tf[1] = st.talpha; c.tf[2] = st.tdouble; c.tf[3] = st.clear;
    c.at[0] = st.atest && !st.clear; c.at[1] = st.afunc; c.at[2] = st.aref; c.at[3] = st.amask;
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ctx->Map(cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    memcpy(m.pData, &c, sizeof c);
    ctx->Unmap(cb, 0);
    // Zustände
    float bf[4] = {1, 1, 1, 1};
    ctx->OMSetBlendState(blend_state(st, bf), bf, 0xFFFFFFFF);
    if (st.clear) ctx->OMSetDepthStencilState(depth_state((st.clear_mask & 0x400) != 0, 1, (st.clear_mask & 0x400) != 0), 0);
    else ctx->OMSetDepthStencilState(depth_state(st.ztest, st.zfunc, st.ztest && st.zwrite), 0);
    // Vertices in den Ringpuffer, in Stücken, falls eine Liste größer ist als der Puffer
    const UINT stride = sizeof(GpuVtx), max_v = VB_SIZE / stride / 3 * 3;
    for (int done = 0; done < n;) {
        const UINT cnt = std::min<UINT>((UINT)(n - done), max_v), bytes = cnt * stride;
        D3D11_MAP mode = D3D11_MAP_WRITE_NO_OVERWRITE;
        if (vb_pos + bytes > VB_SIZE) { vb_pos = 0; mode = D3D11_MAP_WRITE_DISCARD; }
        if (FAILED(ctx->Map(vb, 0, mode, 0, &m))) return;
        memcpy((uint8_t*)m.pData + vb_pos, v + done, bytes);
        ctx->Unmap(vb, 0);
        ctx->Draw(cnt, vb_pos / stride);
        vb_pos += bytes;
        done += (int)cnt;
    }
}

bool gpu_has_target(uint32_t fb) {
    std::lock_guard<std::mutex> lk(g_mx);
    return g_ok && g_targets.count(fb) != 0;
}

void gpu_sync_vram(uint32_t fb, const uint8_t* mem, uint32_t stride) {
    std::lock_guard<std::mutex> lk(g_mx);
    auto it = g_targets.find(fb);
    if (g_ok && it != g_targets.end()) sync_vram(it->second, fb, mem, stride);
}

bool gpu_readback(uint32_t fb, uint32_t* out) {
    std::lock_guard<std::mutex> lk(g_mx);
    auto it = g_targets.find(fb);
    if (!g_ok || it == g_targets.end() || !it->second.tex) return false;
    if (!g_staging) {
        D3D11_TEXTURE2D_DESC d = {};
        d.Width = (UINT)W; d.Height = (UINT)H; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(dev->CreateTexture2D(&d, nullptr, &g_staging))) return false;
    }
    ctx->CopyResource(g_staging, it->second.tex);
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ctx->Map(g_staging, 0, D3D11_MAP_READ, 0, &m))) return false;
    for (int y = 0; y < 272; y++) {
        const uint32_t* row = (const uint32_t*)((const uint8_t*)m.pData + (size_t)(y * S) * m.RowPitch) + (size_t)(WX * S);
        for (int x = 0; x < 480; x++) {
            const uint32_t c = row[x * S];
            out[y * 480 + x] = ((c & 255) << 16) | (c & 0xFF00) | ((c >> 16) & 255);
        }
    }
    ctx->Unmap(g_staging, 0);
    return true;
}

namespace {

// Backbuffer als BMP speichern (vor Present: mit DISCARD ist er danach ungültig)
void dump_backbuffer(const char* path) {
    ID3D11Texture2D* bb = nullptr;
    if (FAILED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb))) return;
    D3D11_TEXTURE2D_DESC d;
    bb->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
    ID3D11Texture2D* st = nullptr;
    if (SUCCEEDED(dev->CreateTexture2D(&d, nullptr, &st))) {
        ctx->CopyResource(st, bb);
        D3D11_MAPPED_SUBRESOURCE m;
        FILE* f = fopen(path, "wb");
        if (f && SUCCEEDED(ctx->Map(st, 0, D3D11_MAP_READ, 0, &m))) {
            BITMAPFILEHEADER fh = {};
            BITMAPINFOHEADER ih = {};
            ih.biSize = sizeof ih; ih.biWidth = (LONG)d.Width; ih.biHeight = -(LONG)d.Height; ih.biPlanes = 1; ih.biBitCount = 32;
            fh.bfType = 0x4D42; fh.bfOffBits = sizeof fh + sizeof ih; fh.bfSize = fh.bfOffBits + d.Width * d.Height * 4;
            fwrite(&fh, sizeof fh, 1, f);
            fwrite(&ih, sizeof ih, 1, f);
            for (UINT y = 0; y < d.Height; y++) fwrite((const uint8_t*)m.pData + (size_t)y * m.RowPitch, 4, d.Width, f);
            ctx->Unmap(st, 0);
            psp_log(PSP_LOG_INFO, "GPU", "Anzeige gespeichert: %s (%ux%u)", path, d.Width, d.Height);
        }
        if (f) fclose(f);
        st->Release();
    }
    bb->Release();
}

} // namespace

void gpu_present(uint32_t fb, const uint32_t* vram_pixels, const char* dump_bmp) {
    std::lock_guard<std::mutex> lk(g_mx);
    if (!g_ok) return;
    RECT cr;
    GetClientRect(g_hwnd, &cr);
    const int cw = cr.right, ch = cr.bottom;
    if (cw <= 0 || ch <= 0) return;   // minimiert
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    g_dirty = true;
    if (cw != bb_w || ch != bb_h) {   // Fenstergröße geändert (auch Vollbild): Backbuffer anpassen
        release(bb_rtv);
        const HRESULT hr = sc->ResizeBuffers(0, (UINT)cw, (UINT)ch, DXGI_FORMAT_UNKNOWN, DXGI_SWAP_CHAIN_FLAG_GDI_COMPATIBLE);
        if (FAILED(hr) || !make_backbuffer()) { fail("ResizeBuffers", hr); return; }
    }
    ID3D11ShaderResourceView* src = nullptr;
    auto it = g_targets.find(fb);
    if (it != g_targets.end()) src = it->second.srv;
    else if (vram_pixels) {
        ctx->UpdateSubresource(g_vram_tex, 0, nullptr, vram_pixels, 480 * 4, 0);
        src = g_vram_srv;
    }
    const float black[4] = {0, 0, 0, 1};
    ctx->ClearRenderTargetView(bb_rtv, black);
    if (src) {   // ins Fenster einpassen (Seitenverhältnis 480:272 bzw. Breitbild WV:272, schwarze Ränder)
        const int sw = src == g_vram_srv ? 480 : WV;
        int dw = cw, dh = cw * 272 / sw;
        if (dh > ch) { dh = ch; dw = ch * sw / 272; }
        const D3D11_VIEWPORT vp = {(float)((cw - dw) / 2), (float)((ch - dh) / 2), (float)dw, (float)dh, 0, 1};
        ctx->OMSetRenderTargets(1, &bb_rtv, nullptr);
        ctx->RSSetViewports(1, &vp);
        ctx->RSSetState(rs_blit);
        ctx->OMSetBlendState(blend_none, nullptr, 0xFFFFFFFF);
        ctx->OMSetDepthStencilState(depth_off, 0);
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vs_blit, nullptr, 0);
        ctx->PSSetShader(ps_blit, nullptr, 0);
        ctx->PSSetShaderResources(0, 1, &src);
        ctx->PSSetSamplers(0, 1, &samp_blit);
        ctx->Draw(3, 0);
        ID3D11ShaderResourceView* none = nullptr;
        ctx->PSSetShaderResources(0, 1, &none);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
    }
    IDXGISurface1* surf = nullptr;   // Leistungsanzeige (F3) per GDI auf den Backbuffer
    if (SUCCEEDED(sc->GetBuffer(0, __uuidof(IDXGISurface1), (void**)&surf))) {
        HDC dc = nullptr;
        if (SUCCEEDED(surf->GetDC(FALSE, &dc))) {
            overlay_draw(dc);
            cheats_draw(dc, cw, ch);
            surf->ReleaseDC(nullptr);
        }
        surf->Release();
    }
    if (dump_bmp) dump_backbuffer(dump_bmp);
    for (auto& t : g_targets) t.second.checked = false;   // nächstes Bild: VRAM wieder abgleichen
    const HRESULT hr = sc->Present(0, 0);   // ohne VSync: der Takt kommt vom VBlank der Runtime (wie beim GDI-Weg)
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) fail("Present (Grafikgerät verloren)", hr);
    // Texturcache: lange nicht benutzte Einträge freigeben
    if (++g_frame % 300 == 0 && g_textures.size() > 1024) {
        for (auto t = g_textures.begin(); t != g_textures.end();) {
            if (g_frame - t->second.used > 600) {
                release(t->second.srv);
                release(t->second.tex);
                t = g_textures.erase(t);
            } else {
                ++t;
            }
        }
    }
}

} // namespace rt
