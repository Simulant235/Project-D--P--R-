// gpu.h (T21): Zeichnen der GE auf der Grafikkarte (Direct3D 11). Der Software-Renderer (ge_soft.cpp) bleibt für
// renderer=soft, ohne Fenster (Tests, --shot) und als Rückfall, wenn D3D11 nicht startet oder das Gerät verloren geht.
//
// Aufteilung: ge_soft.cpp liest weiter die Displaylisten, Vertices, Matrizen, Beleuchtung und Texturen (CPU, bewährt)
// und gibt fertige Dreiecke in PSP-Bildschirmkoordinaten weiter. Hier passieren Rasterung, Texturierung,
// Texturfunktion, Alphatest, Blending, Tiefentest und Scissor auf der GPU, dazu die Anzeige im Fenster (Swapchain).
// Die GPU zeichnet in eigene Renderziele (eines je Framebuffer-Adresse) in interner Auflösung 480x272 mal scale.
// Der VRAM-Framebuffer wird dabei nicht beschrieben: 1st liest das gezeichnete Bild nie zurück
// (docs/analysis/ge-usage.md: keine Texturen aus dem VRAM). Zeigt das Spiel einen Framebuffer, den die GPU nie
// gezeichnet hat, wird der VRAM-Inhalt angezeigt (wie bisher).
// Schreibt die CPU in einen Framebuffer im VRAM (z.B. die Videobilder von sceMpegAvcDecode), merkt das eine
// Prüfsumme des VRAM-Bereichs (einmal pro Bild, vor dem ersten Zeichnen bzw. vor der Anzeige) und übernimmt den
// VRAM-Inhalt ins Renderziel; die GE zeichnet danach darüber.
#pragma once
#include <cstdint>

#include <windows.h>

namespace rt {

struct GpuVtx {     // ein Vertex eines fertigen Dreiecks
    float x, y;     // PSP-Bildschirmpixel (0..480, 0..272)
    float z;        // Tiefe 0..65535 (wie der 16-Bit-Z-Puffer der PSP)
    float w;        // 1/w der Projektion (1 = Through-Modus/Sprite, ohne Perspektive)
    float u, v;     // Texturkoordinaten in Texeln
    uint32_t rgba;  // Farbe, R im niedrigsten Byte
};

struct GpuState {   // GE-Zustand eines Zeichenbefehls
    uint32_t fb, zb;                    // Framebuffer-/Tiefenpuffer-Adresse (wählt das Renderziel)
    uint32_t fbw;                       // Zeilenabstand des Framebuffers in Pixeln
    const uint8_t* mem;                 // PSP-Speicher (VRAM-Inhalt prüfen, siehe oben)
    bool clear;                         // Löschmodus (0xD3)
    bool flat;                          // 2D: Through-Modus oder Sprites (Menüs, Schrift, Noten)
    uint32_t clear_mask;                // 0x100 Farbe, 0x200 Alpha, 0x400 Tiefe
    bool tex_on;
    uint64_t tex_key;                   // Inhalt + Parameter der Textur (Cache-Schlüssel)
    int tex_w, tex_h;
    bool clampu, clampv, linear;
    int tfunc;                          // Texturfunktion (0xC9)
    bool talpha, tdouble;
    uint32_t tenv;                      // Umgebungsfarbe (0xCA)
    bool atest;
    int afunc, aref, amask;
    bool blend;
    uint32_t blendmode, fixa, fixb;     // 0xDF, 0xE0, 0xE1
    bool ztest, zwrite;
    int zfunc;
    int sx1, sy1, sx2, sy2;             // Scissor (inklusive)
};

// Spiel-Thread, nach dem Anlegen des Fensters. false = kein D3D11 (Software-Renderer bleibt).
bool gpu_init(HWND wnd, int scale, bool warp);
bool gpu_active();
// Grafik-Thread: liegt die Textur schon im Cache?
bool gpu_has_texture(uint64_t key);
// Grafik-Thread: Dreiecksliste zeichnen. rgba = dekodierte Textur (tex_w x tex_h, RGBA8), nur wenn nicht im Cache.
void gpu_draw(const GpuState& st, const uint32_t* rgba, const GpuVtx* v, int n);
// Spiel-Thread (VBlank): hat die GPU in diesen Framebuffer gezeichnet?
bool gpu_has_target(uint32_t fb);
// Spiel-Thread (VBlank, vor Rücklesen/Anzeige): von der CPU geänderten VRAM-Inhalt ins Renderziel übernehmen
void gpu_sync_vram(uint32_t fb, const uint8_t* mem, uint32_t stride);
// Spiel-Thread: Bild des Framebuffers auf 480x272 (0x00RRGGBB) zurücklesen (Fall B der Alpha, --shot)
bool gpu_readback(uint32_t fb, uint32_t* out);
// Spiel-Thread: Framebuffer anzeigen. vram_pixels (480x272, 0x00RRGGBB) nur, wenn die GPU ihn nicht gezeichnet hat.
// dump_bmp: angezeigtes Bild (Backbuffer, Fenstergröße) zusätzlich als BMP speichern (--shot mit D3D11)
void gpu_present(uint32_t fb, const uint32_t* vram_pixels, const char* dump_bmp = nullptr);

} // namespace rt
