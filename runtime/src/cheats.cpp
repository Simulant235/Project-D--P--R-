// cheats.cpp: Überlebensmodus „Lebensbalken sinkt nicht“ (settings.ini survival=on, Schalter im Launcher).
// Setzt in der Tabelle der Lebensbalken-Änderung je Bewertung die negativen Einträge jedes Bild (VBlank) auf 0.
// Nur 1st (die Alpha baut nur 1st). Adressen im CWCheat-Format (relativ zu 0x08800000), selbst im Speicher gefunden.
#include <windows.h>

#include <cstdint>

#include "rt.h"

namespace rt {

namespace {
struct Line { uint32_t a, b; };
const Line SURVIVAL_1ST[] = {
    {0x20327860, 0x00000000}, {0x20327868, 0x00000000}, {0x2032786C, 0x00000000}, {0x20327870, 0x00000000}, {0x20327874, 0x00000000}};
bool g_logged = false;
} // namespace

void cheats_tick(uint8_t* mem) {
    if (!g_opt.survival || g_opt.game != "1st") return;
    if (g_code_ranges.empty() && time_us() < 5000000) return;   // erst nach dem Laden des Spiels
    if (!g_logged) { psp_log(PSP_LOG_INFO, "CHEAT", "Überlebensmodus an"); g_logged = true; }
    for (const Line& l : SURVIVAL_1ST) {
        const uint32_t a = 0x08800000u + (l.a & 0x0FFFFFFFu);
        if (mem_valid(a, 4)) psp_w32(mem, a, l.b);
    }
}

} // namespace rt
