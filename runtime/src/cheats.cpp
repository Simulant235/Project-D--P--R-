// cheats.cpp: CWCheat-Codes, Stufe 1 (Werte im Speicher). Im Spiel mit F1 ein Menü öffnen, Codes an- und
// ausschalten; eingeschaltete Codes schreibt die Runtime jedes Bild (VBlank) in den Speicher.
// Codes: eingebaute (BUILTIN, unten) und <Datenordner>/cheats/<spiel>.ini im üblichen CWCheat-Format:
//   _S ULJM-05472        (wird ignoriert)
//   _G Spielname         (wird ignoriert)
//   _C0 Name             (_C1 = beim ersten Start an)
//   _L 0x2xxxxxxx 0xyyyyyyyy
// Adressen relativ zu 0x08800000 wie auf der PSP. Unterstützt: 0/1/2 (schreiben 8/16/32 Bit), 3 (erhöhen/verringern),
// 4 und 8 (Reihen schreiben), 5 (kopieren), 6 (Zeiger, einfache Form), 7 (OR/AND/XOR), C (Stopper), D (Bedingungen
// eine Zeile, Joker = Tasten), E (Bedingung über mehrere Zeilen). Codes, die in den Programmcode schreiben, wirken bei uns
// nicht (der Code ist vorab übersetzt): sie werden als „Codeänderung“ markiert und nicht ausgeführt.
// Welche Codes an sind, steht in <Datenordner>/cheats/<spiel>.on (ein Name je Zeile).
#include <windows.h>

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "rt.h"

namespace fs = std::filesystem;

namespace rt {

namespace {
struct Line { uint32_t a, b; };
struct Cheat {
    std::string name;
    std::vector<Line> lines;
    std::vector<Line> off;   // beim Ausschalten einmal ausführen (eingebaute Codes: Originalwerte)
    bool on = false;
    bool undo = false;   // off noch ausführen
    bool code = false;   // schreibt in den Programmcode (wirkt nicht)
    bool bad = false;    // enthält nicht unterstützte Befehle
};

// Eingebaute Codes je Spiel (selbst im Speicher gefunden, nur für unsere Fassungen)
struct Builtin { const char* game; const char* name_de; const char* name_en; std::vector<Line> lines, off; };
const std::vector<Builtin>& builtins();

std::vector<Cheat> g_cheats;
std::mutex g_mx;
std::atomic<bool> g_menu{false};
std::atomic<uint32_t> g_buttons{0};
int g_sel = 0;
fs::path g_dir;
bool g_loaded = false;

uint32_t addr_of(uint32_t x) { return 0x08800000u + (x & 0x0FFFFFFFu); }

bool in_code(uint32_t a) {   // ausführbare ELF-Abschnitte (ohne Abschnittstabelle: Codebereich des Moduls)
    if (!g_code_ranges.empty()) {
        for (const auto& r : g_code_ranges)
            if (a >= r.first && a < r.second) return true;
        return false;
    }
    for (int i = 0; g_psp_modules[i]; i++) {
        const PspModuleDesc* m = g_psp_modules[i];
        if (a >= m->code_addr && a - m->code_addr < m->code_size) return true;
    }
    return false;
}

std::string trim(std::string s) {
    s.erase(0, s.find_first_not_of(" \t\r\n"));
    s.erase(s.find_last_not_of(" \t\r\n") + 1);
    return s;
}

// Zieladressen eines Codes prüfen (nur die direkten Schreibbefehle; reicht für die Markierung)
void classify(Cheat& c) {
    for (size_t i = 0; i < c.lines.size(); i++) {
        const uint32_t t = c.lines[i].a >> 28;
        if (t <= 2 || t == 4 || t == 8 || t == 3 || t == 7) {
            if (in_code(addr_of(c.lines[i].a))) c.code = true;
            if (t == 4 || t == 8) i++;
        } else if (t == 5 || t == 6) {
            i++;
        } else if (t == 0xA || t == 0xB || t == 0xF) {
            c.bad = true;
        }
    }
}

fs::path data_dir() {
    if (g_opt.save_dir.empty()) return {};
    return fs::path(std::u8string(g_opt.save_dir.begin(), g_opt.save_dir.end())).parent_path() / "cheats";
}

void save_state() {
    if (g_dir.empty()) return;
    std::error_code ec;
    fs::create_directories(g_dir, ec);
    std::ofstream o(g_dir / (g_opt.game + ".on"), std::ios::binary);
    for (const auto& c : g_cheats)
        if (c.on) o << c.name << "\n";
}

void load() {
    g_loaded = true;
    if (g_opt.game.empty()) return;
    g_dir = data_dir();
    const bool en = g_opt.lang == "en";
    for (const auto& b : builtins()) {
        if (g_opt.game != b.game) continue;
        Cheat c;
        c.name = en ? b.name_en : b.name_de;
        c.lines = b.lines;
        c.off = b.off;
        g_cheats.push_back(c);
    }
    std::set<std::string> on_default;
    if (!g_dir.empty()) {
        std::ifstream in(g_dir / (g_opt.game + ".ini"));
        std::string line;
        Cheat* cur = nullptr;
        while (std::getline(in, line)) {
            line = trim(line);
            if (line.size() < 3 || line[0] != '_') continue;
            if (line[1] == 'C') {
                Cheat c;
                c.name = trim(line.substr(3));
                if (c.name.empty()) c.name = "Cheat " + std::to_string(g_cheats.size() + 1);
                if (line[2] == '1') on_default.insert(c.name);
                g_cheats.push_back(c);
                cur = &g_cheats.back();
            } else if (line[1] == 'L' && cur) {
                unsigned a = 0, b = 0;
                if (sscanf(line.c_str() + 2, " %x %x", &a, &b) == 2) cur->lines.push_back({a, b});
                else cur->bad = true;
            }
        }
    }
    for (auto& c : g_cheats) classify(c);
    std::set<std::string> on;
    bool have_state = false;
    if (!g_dir.empty()) {
        std::ifstream in(g_dir / (g_opt.game + ".on"));
        if (in) have_state = true;
        std::string line;
        while (std::getline(in, line))
            if (!trim(line).empty()) on.insert(trim(line));
    }
    for (auto& c : g_cheats) c.on = !c.code && !c.bad && (have_state ? on.count(c.name) > 0 : on_default.count(c.name) > 0);
    size_t n_builtin = 0;
    for (const auto& b : builtins()) n_builtin += g_opt.game == b.game;
    psp_log(PSP_LOG_INFO, "CHEAT", "%zu Codes (%zu eingebaut, %zu aus %s)", g_cheats.size(), n_builtin, g_cheats.size() - n_builtin,
            g_dir.empty() ? "-" : (g_dir / (g_opt.game + ".ini")).string().c_str());
}

uint32_t rd(const uint8_t* mem, uint32_t a, int n) {
    if (!mem_valid(a, (uint32_t)n)) return 0;
    return n == 1 ? psp_r8(mem, a) : n == 2 ? psp_r16(mem, a) : psp_r32(mem, a);
}
void wr(uint8_t* mem, uint32_t a, int n, uint32_t v) {
    if (!mem_valid(a, (uint32_t)n) || in_code(a)) return;
    if (n == 1) psp_w8(mem, a, (uint8_t)v);
    else if (n == 2) psp_w16(mem, a, (uint16_t)v);
    else psp_w32(mem, a, v);
}
bool cmp(uint32_t x, uint32_t v, int op) { return op == 0 ? x == v : op == 1 ? x != v : op == 2 ? x < v : op == 3 ? x > v : false; }

void run(uint8_t* mem, const std::vector<Line>& L) {
    for (size_t i = 0; i < L.size();) {
        const uint32_t a1 = L[i].a, b1 = L[i].b, t = a1 >> 28, ad = addr_of(a1);
        i++;
        switch (t) {
        case 0x0: wr(mem, ad, (b1 & 0xFFFF0000) ? 4 : (b1 & 0xFF00) ? 2 : 1, b1); break;
        case 0x1: wr(mem, ad, 2, b1); break;
        case 0x2: wr(mem, ad, 4, b1); break;
        case 0x3: {
            const uint32_t k = (a1 >> 20) & 0xF, dst = addr_of(b1);
            if (k == 1) wr(mem, dst, 1, rd(mem, dst, 1) + (a1 & 0xFF));
            else if (k == 2) wr(mem, dst, 1, rd(mem, dst, 1) - (a1 & 0xFF));
            else if (k == 3) wr(mem, dst, 2, rd(mem, dst, 2) + (a1 & 0xFFFF));
            else if (k == 4) wr(mem, dst, 2, rd(mem, dst, 2) - (a1 & 0xFFFF));
            else if ((k == 5 || k == 6) && i < L.size()) { wr(mem, dst, 4, k == 5 ? rd(mem, dst, 4) + L[i].a : rd(mem, dst, 4) - L[i].a); i++; }
            break;
        }
        case 0x4:
        case 0x8: {
            if (i >= L.size()) return;
            const Line l2 = L[i++];
            const bool b8 = t == 0x8 && (l2.a & 0xFFFF0000) == 0;
            const int n = t == 0x4 ? 4 : b8 ? 1 : 2;
            uint32_t v = t == 0x4 ? l2.a : b8 ? (l2.a & 0xFF) : (l2.a & 0xFFFF);
            const uint32_t count = b1 >> 16, step = (b1 & 0xFFFF) * (uint32_t)n;
            uint32_t p = ad;
            for (uint32_t k = 0; k < count; k++, p += step, v += l2.b) wr(mem, p, n, v);
            break;
        }
        case 0x5: {
            if (i >= L.size()) return;
            const uint32_t dst = addr_of(L[i++].a);
            for (uint32_t k = 0; k < b1 && k < 0x100000; k++) wr(mem, dst + k, 1, rd(mem, ad + k, 1));
            break;
        }
        case 0x6: {   // einfache Form: Zeiger lesen, Offset dazu, Wert schreiben (Typ 0/1/2), keine Zusatzzeilen
            if (i >= L.size()) return;
            const Line l2 = L[i++];
            const uint32_t count = (l2.a & 0xFFFF);
            const uint32_t type = (l2.a >> 16) & 0xF;
            if (count > 1) { i += count - 1; break; }
            const uint32_t base = rd(mem, ad, 4);
            if (!base) break;
            if (type <= 2) wr(mem, base + l2.b, type == 0 ? 1 : type == 1 ? 2 : 4, b1);
            break;
        }
        case 0x7: {
            const uint32_t op = b1 >> 16, v = b1 & 0xFFFF;
            const int n = (op == 0 || op == 2 || op == 4) ? 1 : 2;
            const uint32_t x = rd(mem, ad, n);
            if (op <= 1) wr(mem, ad, n, x | v);
            else if (op <= 3) wr(mem, ad, n, x & v);
            else if (op <= 5) wr(mem, ad, n, x ^ v);
            break;
        }
        case 0xC: if (rd(mem, ad, 4) != b1) return; break;
        case 0xD: {
            const uint32_t k = b1 >> 28;
            if (k == 0 || k == 2) {
                const int n = k == 2 ? 1 : 2;
                if (!cmp(rd(mem, ad, n), n == 1 ? (b1 & 0xFF) : (b1 & 0xFFFF), (b1 >> 20) & 0xF)) i += 1;
            } else if (k == 1 || k == 3) {
                const uint32_t want = b1 & 0x0FFFFFFF, cur = g_buttons.load();
                const bool pressed = (cur & want) == want;
                if (pressed != (k == 1)) i += (a1 & 0xFF) + 1;
            } else if (k >= 4 && k <= 7) {
                if (i >= L.size()) return;
                const Line l2 = L[i++];
                const int n = 1 << (l2.b & 0xF);
                if (!cmp(rd(mem, ad, n), rd(mem, addr_of(b1), n), (int)k - 4)) i += l2.a;
            }
            break;
        }
        case 0xE: {
            const bool b8 = (a1 >> 24) == 0xE1;
            const uint32_t v = b8 ? (a1 & 0xFF) : (a1 & 0xFFFF);
            const uint32_t skip = (a1 >> 16) & 0xFF;
            if (!cmp(rd(mem, addr_of(b1), b8 ? 1 : 2), v, (int)(b1 >> 28))) i += skip;
            break;
        }
        default: return;
        }
    }
}
} // namespace

void cheats_note_buttons(uint32_t b) { g_buttons = b; }
bool cheats_menu_open() { return g_menu; }

void cheats_tick(uint8_t* mem) {
    std::lock_guard<std::mutex> lk(g_mx);
    if (!g_loaded) {
        if (g_code_ranges.empty() && time_us() < 5000000) return;   // erst nach dem Laden des Spiels (Codebereiche bekannt)
        load();
    }
    for (auto& c : g_cheats) {
        if (c.on && !c.code && !c.bad) run(mem, c.lines);
        if (c.undo) { run(mem, c.off); c.undo = false; }
    }
}

// Tasten im Fenster (wnd_proc): F1 öffnet/schließt, im Menü hoch/runter, Enter/Leertaste schaltet. true = verbraucht.
bool cheats_key(unsigned vk) {
    if (vk == VK_F1) { g_menu = !g_menu; return true; }
    if (!g_menu) return false;
    std::lock_guard<std::mutex> lk(g_mx);
    const int n = (int)g_cheats.size();
    if (vk == VK_ESCAPE) g_menu = false;
    else if (vk == VK_UP && n) g_sel = (g_sel + n - 1) % n;
    else if (vk == VK_DOWN && n) g_sel = (g_sel + 1) % n;
    else if ((vk == VK_RETURN || vk == VK_SPACE) && g_sel < n) {
        Cheat& c = g_cheats[g_sel];
        if (!c.code && !c.bad) {
            c.on = !c.on;
            c.undo = !c.on && !c.off.empty();
            psp_log(PSP_LOG_INFO, "CHEAT", "%s: %s", c.name.c_str(), c.on ? "an" : "aus");
            save_state();
        }
    }
    return true;   // im Menü gehen keine Tasten ans Spiel
}

void cheats_draw(HDC dc, int cw, int ch) {
    if (!g_menu) return;
    std::lock_guard<std::mutex> lk(g_mx);
    const bool en = g_opt.lang == "en";
    int dw = cw, dh = cw * 272 / 480;
    if (dh > ch) { dh = ch; dw = ch * 480 / 272; }
    const int x0 = (cw - dw) / 2, y0 = (ch - dh) / 2, px = std::max(11, dh / 30);
    HFONT f = CreateFontW(-px, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    HGDIOBJ old = SelectObject(dc, f);
    const int pad = px / 2, rowh = px * 3 / 2;
    const int rows = std::max(1, std::min((int)g_cheats.size(), (dh * 70 / 100) / rowh));
    RECT box = {x0 + dw / 10, y0 + dh / 12, x0 + dw * 9 / 10, y0 + dh / 12 + rowh * (rows + 3) + pad * 2};
    HBRUSH bg = CreateSolidBrush(RGB(10, 14, 22));
    FillRect(dc, &box, bg);
    DeleteObject(bg);
    SetBkMode(dc, TRANSPARENT);
    auto text = [&](int x, int y, const std::wstring& s, COLORREF c) {
        SetTextColor(dc, c);
        TextOutW(dc, x, y, s.c_str(), (int)s.size());
    };
    auto wide = [](const std::string& s) {
        const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
        std::wstring w((size_t)n, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
        return w;
    };
    int y = box.top + pad;
    text(box.left + pad, y, en ? L"Cheats (F1 close, Up/Down, Enter on/off)" : L"Cheats (F1 schließen, Hoch/Runter, Enter an/aus)", RGB(120, 220, 230));
    y += rowh * 3 / 2;
    if (g_cheats.empty()) {
        text(box.left + pad, y, en ? L"No codes. Put CWCheat codes into cheats\\" : L"Keine Codes. CWCheat-Codes in cheats\\", RGB(220, 220, 220));
        text(box.left + pad, y + rowh, wide(g_opt.game) + (en ? L".ini in the data folder." : L".ini im Datenordner ablegen."), RGB(220, 220, 220));
    }
    const int first = std::max(0, std::min(g_sel - rows / 2, (int)g_cheats.size() - rows));
    for (int k = first; k < (int)g_cheats.size() && k < first + rows; k++, y += rowh) {
        const Cheat& c = g_cheats[k];
        if (k == g_sel) {
            RECT r = {box.left + pad / 2, y - 2, box.right - pad / 2, y + rowh - 2};
            HBRUSH hb = CreateSolidBrush(RGB(40, 70, 90));
            FillRect(dc, &r, hb);
            DeleteObject(hb);
        }
        std::wstring state = c.code ? (en ? L"code change (not possible)" : L"Codeänderung (geht nicht)")
                           : c.bad  ? (en ? L"not supported" : L"nicht unterstützt")
                           : c.on   ? (en ? L"ON" : L"AN")
                                    : (en ? L"off" : L"aus");
        text(box.left + pad, y, wide(c.name), c.code || c.bad ? RGB(130, 130, 130) : RGB(240, 240, 240));
        SIZE sz;
        GetTextExtentPoint32W(dc, state.c_str(), (int)state.size(), &sz);
        text(box.right - pad - sz.cx, y, state, c.on ? RGB(90, 230, 120) : RGB(160, 160, 160));
    }
    SelectObject(dc, old);
    DeleteObject(f);
}

namespace {
// Lebensbalken: Tabelle der Änderung je Bewertung. "sinkt nicht" setzt die negativen Einträge auf 0, "immer voll" alle
// auf 255; beim Ausschalten kommen die Originalwerte zurück. Gespeichert wird dabei normal. Nur 1st (die Alpha baut nur 1st). CWCheat-Adressen (relativ zu 0x08800000), erzeugt aus den Tabellen.
const std::vector<Builtin>& builtins() {
    static const std::vector<Builtin> b = {
        {"1st", "Lebensbalken sinkt nicht", "Life bar never drops",
         {{0x20327860, 0x00000000}, {0x20327868, 0x00000000}, {0x2032786C, 0x00000000}, {0x20327870, 0x00000000}, {0x20327874, 0x00000000}},
         {{0x20327860, 0xFFFFFFF6}, {0x20327868, 0xFFFFFFFF}, {0x2032786C, 0xFFFFFFFD}, {0x20327870, 0xFFFFFFF1}, {0x20327874, 0xFFFFFFEC}}},
        {"1st", "Lebensbalken immer voll", "Life bar always full",
         {{0x20327854, 0x000000FF}, {0x20327858, 0x000000FF}, {0x2032785C, 0x000000FF}, {0x20327860, 0x000000FF}, {0x20327864, 0x000000FF}, {0x20327868, 0x000000FF}, {0x2032786C, 0x000000FF}, {0x20327870, 0x000000FF}, {0x20327874, 0x000000FF}},
         {{0x20327854, 0x00000002}, {0x20327858, 0x00000001}, {0x2032785C, 0x00000000}, {0x20327860, 0xFFFFFFF6}, {0x20327864, 0x00000000}, {0x20327868, 0xFFFFFFFF}, {0x2032786C, 0xFFFFFFFD}, {0x20327870, 0xFFFFFFF1}, {0x20327874, 0xFFFFFFEC}}},
    };
    return b;
}
} // namespace

} // namespace rt
