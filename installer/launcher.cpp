// DIVA Launcher + Install-Wizard in einem (T41)
//   Kacheln 1st/2nd/Extend: ISO wählen oder reinziehen -> bauen -> Spielen
//   Einstellungen -> settings.ini (liest die Spiel-.exe), Fehler melden, Über/Credits, DE/EN, Updater
// gebaut wird beim Spieler (Spielcode darf nicht verteilt werden): EBOOT aus der ISO, diva_recomp, llvm-mingw + CMake,
// Exe + DLLs nach games\<spiel>\
// Ordner %LOCALAPPDATA%\DIVA PSP Recomp: bin\ src\ tools\ ersetzt das Update, config\ games\ saves\ work\ bleiben
// ohne Fenster: --install-test <iso>, --uninstall, --updated
#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <objidl.h>
#include <gdiplus.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <winhttp.h>
#include <bcrypt.h>

#include <atomic>
#include <cctype>
#include <memory>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "launcher_res.h"
#include "ui_dialog.h"

#ifdef _MSC_VER
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")
#endif

namespace fs = std::filesystem;

namespace {

// ---------------------------------------------------------------- Sprache (Deutsch / Englisch)
// T(L"deutsch", L"english"); Wahl in config\launcher.ini (lang = de|en), erster Start nach Windows-Sprache
bool g_en = false;
const wchar_t* T(const wchar_t* de, const wchar_t* en) { return g_en ? en : de; }

#define DIVA_W2(x) L##x
#define DIVA_W(x) DIVA_W2(x)
const wchar_t* const VERSION = DIVA_W(DIVA_VERSION_TEXT);
const wchar_t* const UPDATE_REPO = DIVA_W(DIVA_UPDATE_REPO);   // release.cmake; leer = Updater aus
const wchar_t* const REPORT_TO = DIVA_W(DIVA_REPORT_TO);       // release.cmake; Ziel der Fehlerberichte

// ---------------------------------------------------------------- Spiele
struct Game {
    const wchar_t* key;      // Kurzname, Ordner unter games/ und work/
    const wchar_t* title;
    const char* disc;        // Spiel-ID aus UMD_DATA.BIN, ohne Bindestrich
    const wchar_t* toml;     // games\<toml> im Quellbaum
    const wchar_t* exe;      // Name der Spiel-.exe (CMake-Ziel)
    bool supported;
};
const Game GAMES[3] = {
    {L"1st", L"Project DIVA 1st", "ULJM05472", L"diva1st.toml", L"diva1st", true},
    {L"2nd", L"Project DIVA 2nd", "ULJM05681", L"diva2nd.toml", L"diva2nd", false},
    {L"extend", L"Project DIVA Extend", "ULJM05933", L"divaextend.toml", L"divaextend", false},
};

// ---------------------------------------------------------------- Pfade
struct Layout { fs::path root, data, src, tc, cmake, recomp, saves, cfg; } L;

fs::path known_folder(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    fs::path r;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) r = p;
    CoTaskMemFree(p);
    return r;
}

fs::path search_exe(const wchar_t* name) {
    wchar_t buf[MAX_PATH];
    return SearchPathW(nullptr, name, nullptr, MAX_PATH, buf, nullptr) ? fs::path(buf) : fs::path();
}

void find_layout() {
    wchar_t buf[MAX_PATH];
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    L.root = fs::path(buf).parent_path();
    std::error_code ec;
    // Quellbaum: src\ oder Entwickler-Checkout
    if (fs::exists(L.root / L"src" / L"runtime" / L"CMakeLists.txt", ec)) L.src = L.root / L"src";
    else
        for (fs::path p = L.root; p.has_parent_path() && p != p.parent_path(); p = p.parent_path())
            if (fs::exists(p / L"runtime" / L"CMakeLists.txt", ec)) { L.src = p; break; }
    // llvm-mingw (mitgeliefert)
    if (fs::exists(L.root / L"tools" / L"llvm-mingw" / L"bin" / L"clang.exe", ec)) L.tc = L.root / L"tools" / L"llvm-mingw";
    else if (!L.src.empty() && fs::exists(L.src / L"tools", ec))
        for (auto& e : fs::directory_iterator(L.src / L"tools", ec))
            if (e.is_directory() && e.path().filename().wstring().rfind(L"llvm-mingw", 0) == 0 && fs::exists(e.path() / L"bin" / L"clang.exe", ec)) { L.tc = e.path(); break; }
    // CMake
    if (fs::exists(L.root / L"tools" / L"cmake" / L"bin" / L"cmake.exe", ec)) L.cmake = L.root / L"tools" / L"cmake" / L"bin" / L"cmake.exe";
    else L.cmake = search_exe(L"cmake.exe");
    // Recompiler
    for (fs::path c : {L.root / L"bin" / L"diva_recomp.exe", L.src / L"build" / L"recompiler" / L"Release" / L"diva_recomp.exe",
                       L.src / L"build-mingw" / L"recompiler" / L"diva_recomp.exe"})
        if (!L.src.empty() || c.is_absolute())
            if (fs::exists(c, ec)) { L.recomp = c; break; }
    L.data = known_folder(FOLDERID_LocalAppData) / L"DIVA PSP Recomp";
    L.saves = L.data / L"saves";
    L.cfg = L.data / L"config";    // launcher.ini, settings.ini
    fs::create_directories(L.data, ec);
    fs::create_directories(L.saves, ec);
    fs::create_directories(L.cfg, ec);
    for (const wchar_t* n : {L"launcher.ini", L"settings.ini"})   // Umzug alter Fassungen
        if (fs::exists(L.data / n, ec) && !fs::exists(L.cfg / n, ec)) fs::rename(L.data / n, L.cfg / n, ec);
    // alte Spielstände (Dokumente\DIVA PSP Recomp\saves) übernehmen
    const fs::path old_saves = known_folder(FOLDERID_Documents) / L"DIVA PSP Recomp" / L"saves";
    if (fs::is_empty(L.saves, ec) && fs::exists(old_saves, ec) && !fs::is_empty(old_saves, ec))
        fs::copy(old_saves, L.saves, fs::copy_options::recursive | fs::copy_options::skip_existing, ec);
}

// ---------------------------------------------------------------- kleine Schlüssel/Wert-Dateien
std::map<std::wstring, std::wstring> read_kv(const fs::path& p) {
    std::map<std::wstring, std::wstring> m;
    std::ifstream f(p);
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        auto trim = [](std::string s) {
            const size_t a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r");
            return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
        };
        const std::string k = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
        m[fs::path(std::u8string(k.begin(), k.end())).wstring()] = fs::path(std::u8string(v.begin(), v.end())).wstring();
    }
    return m;
}
std::string u8(const std::wstring& w) { const auto s = fs::path(w).u8string(); return std::string(s.begin(), s.end()); }

std::map<std::wstring, std::wstring> g_state;   // config\launcher.ini: iso_<spiel>, built_<spiel>, theme, lang, ...
void save_state() {
    std::ofstream f(L.cfg / L"launcher.ini");
    f << "# DIVA Launcher: Zustand (wird automatisch geschrieben)\n";
    for (auto& [k, v] : g_state) f << u8(k) << " = " << u8(v) << "\n";
}

// ---------------------------------------------------------------- ISO 9660 (nur lesen)
struct IsoFile { uint32_t lba = 0, size = 0; bool ok = false; };

IsoFile iso_find(FILE* f, const std::string& path) {
    auto rd = [&](uint32_t lba, std::vector<uint8_t>& b, uint32_t n) {
        b.resize(n);
        return _fseeki64(f, (long long)lba * 2048, SEEK_SET) == 0 && fread(b.data(), 1, n, f) == n;
    };
    std::vector<uint8_t> s;
    if (!rd(16, s, 2048) || memcmp(&s[1], "CD001", 5) != 0) return {};
    auto le = [](const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); };
    uint32_t lba = le(&s[156 + 2]), size = le(&s[156 + 10]);
    size_t pos = 0;
    while (pos <= path.size()) {
        const size_t slash = path.find('/', pos);
        const std::string part = path.substr(pos, slash == std::string::npos ? std::string::npos : slash - pos);
        std::vector<uint8_t> d;
        if (!rd(lba, d, (size + 2047) / 2048 * 2048)) return {};
        bool found = false;
        for (uint32_t o = 0; o < d.size();) {
            const uint8_t len = d[o];
            if (!len) { o = (o / 2048 + 1) * 2048; continue; }
            std::string name((const char*)&d[o + 33], d[o + 32]);
            if (const size_t sc = name.find(';'); sc != std::string::npos) name.resize(sc);
            if (_stricmp(name.c_str(), part.c_str()) == 0) { lba = le(&d[o + 2]); size = le(&d[o + 10]); found = true; break; }
            o += len;
        }
        if (!found) return {};
        if (slash == std::string::npos) return {lba, size, true};
        pos = slash + 1;
    }
    return {};
}

// Spiel-ID der ISO (z.B. "ULJM05472") oder leer
std::string iso_disc_id(const fs::path& iso) {
    FILE* f = _wfopen(iso.c_str(), L"rb");
    if (!f) return {};
    std::string id;
    const IsoFile u = iso_find(f, "UMD_DATA.BIN");
    if (u.ok) {
        char buf[32] = {};
        _fseeki64(f, (long long)u.lba * 2048, SEEK_SET);
        fread(buf, 1, std::min<uint32_t>(u.size, 31), f);
        for (char* p = buf; *p && *p != '|'; p++)
            if (*p != '-') id += *p;
    }
    fclose(f);
    return id;
}

bool iso_extract(const fs::path& iso, const std::string& path, const fs::path& out) {
    FILE* f = _wfopen(iso.c_str(), L"rb");
    if (!f) return false;
    const IsoFile e = iso_find(f, path);
    bool ok = false;
    if (e.ok) {
        std::vector<char> b(e.size);
        _fseeki64(f, (long long)e.lba * 2048, SEEK_SET);
        if (fread(b.data(), 1, b.size(), f) == b.size()) {
            std::ofstream o(out, std::ios::binary);
            o.write(b.data(), (std::streamsize)b.size());
            ok = (bool)o;
        }
    }
    fclose(f);
    return ok;
}

// ---------------------------------------------------------------- Bilder (PNG aus den Ressourcen, GDI+)
Gdiplus::Bitmap* load_png(int id) {
    HRSRC rs = FindResourceW(nullptr, MAKEINTRESOURCEW(id), (LPCWSTR)RT_RCDATA);
    if (!rs) return nullptr;
    const DWORD size = SizeofResource(nullptr, rs);
    const void* data = LockResource(LoadResource(nullptr, rs));
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, size);
    memcpy(GlobalLock(mem), data, size);
    GlobalUnlock(mem);
    IStream* st = nullptr;
    if (FAILED(CreateStreamOnHGlobal(mem, TRUE, &st))) return nullptr;
    auto* bmp = Gdiplus::Bitmap::FromStream(st);
    st->Release();
    return bmp;
}
Gdiplus::Bitmap *g_img_game[3], *g_img_loading, *g_img_warning;          // aktuell benutzte Bilder
Gdiplus::Bitmap *g_img_dark[2][5];                                         // [0] schwarz (hell), [1] weiß (dunkel)

// ---------------------------------------------------------------- Design (hell/dunkel)
bool g_dark = false;
HBRUSH g_bg_brush = nullptr;
COLORREF g_bg = RGB(255, 255, 255), g_fg = RGB(0, 0, 0);

bool system_prefers_dark() { return ui::system_prefers_dark(); }

HWND g_wnd;   // Hauptfenster (Besitzer der Meldungen)

// Farben setzen (auch ohne Fenster, z.B. --uninstall); Design aus launcher.ini oder wie Windows
void init_theme_colors() {
    const std::wstring t = g_state[L"theme"];
    g_dark = t == L"dark" || (t != L"light" && system_prefers_dark());
    ui::set_theme(g_dark);
    g_bg = ui::theme.bg;
    g_fg = ui::theme.fg;
    g_bg_brush = ui::theme.brush;
}

HWND dlg_owner() { return g_wnd && IsWindowVisible(g_wnd) ? g_wnd : nullptr; }

// Meldung im Launcher-Design mit Symbol; buttons wie MessageBox (MB_OK, MB_OKCANCEL, MB_YESNO, MB_YESNOCANCEL),
// MB_DEFBUTTON2 macht den zweiten Knopf zum Standard. Liefert IDOK/IDCANCEL/IDYES/IDNO.
int msg(const std::wstring& text, const wchar_t* title, int icon, UINT buttons = MB_OK) {
    if (!ui::theme.brush) init_theme_colors();
    ui::Dialog d;
    d.title = title;
    d.text = text;
    d.icon = icon;
    const UINT type = buttons & MB_TYPEMASK;
    if (type == MB_OKCANCEL) {
        d.buttons[0] = L"OK"; d.buttons[1] = T(L"Abbrechen", L"Cancel");
        d.ids[0] = IDOK; d.ids[1] = IDCANCEL; d.cancel = 1;
    } else if (type == MB_YESNO) {
        d.buttons[0] = T(L"Ja", L"Yes"); d.buttons[1] = T(L"Nein", L"No");
        d.ids[0] = IDYES; d.ids[1] = IDNO; d.cancel = 1;
    } else if (type == MB_YESNOCANCEL) {
        d.buttons[0] = T(L"Ja", L"Yes"); d.buttons[1] = T(L"Nein", L"No"); d.buttons[2] = T(L"Abbrechen", L"Cancel");
        d.ids[0] = IDYES; d.ids[1] = IDNO; d.ids[2] = IDCANCEL; d.cancel = 2;
    } else {
        d.buttons[0] = L"OK"; d.ids[0] = IDOK; d.cancel = 0;
    }
    if ((buttons & MB_DEFMASK) == MB_DEFBUTTON2 && d.buttons[1]) d.def = 1;
    return ui::show(dlg_owner(), d);
}

// Hinweisfenster: große fette Überschrift, Text, optional "Nicht mehr anzeigen". true = Haken gesetzt
bool notice(HWND owner, const wchar_t* title, const wchar_t* head, const std::wstring& text, const wchar_t* hide) {
    if (!ui::theme.brush) init_theme_colors();
    ui::Dialog d;
    d.title = title;
    d.head = head;
    d.text = text;
    d.hide = hide;
    d.buttons[0] = L"OK";
    d.ids[0] = IDOK;
    ui::show(owner && IsWindowVisible(owner) ? owner : nullptr, d);
    return d.hidden;
}

// ---------------------------------------------------------------- Fenster
HWND g_title, g_status, g_progress;
HWND g_tile_name[3], g_tile_state[3], g_tile_btn[3];
HWND g_btn_settings, g_btn_saves, g_btn_report, g_btn_about;
std::vector<HWND> g_main_ctl, g_set_ctl;
constexpr int SET_TABS = 5;                // Einstellungen: Grafik, Steuerung, Launcher, Deinstallieren, Modding (nur Hinweis)
constexpr int MODDING_TAB = 4;
std::vector<HWND> g_tab_ctl[SET_TABS];     // Steuerelemente je Tab
HWND g_tab_btn[SET_TABS] = {};
int g_set_tab = 0;
HFONT g_font_bold = nullptr;               // gewählter Tab
HWND g_cb_renderer, g_cb_scale, g_cb_fps, g_ck_xbrz, g_ck_latency, g_ed_latency, g_btn_save, g_btn_back;
HWND g_btn_lat_reset;          // feste Latenz auf den Standard setzen
HWND g_tip;                    // Tooltips: Erklärung zu jedem Häkchen und jeder Auswahl
HFONT g_font_icon;             // Segoe MDL2 Assets
const int LATENCY_DEFAULT = 50;   // Standard der festen Latenz in ms
std::string g_settings_snapshot;  // Einstellungen beim Öffnen der Seite (ungespeicherte Änderungen erkennen)
HWND g_btn_uninst_game, g_btn_del_saves, g_btn_uninst_all, g_cb_theme, g_cb_lang;
std::vector<HWND> g_key_ctl;    // Seite "Tastenbelegung"
HWND g_cb_wide, g_ck_wire, g_ck_mouse, g_ck_survival;
void fill_uninstall_list();
HFONT g_font, g_font_big, g_font_tile;
std::atomic<bool> g_busy{false};
std::atomic<bool> g_unknown_ok{false};   // Bastler-Schalter, gilt für den laufenden Bau
HWND g_ck_unknown, g_ck_excl, g_ck_full;
std::wstring g_built_toml[3];   // vom Bau-Thread, gelesen in WM_BUILD_DONE
const UINT WM_STATUS = WM_APP + 1, WM_BUILD_DONE = WM_APP + 2, WM_GAME_FAILED = WM_APP + 3, WM_UPDATE_FOUND = WM_APP + 4,
           WM_UPDATE_DONE = WM_APP + 5, WM_GAME_CRASHED = WM_APP + 6;

fs::path game_dir(int i) { return L.data / L"games" / GAMES[i].key; }
fs::path game_exe(int i) { return game_dir(i) / (std::wstring(GAMES[i].exe) + L".exe"); }
bool game_ready(int i) { std::error_code ec; return fs::exists(game_exe(i), ec); }

void post_status(const std::wstring& s) { if (g_wnd) PostMessageW(g_wnd, WM_STATUS, 0, (LPARAM) new std::wstring(s)); }

void refresh_tiles() {
    for (int i = 0; i < 3; i++) {
        const Game& g = GAMES[i];
        const wchar_t* state;
        const wchar_t* btn;
        bool enable = !g_busy;
        if (!g.supported) { state = T(L"In Arbeit", L"In progress"); btn = T(L"Gesperrt", L"Locked"); enable = false; }
        else if (game_ready(i)) { state = T(L"Bereit", L"Ready"); btn = T(L"▶  Spielen", L"▶  Play"); }
        else { state = T(L"Noch nicht installiert", L"Not installed yet"); btn = T(L"ISO hinzufügen", L"Add ISO"); }
        SetWindowTextW(g_tile_state[i], state);
        SetWindowTextW(g_tile_btn[i], btn);
        EnableWindow(g_tile_btn[i], enable);
    }
    for (HWND b : {g_btn_settings, g_btn_report}) EnableWindow(b, !g_busy);
    if (g_wnd) InvalidateRect(g_wnd, nullptr, TRUE);
}

extern bool g_settings_page;

// ---------------------------------------------------------------- Einstellungen (settings.ini, liest die Spiel-.exe)
const char* RENDERER_KEYS[] = {"soft", "d3d11", "warp"};   // Reihenfolge wie die Auswahl (kein Vulkan)
const int SCALES[] = {1, 2, 3, 4, 6, 8};
const int FPS[] = {30, 60, 120, 240};
const char* const WIDE_KEYS[] = {"off", "16:9", "21:9", "32:9"};   // Breitbild, settings.ini widescreen=

void key_load(std::map<std::wstring, std::wstring>& m);   // Seite Tastenbelegung, weiter unten
std::string key_settings();

fs::path settings_path() { return L.cfg / L"settings.ini"; }

// ein Schlüssel in settings.ini, Rest bleibt
void set_setting(const char* key, const std::string& value) {
    std::ifstream in(settings_path());
    std::string all, line;
    bool done = false;
    while (std::getline(in, line)) {
        const size_t eq = line.find('=');
        std::string k = eq == std::string::npos ? std::string() : line.substr(0, eq);
        k.erase(k.find_last_not_of(" \t\r") + 1);
        if (k == key) { line = std::string(key) + " = " + value; done = true; }
        all += line + "\n";
    }
    in.close();
    if (!done) all += std::string(key) + " = " + value + "\n";
    std::ofstream(settings_path()) << all;
}

int default_scale() {
    const int h = GetSystemMetrics(SM_CYSCREEN);
    return h >= 2160 ? 8 : h >= 1440 ? 6 : h >= 1080 ? 4 : 2;
}

void write_default_settings() {
    std::error_code ec;
    if (fs::exists(settings_path(), ec)) {
        if (read_kv(settings_path()).count(L"gfx")) return;
        set_setting("renderer", "d3d11");   // 0.4.0: Grafikkarte wird Standard, einmal für alte Einstellungen
        set_setting("scale", std::to_string(default_scale()));
        set_setting("gfx", "1");
        return;
    }
    std::ofstream f(settings_path());
    f << "# DIVA PSP Recomp: Einstellungen (schreibt der Launcher, Seite \"Einstellungen\")\n"
      << "window = 1\nrenderer = d3d11\ngfx = 1\nscale = " << default_scale() << "\nfps = 30\nxbrz = off\nlang = " << (g_en ? "en" : "de") << "\n"
      << "save_dir = " << u8(L.saves.wstring()) << "\n";
}

void load_settings_ui() {
    write_default_settings();
    auto m = read_kv(settings_path());
    key_load(m);
    auto sel = [](HWND cb, int idx) { SendMessageW(cb, CB_SETCURSEL, idx, 0); };
    int r = 1;   // ohne Eintrag: Direct3D 11 (Standard)
    if (u8(m[L"renderer"]) == "soft") r = 0;
    else if (u8(m[L"renderer"]) == "warp") r = 2;
    sel(g_cb_renderer, r);
    const int sc = _wtoi(m[L"scale"].c_str());
    int si = 1;
    for (int i = 0; i < 6; i++) if (SCALES[i] == sc) si = i;
    sel(g_cb_scale, si);
    const int fps = _wtoi(m[L"fps"].c_str());
    int fi = 0;
    for (int i = 0; i < 4; i++) if (FPS[i] == fps) fi = i;
    sel(g_cb_fps, fi);
    int wi = 0;   // ohne Eintrag: aus
    for (int i = 0; i < 4; i++) if (u8(m[L"widescreen"]) == WIDE_KEYS[i]) wi = i;
    sel(g_cb_wide, wi);
    SendMessageW(g_ck_wire, BM_SETCHECK, m[L"wireframe"] == L"on", 0);
    SendMessageW(g_ck_mouse, BM_SETCHECK, m[L"mouse"] == L"on", 0);
    SendMessageW(g_ck_survival, BM_SETCHECK, m[L"survival"] == L"on", 0);   // ohne Eintrag: aus
    SendMessageW(g_ck_xbrz, BM_SETCHECK, m[L"xbrz"] == L"on", 0);   // xBRZ nur von Hand, Stufe folgt der Auflösung
    // Feste Latenz Taste->Bild, 50..500 ms: die Runtime verzögert die Tasten auf diesen Wert (nie länger als nötig).
    // Mit Häkchen steht immer ein Wert im Feld (Standard 50).
    const bool lat = m[L"latency"] == L"on";
    std::wstring lv = m.count(L"latency_ms") ? std::to_wstring(std::clamp(_wtoi(m[L"latency_ms"].c_str()), 50, 500)) : L"";
    if (lat && lv.empty()) lv = std::to_wstring(LATENCY_DEFAULT);
    SetWindowTextW(g_ed_latency, lv.c_str());
    SendMessageW(g_ck_latency, BM_SETCHECK, lat, 0);
    SendMessageW(g_ck_excl, BM_SETCHECK, m[L"audio_exclusive"] == L"on", 0);
    SendMessageW(g_ck_full, BM_SETCHECK, m[L"fullscreen"] == L"on", 0);
    EnableWindow(g_ed_latency, lat);
    EnableWindow(g_btn_lat_reset, lat);   // nur mit Häkchen
}

std::string latency_ui() {   // leer = kein Eintrag (Runtime nimmt 50), sonst 50..500 ms
    wchar_t buf[16] = {};
    GetWindowTextW(g_ed_latency, buf, 16);
    if (!buf[0]) return "";
    return "latency_ms = " + std::to_string(std::clamp(_wtoi(buf), 50, 500)) + "\n";
}

// Inhalt von settings.ini nach dem Stand der Seite
std::string settings_text() {
    auto cur = [](HWND cb) { return (int)SendMessageW(cb, CB_GETCURSEL, 0, 0); };
    auto ck = [](HWND c) { return SendMessageW(c, BM_GETCHECK, 0, 0) == BST_CHECKED ? 1 : 0; };
    std::ostringstream f;
    f << "# DIVA PSP Recomp: Einstellungen (schreibt der Launcher, Seite \"Einstellungen\")\n"
      << "window = 1\n"
      << "renderer = " << RENDERER_KEYS[std::max(cur(g_cb_renderer), 0)] << "\n"
      << "gfx = 1\n"
      << "scale = " << SCALES[std::max(cur(g_cb_scale), 0)] << "\n"
      << "fps = " << FPS[std::max(cur(g_cb_fps), 0)] << "\n"
      << "widescreen = " << WIDE_KEYS[std::max(cur(g_cb_wide), 0)] << "\n"
      << "wireframe = " << (ck(g_ck_wire) ? "on" : "off") << "\n"
      << "mouse = " << (ck(g_ck_mouse) ? "on" : "off") << "\n"
      << "survival = " << (ck(g_ck_survival) ? "on" : "off") << "\n"
      << "xbrz = " << (ck(g_ck_xbrz) ? "on" : "off") << "\n"
      << "latency = " << (ck(g_ck_latency) ? "on" : "off") << "\n"
      << "audio_exclusive = " << (ck(g_ck_excl) ? "on" : "off") << "\n"
      << "fullscreen = " << (ck(g_ck_full) ? "on" : "off") << "\n"
      << latency_ui()
      << key_settings()
      << "lang = " << (g_en ? "en" : "de") << "\n"
      << "save_dir = " << u8(L.saves.wstring()) << "\n";
    return f.str();
}

void save_settings_ui() {
    const std::string t = settings_text();
    std::ofstream(settings_path()) << t;
    g_settings_snapshot = t;
}

bool settings_dirty() { return g_settings_page && settings_text() != g_settings_snapshot; }

// Einstellungsseite zeigen/verbergen: Tab-Leiste, Speichern/Zurück und nur der Inhalt des gewählten Tabs
void show_set_controls(bool on) {
    for (HWND h : g_set_ctl) ShowWindow(h, on ? SW_SHOW : SW_HIDE);
    for (int i = 0; i < SET_TABS; i++)
        for (HWND h : g_tab_ctl[i]) ShowWindow(h, on && i == g_set_tab ? SW_SHOW : SW_HIDE);
    InvalidateRect(g_wnd, nullptr, TRUE);
}

void set_tab(int i) {
    g_set_tab = std::clamp(i, 0, SET_TABS - 1);
    show_set_controls(true);
    for (HWND b : g_tab_btn) InvalidateRect(b, nullptr, TRUE);
    RedrawWindow(g_wnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

void show_page(bool settings) {
    g_settings_page = settings;
    InvalidateRect(g_wnd, nullptr, TRUE);
    for (HWND h : g_main_ctl) ShowWindow(h, settings ? SW_HIDE : SW_SHOW);
    show_set_controls(settings);
    for (HWND h : g_key_ctl) ShowWindow(h, SW_HIDE);
    if (settings) {
        load_settings_ui();
        fill_uninstall_list();
        const std::wstring t = g_state[L"theme"];
        SendMessageW(g_cb_theme, CB_SETCURSEL, t == L"light" ? 1 : t == L"dark" ? 2 : 0, 0);
        SendMessageW(g_cb_lang, CB_SETCURSEL, g_en ? 1 : 0, 0);
        SendMessageW(g_ck_unknown, BM_SETCHECK, g_state[L"unknown_version"] == L"1", 0);
        g_settings_snapshot = settings_text();
    }
}

// ---------------------------------------------------------------- Bauen
// Prozess starten, Ausgabe ins Bau-Log. PATH nur llvm-mingw, CMake, System (kein MSYS-sh)
int run_logged(const std::wstring& cmdline, const fs::path& cwd, HANDLE log) {
    std::wstring path = (L.tc / L"bin").wstring() + L";" + L.cmake.parent_path().wstring() + L";" +
                        known_folder(FOLDERID_System).wstring() + L";" + known_folder(FOLDERID_Windows).wstring();
    std::wstring env;
    wchar_t* block = GetEnvironmentStringsW();
    for (const wchar_t* p = block; *p; p += wcslen(p) + 1)
        if (_wcsnicmp(p, L"PATH=", 5) != 0) { env += p; env.push_back(0); }
    FreeEnvironmentStringsW(block);
    env += L"PATH=" + path; env.push_back(0); env.push_back(0);
    STARTUPINFOW si = {sizeof si};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = log;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi = {};
    std::wstring cl = cmdline;
    WriteFile(log, "\r\n> ", 4, nullptr, nullptr);
    const std::string c8 = u8(cl);
    WriteFile(log, c8.data(), (DWORD)c8.size(), nullptr, nullptr);
    WriteFile(log, "\r\n", 2, nullptr, nullptr);
    if (!CreateProcessW(nullptr, cl.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, env.data(),
                        cwd.c_str(), &si, &pi))
        return -1;
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (int)code;
}

std::wstring q(const fs::path& p) { return L"\"" + p.wstring() + L"\""; }

bool is_elf(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    char m[4] = {};
    f.read(m, 4);
    return f && memcmp(m, "\x7f" "ELF", 4) == 0;
}

// EBOOT.BIN, mit PPSSPP entschlüsselt gespeichert (nur bei verschlüsselten UMD-Kopien); das Projekt entschlüsselt nichts
fs::path dumped_eboot(int gi) { return game_dir(gi) / L"EBOOT.BIN"; }

// Fassungen: games\<name>*.toml, Hauptdatei zuerst
std::vector<fs::path> game_tomls(int gi) {
    std::vector<fs::path> v{L.src / L"games" / GAMES[gi].toml};
    const std::wstring stem = fs::path(GAMES[gi].toml).stem().wstring();
    std::error_code ec;
    for (auto& e : fs::directory_iterator(L.src / L"games", ec)) {
        const std::wstring n = e.path().filename().wstring();
        if (e.path().extension() == L".toml" && n.rfind(stem, 0) == 0 && e.path() != v[0]) v.push_back(e.path());
    }
    return v;
}

fs::path own_iso(int gi) { return game_dir(gi) / (std::wstring(GAMES[gi].exe) + L".iso"); }
std::wstring game_iso(int gi) {   // eigene Kopie, sonst gemerkte ISO
    std::error_code ec;
    if (fs::exists(own_iso(gi), ec)) return own_iso(gi).wstring();
    return g_state[std::wstring(L"iso_") + GAMES[gi].key];
}

// Bau-Thread: leer = ok, sonst Fehlertext
std::wstring build_game(int gi, const fs::path& src_iso) {
    std::error_code ec0;
    const fs::path iso = own_iso(gi);
    if (!fs::equivalent(src_iso, iso, ec0)) {   // ISO in den Installationsordner kopieren
        post_status(T(L"ISO kopieren ...", L"Copying ISO ..."));
        fs::create_directories(iso.parent_path(), ec0);
        if (!fs::copy_file(src_iso, iso, fs::copy_options::overwrite_existing, ec0))
            return T(L"Die ISO konnte nicht kopiert werden (genug Speicherplatz?).", L"The ISO could not be copied (enough disk space?).");
    }
    const Game& g = GAMES[gi];
    std::error_code ec;
    if (L.src.empty()) return T(L"Quellcode nicht gefunden (Ordner src\\ fehlt).", L"Source code not found (folder src\\ is missing).");
    if (L.tc.empty()) return T(L"Compiler (llvm-mingw) nicht gefunden.", L"Compiler (llvm-mingw) not found.");
    if (L.cmake.empty()) return T(L"CMake nicht gefunden.", L"CMake not found.");
    if (L.recomp.empty()) return T(L"Recompiler (diva_recomp.exe) nicht gefunden.", L"Recompiler (diva_recomp.exe) not found.");
    const fs::path work = L.data / L"work" / g.key;
    fs::create_directories(work, ec);
    const fs::path logp = L.data / L"work" / (std::wstring(g.key) + L"-build.log");
    SECURITY_ATTRIBUTES sa = {sizeof sa, nullptr, TRUE};
    HANDLE log = CreateFileW(logp.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, 0, nullptr);
    struct Closer { HANDLE h; ~Closer() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); } } closer{log};
    const std::wstring see_log = L"\nDetails: " + logp.wstring();

    post_status(T(L"1/4  Programm aus der ISO lesen ...", L"1/4  Reading the program from the ISO ..."));
    fs::path eboot = work / L"EBOOT.BIN";
    if (!iso_extract(iso, "PSP_GAME/SYSDIR/EBOOT.BIN", eboot)) return T(L"EBOOT.BIN konnte nicht aus der ISO gelesen werden.", L"EBOOT.BIN could not be read from the ISO.");
    if (is_elf(eboot)) {   // unverschlüsselt in der ISO: eine alte EBOOT aus PPSSPP würde beim Spielen falsch mitgegeben
        std::error_code e2;
        fs::remove(dumped_eboot(gi), e2);
    } else {   // verschlüsselt -> EBOOT aus PPSSPP
        eboot = dumped_eboot(gi);
        if (!is_elf(eboot))
            return T(L"Das Programm in der ISO ist verschlüsselt und die entschlüsselte EBOOT.BIN (aus PPSSPP) fehlt.\n"
                     L"Bitte die ISO erneut hinzufügen, der Launcher fragt dann nach der Datei.",
                     L"The program in this ISO is encrypted and the decrypted EBOOT.BIN (from PPSSPP) is missing.\n"
                     L"Please add the ISO again, the launcher will then ask for the file.");
    }
    // Fassung erkennen: games\<spiel>*.toml gegen die Prüfsumme (diva_recomp --check-only)
    fs::path toml;
    for (const fs::path& c : game_tomls(gi))
        if (run_logged(q(L.recomp) + L" --game " + q(c) + L" --eboot " + q(eboot) + L" --check-only", work, log) == 0) { toml = c; break; }
    const bool unknown = toml.empty() && g_unknown_ok;   // auf eigenes Risiko: mit der Standard-Konfiguration
    if (unknown) toml = game_tomls(gi)[0];
    if (!toml.empty()) g_built_toml[gi] = toml.filename().wstring() + (unknown ? T(L" (unbekannte Fassung)", L" (unknown version)") : L"");
    if (toml.empty())
        return T(L"Diese Fassung des Spiels wird noch nicht unterstützt (unbekanntes Programm, z.B. andere Version oder anderer Patch).",
                 L"This version of the game is not supported yet (unknown program, e.g. a different version or patch).") + see_log;
    post_status(T(L"2/4  Spielcode übersetzen (Recompiler) ...", L"2/4  Translating the game code (recompiler) ..."));
    const fs::path gen = work / L"generated" / g.exe;
    if (run_logged(q(L.recomp) + L" --game " + q(toml) + L" --eboot " + q(eboot) + L" --out " + q(gen) + (unknown ? L" --ignore-hash" : L""), work, log) != 0)
        return T(L"Der Recompiler ist fehlgeschlagen.", L"The recompiler failed.") + see_log;
    post_status(T(L"3/4  Bauen vorbereiten (CMake) ...", L"3/4  Preparing the build (CMake) ..."));
    const fs::path bdir = work / L"build";
    // immer frisch bauen (sonst "duplicate symbol")
    fs::remove_all(bdir, ec);
    if (run_logged(q(L.cmake) + L" -S " + q(L.src) + L" -B " + q(bdir) +
                       L" -G \"MinGW Makefiles\" -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Release"
                       L" -DBUILD_TESTING=OFF -DCMAKE_MAKE_PROGRAM=" + q(L.tc / L"bin" / L"mingw32-make.exe") + L" -DDIVA_GAME_DIR=" + q(gen),
                   work, log) != 0)
        return T(L"CMake ist fehlgeschlagen.", L"CMake failed.") + see_log;
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    post_status(T(L"4/4  Spiel kompilieren (dauert etwas) ...", L"4/4  Compiling the game (takes a while) ..."));
    if (run_logged(q(L.cmake) + L" --build " + q(bdir) + L" --target " + g.exe + L" -j " + std::to_wstring(si.dwNumberOfProcessors), work, log) != 0)
        return T(L"Das Kompilieren ist fehlgeschlagen.", L"Compiling failed.") + see_log;
    // Ergebnis kopieren: Exe + DLLs
    post_status(T(L"Fertigstellen ...", L"Finishing ..."));
    const fs::path out = game_dir(gi);
    fs::create_directories(out, ec);
    const fs::path built = bdir / L"runtime" / (std::wstring(g.exe) + L".exe");
    if (!fs::exists(built, ec)) return T(L"Die gebaute Spiel-Exe fehlt.", L"The built game exe is missing.") + see_log;
    fs::copy_file(built, game_exe(gi), fs::copy_options::overwrite_existing, ec);
    if (ec) return T(L"Spiel-Exe konnte nicht kopiert werden (läuft das Spiel noch?).", L"The game exe could not be copied (is the game still running?).");
    for (const fs::path& dll : {L.tc / L"x86_64-w64-mingw32" / L"bin" / L"libc++.dll", L.tc / L"x86_64-w64-mingw32" / L"bin" / L"libunwind.dll",
                                L.src / L"third_party" / L"SDL3" / L"lib" / L"x64" / L"SDL3.dll"})
        if (fs::exists(dll, ec)) fs::copy_file(dll, out / dll.filename(), fs::copy_options::overwrite_existing, ec);
    return {};
}

void start_build(int gi, const fs::path& iso) {
    g_busy = true;
    g_unknown_ok = g_state[L"unknown_version"] == L"1";
    refresh_tiles();
    SendMessageW(g_progress, PBM_SETMARQUEE, TRUE, 30);
    ShowWindow(g_progress, SW_SHOW);
    std::thread([gi, iso] {
        const std::wstring err = build_game(gi, iso);
        PostMessageW(g_wnd, WM_BUILD_DONE, gi, (LPARAM) new std::wstring(err));
    }).detach();
}

// verschlüsselte ISO: EBOOT.BIN aus PPSSPP nötig; false = abgebrochen
bool ensure_eboot(int gi, const fs::path& iso) {
    std::error_code ec;
    const fs::path probe = L.data / L"work" / (std::wstring(GAMES[gi].key) + L"-check.bin");
    fs::create_directories(probe.parent_path(), ec);
    const bool ok = iso_extract(iso, "PSP_GAME/SYSDIR/EBOOT.BIN", probe);
    const bool plain = ok && is_elf(probe);
    fs::remove(probe, ec);
    if (!ok || plain) return true;   // nicht lesbar: meldet der Bau
    const std::wstring id = fs::path(std::u8string((const char8_t*)GAMES[gi].disc)).wstring();
    if (msg(T(L"Das Programm in dieser ISO ist verschlüsselt (normal bei einer Kopie der Original-UMD).\n\n"
              L"So geht es weiter (einmalig, ca. 5 Minuten):\n"
              L"1. PPSSPP öffnen: Einstellungen → Werkzeuge → Entwicklerwerkzeuge → das Speichern (Dump) der EBOOT einschalten.\n"
              L"2. Das Spiel in PPSSPP bis zum Titelbild starten. PPSSPP meldet \"Dump Decrypted Eboot\" mit dem Speicherort.\n"
              L"3. Hier die Datei ",
              L"The program in this ISO is encrypted (normal for a copy of the original UMD).\n\n"
              L"How to continue (once, about 5 minutes):\n"
              L"1. Open PPSSPP: Settings → Tools → Developer tools → turn on dumping the EBOOT.\n"
              L"2. Start the game in PPSSPP until the title screen. PPSSPP shows \"Dump Decrypted Eboot\" with the location.\n"
              L"3. Select the file ") + id + T(L"_EBOOT.BIN auswählen (Ordner PSP\\SYSTEM\\DUMP des PPSSPP-Memory-Sticks).\n\n"
              L"Datei jetzt auswählen?",
              L"_EBOOT.BIN here (folder PSP\\SYSTEM\\DUMP of the PPSSPP memory stick).\n\n"
              L"Select the file now?"),
            T(L"ISO hinzufügen", L"Add ISO"), IDI_WARNING_, MB_OKCANCEL) != IDOK)
        return false;
    wchar_t file[MAX_PATH] = {};
    OPENFILENAMEW of = {sizeof of};
    of.hwndOwner = g_wnd;
    of.lpstrFilter = g_en ? L"Decrypted EBOOT (*.BIN)\0*.BIN\0All files\0*.*\0" : L"Entschlüsselte EBOOT (*.BIN)\0*.BIN\0Alle Dateien\0*.*\0";
    of.lpstrFile = file;
    of.nMaxFile = MAX_PATH;
    of.lpstrTitle = T(L"Entschlüsselte EBOOT.BIN aus PPSSPP auswählen", L"Select the decrypted EBOOT.BIN from PPSSPP");
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (!GetOpenFileNameW(&of)) return false;
    if (!is_elf(file)) {
        msg(T(L"Diese Datei ist kein entschlüsseltes Programm. Bitte die Datei aus PPSSPP (…_EBOOT.BIN) wählen.",
              L"This file is not a decrypted program. Please select the file from PPSSPP (…_EBOOT.BIN)."),
            T(L"ISO hinzufügen", L"Add ISO"), IDI_ERROR_);
        return false;
    }
    fs::create_directories(game_dir(gi), ec);
    fs::copy_file(file, dumped_eboot(gi), fs::copy_options::overwrite_existing, ec);
    if (ec) {
        msg(T(L"Die Datei konnte nicht kopiert werden.", L"The file could not be copied."), T(L"ISO hinzufügen", L"Add ISO"), IDI_ERROR_);
        return false;
    }
    return true;
}

// ISO prüfen und dem passenden Spiel zuordnen
void add_iso(const fs::path& iso) {
    if (g_busy) return;
    const std::string id = iso_disc_id(iso);
    if (id.empty()) {
        msg(T(L"Das ist keine lesbare PSP-ISO.", L"This is not a readable PSP ISO."), T(L"ISO hinzufügen", L"Add ISO"), IDI_ERROR_);
        return;
    }
    for (int i = 0; i < 3; i++)
        if (id == GAMES[i].disc) {
            if (!GAMES[i].supported) {
                msg(std::wstring(GAMES[i].title) + T(L" wurde erkannt, wird aber noch nicht unterstützt.", L" was recognized but is not supported yet."), T(L"ISO hinzufügen", L"Add ISO"), IDI_WARNING_);
                return;
            }
            if (!ensure_eboot(i, iso)) return;   // UMD-Kopie: EBOOT aus PPSSPP
            g_state[std::wstring(L"iso_") + GAMES[i].key] = own_iso(i).wstring();   // eigene Kopie
            save_state();
            start_build(i, iso);
            return;
        }
    msg(T(L"Unbekannte Spiel-ID: ", L"Unknown game ID: ") + fs::path(std::u8string(id.begin(), id.end())).wstring() +
            T(L"\nUnterstützt: Project DIVA 1st (ULJM05472).", L"\nSupported: Project DIVA 1st (ULJM05472)."), T(L"ISO hinzufügen", L"Add ISO"), IDI_ERROR_);
}

void pick_iso() {
    wchar_t file[MAX_PATH] = {};
    OPENFILENAMEW of = {sizeof of};
    of.hwndOwner = g_wnd;
    of.lpstrFilter = g_en ? L"PSP ISO (*.iso)\0*.iso\0All files\0*.*\0" : L"PSP-ISO (*.iso)\0*.iso\0Alle Dateien\0*.*\0";
    of.lpstrFile = file;
    of.nMaxFile = MAX_PATH;
    of.lpstrTitle = T(L"ISO auswählen (deine eigene Kopie des Spiels)", L"Select ISO (your own copy of the game)");
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (GetOpenFileNameW(&of)) add_iso(file);
}

void play(int gi) {
    const std::wstring iso = game_iso(gi);
    std::error_code ec;
    if (iso.empty() || !fs::exists(iso, ec)) {
        msg(T(L"Die ISO wurde verschoben oder gelöscht. Bitte wähle sie neu aus.", L"The ISO was moved or deleted. Please select it again."), T(L"Spielen", L"Play"), IDI_ERROR_);
        pick_iso();
        return;
    }
    write_default_settings();
    const fs::path runlog = L.data / L"work" / (std::wstring(GAMES[gi].key) + L"-run.log");
    fs::rename(runlog, fs::path(runlog).replace_extension(L".prev.log"), ec);   // Absturz von vorhin nicht überschreiben
    std::wstring cl = q(game_exe(gi)) + L" --iso " + q(iso) + L" --settings " + q(settings_path()) + L" --save-dir " + q(L.saves) + L" --log " +
                      q(L.data / L"work" / (std::wstring(GAMES[gi].key) + L"-run.log"));
    if (is_elf(dumped_eboot(gi))) cl += L" --eboot " + q(dumped_eboot(gi));   // Programm aus PPSSPP
    // ohne Konsole; Ausgabe in work\<spiel>-start.txt, bei Fehler in <5 s zeigt sie der Launcher
    const fs::path outp = L.data / L"work" / (std::wstring(GAMES[gi].key) + L"-start.txt");
    SECURITY_ATTRIBUTES sa = {sizeof sa, nullptr, TRUE};
    HANDLE out = CreateFileW(outp.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS, 0, nullptr);
    if (out != INVALID_HANDLE_VALUE) {
        const std::string c8 = "> " + u8(cl) + "\r\n";
        WriteFile(out, c8.data(), (DWORD)c8.size(), nullptr, nullptr);
    }
    STARTUPINFOW si = {sizeof si};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = out;
    PROCESS_INFORMATION pi = {};
    const std::wstring cwd = game_dir(gi).wstring();
    const BOOL ok = CreateProcessW(nullptr, cl.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, cwd.c_str(), &si, &pi);
    if (out != INVALID_HANDLE_VALUE) CloseHandle(out);
    if (!ok) {
        msg(T(L"Das Spiel konnte nicht gestartet werden.", L"The game could not be started."), T(L"Spielen", L"Play"), IDI_ERROR_);
        return;
    }
    CloseHandle(pi.hThread);
    std::thread([proc = pi.hProcess, outp, exitp = L.data / L"work" / (std::wstring(GAMES[gi].key) + L"-exit.txt")] {
        DWORD code = 0;
        const bool early = WaitForSingleObject(proc, 5000) == WAIT_OBJECT_0;
        if (!early) WaitForSingleObject(proc, INFINITE);   // Kreuz/Alt+F4 = 0
        if (GetExitCodeProcess(proc, &code)) {
            SYSTEMTIME st;
            GetLocalTime(&st);
            char b[160];
            snprintf(b, sizeof b, "Letztes Spielende: %02d.%02d.%04d %02d:%02d:%02d, Code 0x%08X (%s)\r\n", st.wDay, st.wMonth, st.wYear,
                     st.wHour, st.wMinute, st.wSecond, (unsigned)code, code == 0 ? "normal" : "Fehler/Absturz");
            std::ofstream(exitp, std::ios::binary) << b;
        }
        if (!early && GetExitCodeProcess(proc, &code) && code != 0) PostMessageW(g_wnd, WM_GAME_CRASHED, code, 0);
        else if (early && GetExitCodeProcess(proc, &code) && code != 0 && code != 60) {
            std::ifstream f(outp);
            std::string all((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            if (all.size() > 1500) all = all.substr(0, 1500);
            PostMessageW(g_wnd, WM_GAME_FAILED, code, (LPARAM) new std::wstring(fs::path(std::u8string(all.begin(), all.end())).wstring()));
        }
        CloseHandle(proc);
    }).detach();
}

// ---------------------------------------------------------------- Hilfen: Programme ohne Fenster, Systeminfos
// ohne Konsolenfenster ausführen; cwd, damit tar.exe nur kurze ASCII-Pfade sieht (Umlaute im Benutzernamen)
int run_hidden(std::wstring cl, const fs::path& cwd, DWORD timeout_ms = INFINITE) {
    STARTUPINFOW si = {sizeof si};
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(nullptr, cl.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, cwd.empty() ? nullptr : cwd.c_str(), &si, &pi))
        return -1;
    DWORD code = 1;
    if (WaitForSingleObject(pi.hProcess, timeout_ms) != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 1);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (int)code;
}
fs::path tar_exe() { return known_folder(FOLDERID_System) / L"tar.exe"; }   // ab Win10 1803

std::wstring reg_text(HKEY root, const wchar_t* key, const wchar_t* name) {
    wchar_t b[256] = {};
    DWORD size = sizeof b;
    if (RegGetValueW(root, key, name, RRF_RT_REG_SZ, nullptr, b, &size) != ERROR_SUCCESS) return L"?";
    std::wstring v = b;
    v.erase(v.find_last_not_of(L' ') + 1);   // trailing Leerzeichen
    return v;
}

// PC-Kurzinfo für Fehlerberichte
std::string system_info() {
    std::wstring t = L"DIVA PSP Recomp " + std::wstring(VERSION) + L"\r\n";
    using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    OSVERSIONINFOW ov = {sizeof ov};
    if (auto f = (RtlGetVersionFn)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")) f(&ov);
    t += L"Windows: " + std::to_wstring(ov.dwMajorVersion) + L"." + std::to_wstring(ov.dwMinorVersion) + L" Build " +
         std::to_wstring(ov.dwBuildNumber) + L" (" + reg_text(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"DisplayVersion") + L")\r\n";
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    t += L"CPU: " + reg_text(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString") + L", " +
         std::to_wstring(si.dwNumberOfProcessors) + L" Threads\r\n";
    MEMORYSTATUSEX ms = {sizeof ms};
    GlobalMemoryStatusEx(&ms);
    t += L"RAM: " + std::to_wstring(ms.ullTotalPhys >> 20) + L" MB\r\n";
    DISPLAY_DEVICEW dd = {sizeof dd};
    std::wstring gpus;   // eine Zeile je Karte
    for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &dd, 0); i++, dd.cb = sizeof dd)
        if ((dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) && gpus.find(dd.DeviceString) == std::wstring::npos)
            gpus += L"GPU: " + std::wstring(dd.DeviceString) + L"\r\n";
    t += gpus;
    t += L"Bildschirm: " + std::to_wstring(GetSystemMetrics(SM_CXSCREEN)) + L"x" + std::to_wstring(GetSystemMetrics(SM_CYSCREEN)) +
         L", DPI " + std::to_wstring(GetDpiForWindow(g_wnd ? g_wnd : GetDesktopWindow())) + L"\r\n";
    t += L"Sprache: " + std::wstring(g_en ? L"en" : L"de") + L", Windows-Sprache " + std::to_wstring(GetUserDefaultUILanguage()) + L"\r\n";
    for (int i = 0; i < 3; i++)
        if (game_ready(i)) t += std::wstring(GAMES[i].title) + L": gebaut mit " + g_state[std::wstring(L"built_") + GAMES[i].key] + L", Fassung " +
                              g_state[std::wstring(L"toml_") + GAMES[i].key] + L"\r\n";
    return u8(t);
}

// kopieren; über max nur das Ende (Log)
void copy_tail(const fs::path& from, const fs::path& to, uintmax_t max) {
    std::error_code ec;
    const uintmax_t size = fs::file_size(from, ec);
    if (ec) return;
    if (size <= max) { fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec); return; }
    std::ifstream in(from, std::ios::binary);
    in.seekg((std::streamoff)(size - max));
    std::vector<char> b((size_t)max);
    in.read(b.data(), (std::streamsize)b.size());
    std::ofstream out(to, std::ios::binary);
    const std::string head = "[... gekürzt, nur die letzten " + std::to_string(max >> 10) + " KB ...]\n";
    out.write(head.data(), (std::streamsize)head.size());
    out.write(b.data(), in.gcount());
}

// ---------------------------------------------------------------- Fehler melden
// optionale Beschreibung; false = abgebrochen
HWND g_note_edit;
std::wstring g_note;
bool g_note_done, g_note_ok;

LRESULT CALLBACK note_proc(HWND w, UINT um, WPARAM wp, LPARAM lp) {
    switch (um) {
    case WM_COMMAND:
        if (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL) {
            g_note_ok = LOWORD(wp) == IDOK;
            const int n = GetWindowTextLengthW(g_note_edit);
            g_note.assign(n, L'\0');
            if (n) GetWindowTextW(g_note_edit, g_note.data(), n + 1);
            EnableWindow(g_wnd, TRUE);
            DestroyWindow(w);
        }
        return 0;
    case WM_CTLCOLOREDIT:
        SetTextColor((HDC)wp, g_fg);
        SetBkColor((HDC)wp, ui::theme.field_bg);
        return (LRESULT)ui::theme.field;
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
        SetBkMode((HDC)wp, TRANSPARENT);
        SetTextColor((HDC)wp, g_fg);
        return (LRESULT)g_bg_brush;
    case WM_DRAWITEM:
        ui::draw_button((DRAWITEMSTRUCT*)lp, g_font);
        return TRUE;
    case WM_ERASEBKGND: {
        RECT rc;
        GetClientRect(w, &rc);
        FillRect((HDC)wp, &rc, g_bg_brush);
        return 1;
    }
    case WM_CLOSE: SendMessageW(w, WM_COMMAND, IDCANCEL, 0); return 0;
    case WM_DESTROY: g_note_done = true; return 0;
    }
    return DefWindowProcW(w, um, wp, lp);
}

bool note_dialog(std::wstring& note) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc = {};
        wc.lpfnWndProc = note_proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"DivaNote";
        RegisterClassW(&wc);
        reg = true;
    }
    g_note.clear();
    g_note_done = g_note_ok = false;
    const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    RECT r = {0, 0, 560, 300};
    AdjustWindowRectEx(&r, style, FALSE, WS_EX_DLGMODALFRAME);
    RECT o;
    GetWindowRect(g_wnd, &o);
    const int ww = r.right - r.left, wh = r.bottom - r.top;
    HWND w = CreateWindowExW(WS_EX_DLGMODALFRAME, L"DivaNote", T(L"Fehler melden", L"Report a bug"), style, (o.left + o.right - ww) / 2,
                             (o.top + o.bottom - wh) / 2, ww, wh, g_wnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    ui::dark_caption(w);
    auto ctl = [&](const wchar_t* cls, const wchar_t* text, DWORD st, int x, int y, int cw, int ch, int id) {
        HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | ui::square_style(cls, st), x, y, cw, ch, w, (HMENU)(INT_PTR)id,
                                 GetModuleHandleW(nullptr), nullptr);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);
        return ui::square(c, st);
    };
    ctl(L"STATIC", T(L"Was hast du gemacht, was ist passiert? (optional)\nDer Text kommt in die E-Mail und in den Bericht.",
                     L"What did you do, what happened? (optional)\nThe text goes into the e-mail and into the report."),
        SS_NOPREFIX, 32, 22, 496, 44, 0);
    g_note_edit = ctl(L"EDIT", L"", WS_BORDER | WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN, 32, 74, 496, 150, 0);
    SendMessageW(g_note_edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(6, 6));
    ctl(L"BUTTON", T(L"Weiter", L"Continue"), WS_TABSTOP | BS_DEFPUSHBUTTON, 278, 248, 120, 34, IDOK);
    ctl(L"BUTTON", T(L"Abbrechen", L"Cancel"), WS_TABSTOP, 408, 248, 120, 34, IDCANCEL);
    if (g_dark) SetWindowTheme(g_note_edit, L"DarkMode_Explorer", nullptr);
    EnableWindow(g_wnd, FALSE);
    ShowWindow(w, SW_SHOW);
    SetFocus(g_note_edit);
    MSG m;
    while (!g_note_done) {
        if (GetMessageW(&m, nullptr, 0, 0) <= 0) { PostQuitMessage((int)m.wParam); break; }
        if (!IsDialogMessageW(w, &m)) { TranslateMessage(&m); DispatchMessageW(&m); }
    }
    EnableWindow(g_wnd, TRUE);
    SetForegroundWindow(g_wnd);
    note = g_note;
    return g_note_ok;
}

// C:\Users\<Name> aus den Dateien des Berichts entfernen
void strip_user(const fs::path& p) {
    wchar_t prof[MAX_PATH];
    if (!GetEnvironmentVariableW(L"USERPROFILE", prof, MAX_PATH)) return;
    const std::string from = u8(prof);
    std::ifstream in(p, std::ios::binary);
    std::string s((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    bool hit = false;
    for (size_t pos = 0; (pos = s.find(from, pos)) != std::string::npos; pos += 13, hit = true) s.replace(pos, from.size(), "%USERPROFILE%");
    if (hit) std::ofstream(p, std::ios::binary) << s;
}

// Prozent-Kodierung (UTF-8) für mailto:
std::wstring url_encode(const std::wstring& t) {
    std::wstring r;
    for (unsigned char c : u8(t)) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') r += (wchar_t)c;
        else { wchar_t b[4]; swprintf(b, 4, L"%%%02X", c); r += b; }
    }
    return r;
}

// Standard-Mailprogramm mit Adresse, Betreff und Text öffnen; false = kein Mailprogramm oder Fehler
bool open_mail(const std::wstring& to, const std::wstring& subject, const std::wstring& body) {
    wchar_t cmd[1024];
    DWORD n = 1024;
    if (AssocQueryStringW(ASSOCF_IS_PROTOCOL, ASSOCSTR_COMMAND, L"mailto", L"open", cmd, &n) != S_OK || !cmd[0]) return false;
    std::wstring b = body;
    std::wstring nl;   // Zeilenumbrüche als \r\n
    for (wchar_t c : b) { if (c == L'\r') continue; if (c == L'\n') nl += L'\r'; nl += c; }
    const std::wstring url = L"mailto:" + to + L"?subject=" + url_encode(subject) + L"&body=" + url_encode(nl);
    return (INT_PTR)ShellExecuteW(g_wnd, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL) > 32;
}

// Mailprogramm ging nicht auf: Adresse und Text zum Markieren und Kopieren (kein Kopieren-Knopf)
void mail_failed_dialog(const fs::path& out, const std::wstring& note) {
    ui::Dialog d;
    d.title = T(L"Fehler melden", L"Report a bug");
    d.icon = IDI_WARNING_;
    const bool zip = out.extension() == L".zip";
    d.text = std::wstring(T(L"Das Mailprogramm konnte nicht automatisch geöffnet werden.\n\n"
                            L"Bitte schick selbst eine E-Mail an die Adresse unten. Adresse und Text kannst du markieren und kopieren.\n\n",
                            L"Your e-mail program could not be opened automatically.\n\n"
                            L"Please send an e-mail yourself to the address below. You can select and copy the address and the text.\n\n")) +
             (zip ? T(L"Häng unbedingt die Zip-Datei mit an:\n", L"Please attach the zip file:\n")
                  : T(L"Häng unbedingt die Dateien aus diesem Ordner mit an:\n", L"Please attach the files from this folder:\n")) +
             out.wstring();
    d.copy = std::wstring(REPORT_TO) + (note.empty() ? L"" : L"\n\n" + note);
    d.buttons[0] = L"OK";
    d.ids[0] = IDOK;
    ui::show(dlg_owner(), d);
}

// Logs, Einstellungen, PC-Infos als ZIP auf den Desktop (unter 10 MB, passt in eine E-Mail), dann Mailprogramm öffnen
void report_bug() {
    std::wstring note;
    if (!note_dialog(note)) return;
    SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32514)));   // Sanduhr
    std::error_code ec;
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t stamp[32];
    swprintf(stamp, 32, L"%04d%02d%02d-%02d%02d%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    const std::wstring name = std::wstring(T(L"DIVA-Fehlerbericht-", L"DIVA-bug-report-")) + stamp;
    const fs::path staging = L.data / L"work" / L"report";
    const std::string sys = system_info();
    int rc = -1;
    for (uintmax_t cap : {3u << 20, 1u << 20, 256u << 10}) {   // je Log; kleiner, bis die ZIP unter 9.5 MB ist
        fs::remove_all(staging, ec);
        fs::create_directories(staging / L"files", ec);
        for (auto& e : fs::directory_iterator(L.data / L"work", ec)) {
            const std::wstring ext = e.path().extension().wstring();
            if (e.is_regular_file(ec) && (ext == L".log" || ext == L".txt")) copy_tail(e.path(), staging / L"files" / e.path().filename(), cap);
        }
        for (const wchar_t* n : {L"settings.ini", L"launcher.ini"})
            if (fs::exists(L.cfg / n, ec)) fs::copy_file(L.cfg / n, staging / L"files" / n, fs::copy_options::overwrite_existing, ec);
        std::ofstream(staging / L"files" / L"system.txt", std::ios::binary) << sys;
        if (!note.empty()) std::ofstream(staging / L"files" / T(L"beschreibung.txt", L"description.txt"), std::ios::binary) << u8(note);
        uintmax_t total = 0;
        for (auto& e : fs::directory_iterator(staging / L"files", ec)) total += e.file_size(ec);
        if (total > (10u << 20))   // zu groß: Log der vorherigen Runde weglassen
            for (auto& e : fs::directory_iterator(L.data / L"work", ec))
                if (e.path().filename().wstring().ends_with(L".prev.log")) fs::remove(staging / L"files" / e.path().filename(), ec);
        std::wstring names;
        for (auto& e : fs::directory_iterator(staging / L"files", ec)) {
            strip_user(e.path());
            names += L" " + q(e.path().filename().wstring());
        }
        rc = run_hidden(q(tar_exe()) + L" -a -c -f report.zip -C files" + names, staging, 120000);
        if (rc != 0 || fs::file_size(staging / L"report.zip", ec) < 9500000) break;
    }
    fs::path out = known_folder(FOLDERID_Desktop) / (name + L".zip");
    if (rc == 0 && fs::exists(staging / L"report.zip", ec)) {
        fs::copy_file(staging / L"report.zip", out, fs::copy_options::overwrite_existing, ec);
        if (ec) out.clear();
    } else out.clear();
    if (out.empty()) {   // ohne tar.exe: Ordner statt ZIP
        out = known_folder(FOLDERID_Desktop) / name;
        fs::copy(staging / L"files", out, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    }
    fs::remove_all(staging, ec);
    SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)));
    const std::wstring privacy = T(L"\n\nDer Bericht enthält Logs, Einstellungen und Infos zu deinem PC (Windows, CPU, Grafikkarte), keine Spieldateien und keinen Benutzernamen.",
                                   L"\n\nThe report contains logs, settings and info about your PC (Windows, CPU, graphics card), no game files and no user name.");
    const std::wstring sel = L"/select,\"" + out.wstring() + L"\"";
    auto show_file = [&] { ShellExecuteW(g_wnd, L"open", L"explorer.exe", sel.c_str(), nullptr, SW_SHOWNORMAL); };
    if (!*REPORT_TO) {   // ohne Adresse (eigener Bau): nur speichern
        msg(T(L"Fehlerbericht gespeichert:\n", L"Bug report saved:\n") + out.wstring() + privacy, T(L"Fehler melden", L"Report a bug"), IDI_SUCCESS);
        show_file();
        return;
    }
    const bool zip = out.extension() == L".zip";
    const std::wstring subject = L"DIVA PSP Recomp " + std::wstring(VERSION) + T(L": Fehlerbericht", L": bug report");
    std::wstring body = note.size() > 1500 ? note.substr(0, 1500) + L" […]" : note;   // ganzer Text steht im Bericht
    if (!body.empty()) body += L"\n\n";
    body += (zip ? T(L"(Bitte hier die Datei ", L"(Please attach the file ") + out.filename().wstring() + T(L" vom Desktop anhängen.)", L" from your desktop here.)")
                 : std::wstring(T(L"(Bitte hier die Dateien aus dem Ordner ", L"(Please attach the files from the folder ")) + out.filename().wstring() +
                       T(L" auf dem Desktop anhängen.)", L" on your desktop here.)"));
    if (open_mail(REPORT_TO, subject, body)) {
        show_file();
        msg(T(L"Fehlerbericht gespeichert:\n", L"Bug report saved:\n") + out.wstring() +
                (zip ? T(L"\n\nDein Mailprogramm wurde geöffnet. Bitte häng die Zip-Datei an die E-Mail an und schick sie ab.",
                         L"\n\nYour e-mail program was opened. Please attach the zip file to the e-mail and send it.")
                     : T(L"\n\nDein Mailprogramm wurde geöffnet. Bitte häng die Dateien aus dem Ordner an die E-Mail an und schick sie ab.",
                         L"\n\nYour e-mail program was opened. Please attach the files from the folder to the e-mail and send it.")) +
                privacy,
            T(L"Fehler melden", L"Report a bug"), IDI_SUCCESS);
    } else {
        mail_failed_dialog(out, note);
        show_file();
    }
}

// ---------------------------------------------------------------- Über (gegliedert wie Spiele-Credits)
const int ABOUT_HEAD = 500, ABOUT_LINK = 501, ABOUT_DIM = 502, ABOUT_LICENSE = 510;
bool g_about_done;

fs::path license_file() {
    std::error_code ec;
    for (const fs::path& p : {L.root / L"LICENSE", L.root / L"src" / L"LICENSE", L.src / L"LICENSE"})
        if (!p.empty() && fs::exists(p, ec)) return p;
    return {};
}

LRESULT CALLBACK about_proc(HWND w, UINT um, WPARAM wp, LPARAM lp) {
    switch (um) {
    case WM_COMMAND: {
        const int id = LOWORD(wp);
        if (id == ABOUT_LINK && HIWORD(wp) == STN_CLICKED)
            ShellExecuteW(w, L"open", L"https://thenounproject.com/creator/paulina_tesoroni/", nullptr, nullptr, SW_SHOWNORMAL);
        else if (id == ABOUT_LICENSE) {
            const fs::path p = license_file();
            if (!p.empty()) ShellExecuteW(w, L"open", L"notepad.exe", q(p).c_str(), nullptr, SW_SHOWNORMAL);
        } else if (id == IDOK || id == IDCANCEL) {
            EnableWindow(g_wnd, TRUE);
            DestroyWindow(w);
        }
        return 0;
    }
    case WM_SETCURSOR:
        if (GetDlgCtrlID((HWND)wp) == ABOUT_LINK) { SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32649))); return TRUE; }   // Hand
        break;
    case WM_CTLCOLORSTATIC: {
        const int id = GetDlgCtrlID((HWND)lp);
        SetBkMode((HDC)wp, TRANSPARENT);
        SetTextColor((HDC)wp, id == ABOUT_LINK ? (g_dark ? RGB(96, 165, 250) : RGB(0, 95, 184)) : id == ABOUT_HEAD || id == ABOUT_DIM ? ui::theme.dim : g_fg);
        return (LRESULT)g_bg_brush;
    }
    case WM_CTLCOLORBTN:
        SetBkMode((HDC)wp, TRANSPARENT);
        return (LRESULT)g_bg_brush;
    case WM_DRAWITEM:
        ui::draw_button((DRAWITEMSTRUCT*)lp, g_font);
        return TRUE;
    case WM_ERASEBKGND: {
        RECT rc;
        GetClientRect(w, &rc);
        FillRect((HDC)wp, &rc, g_bg_brush);
        return 1;
    }
    case WM_CLOSE: SendMessageW(w, WM_COMMAND, IDOK, 0); return 0;
    case WM_DESTROY: g_about_done = true; return 0;
    }
    return DefWindowProcW(w, um, wp, lp);
}

void about() {
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc = {};
        wc.lpfnWndProc = about_proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"DivaAbout";
        RegisterClassW(&wc);
        reg = true;
    }
    static HFONT f_title = CreateFontW(-32, 0, 0, 0, FW_HEAVY, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    static HFONT f_head = CreateFontW(-12, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    static HFONT f_name = CreateFontW(-18, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    static HFONT f_link = CreateFontW(-18, 0, 0, 0, FW_SEMIBOLD, 0, TRUE, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    static HFONT f_body = CreateFontW(-14, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    static HFONT f_small = CreateFontW(-12, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    struct Item { HFONT f; int id; std::wstring t; int gap; };   // gap = Abstand davor
    const std::wstring ver = std::wstring(T(L"Version ", L"Version ")) + VERSION;
    const Item items[] = {
        {f_title, 0, L"DIVA PSP Recomp", 0},
        {f_body, ABOUT_DIM, ver, 0},
        {f_body, 0, T(L"Hatsune Miku: Project DIVA für die PSP, statisch recompiliert und nativ unter Windows.",
                      L"Hatsune Miku: Project DIVA for the PSP, statically recompiled and running natively on Windows."), 8},
        {f_head, ABOUT_HEAD, L"LEAD DEVELOPER", 18},
        {f_name, 0, L"Simulant235", 2},
        {f_head, ABOUT_HEAD, T(L"OPEN SOURCE – DANKE AN", L"OPEN SOURCE – THANKS TO"), 18},
        {f_body, 0,
         T(L"PPSSPP – Henrik Rydgård und Mitwirkende (GPL 2.0+)\n"
           L"FFmpeg – ATRAC3-Decoder für den Ton der Videos (LGPL 2.1+)\n"
           L"xBRZ – Zenju, Texturfilter (GPL 3)\n"
           L"SDL3 – Sam Lantinga und Mitwirkende, Controller (zlib)\n"
           L"llvm-mingw – Martin Storsjö, mit LLVM/Clang und mingw-w64\n"
           L"CMake – Kitware (BSD-3-Clause)\n"
           L"Ghidra – NSA, mit ghidra-allegrex von kotcrab (Apache 2.0)\n"
           L"pspdev / PSPSDK – Werkzeuge für die PSP-Entwicklung\n"
           L"und die PSP-Homebrew- und Emulations-Community",
           L"PPSSPP – Henrik Rydgård and contributors (GPL 2.0+)\n"
           L"FFmpeg – ATRAC3 decoder for the sound of the videos (LGPL 2.1+)\n"
           L"xBRZ – Zenju, texture filter (GPL 3)\n"
           L"SDL3 – Sam Lantinga and contributors, controllers (zlib)\n"
           L"llvm-mingw – Martin Storsjö, with LLVM/Clang and mingw-w64\n"
           L"CMake – Kitware (BSD-3-Clause)\n"
           L"Ghidra – NSA, with ghidra-allegrex by kotcrab (Apache 2.0)\n"
           L"pspdev / PSPSDK – tools for PSP development\n"
           L"and the PSP homebrew and emulation community"),
         4},
        {f_head, ABOUT_HEAD, L"ICONS", 18},
        {f_link, ABOUT_LINK, L"Paulina Tesoroni", 2},
        {f_body, 0, T(L"Set „Iconic Vocal Synth Songs“, Noun Project, CC BY 3.0 (angepasst)",
                      L"Set “Iconic Vocal Synth Songs”, Noun Project, CC BY 3.0 (modified)"), 0},
        {f_head, ABOUT_HEAD, T(L"LIZENZ", L"LICENSE"), 18},
        {f_body, 0, T(L"GNU GPL v3 · © 2026 Simulant235 · Datei LICENSE\nTeile von Dritten behalten ihre eigene Lizenz (src\\third_party, tools).",
                      L"GNU GPL v3 · © 2026 Simulant235 · file LICENSE\nThird-party parts keep their own licenses (src\\third_party, tools)."), 4},
        {f_small, ABOUT_DIM, T(L"Inoffizielles Fan-Projekt, kein Produkt von SEGA oder Crypton Future Media. Keine Spieldateien enthalten.\n"
                               L"Hatsune Miku: Project DIVA © SEGA · Hatsune Miku © Crypton Future Media, INC. www.piapro.net",
                               L"Unofficial fan project, not a product of SEGA or Crypton Future Media. No game files included.\n"
                               L"Hatsune Miku: Project DIVA © SEGA · Hatsune Miku © Crypton Future Media, INC. www.piapro.net"), 20},
    };
    const int W = 640, M = 24, tw = W - 2 * M;
    int hs[std::size(items)], ch = 20;
    std::wstring txt[std::size(items)];
    for (size_t i = 0; i < std::size(items); i++) {
        txt[i] = ui::wrap_text(items[i].f, items[i].t, tw - 6);
        hs[i] = ui::detail::text_height(items[i].f, txt[i].c_str(), tw, DT_CENTER) + 2;
        ch += items[i].gap + hs[i];
    }
    ch += 24 + 34 + 18;
    const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    RECT r = {0, 0, W, ch};
    AdjustWindowRectEx(&r, style, FALSE, WS_EX_DLGMODALFRAME);
    RECT o, wa;
    GetWindowRect(g_wnd, &o);
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    const int ww = r.right - r.left, wh = r.bottom - r.top;
    const int x = (o.left + o.right - ww) / 2, y = std::clamp<int>((o.top + o.bottom - wh) / 2, wa.top, std::max<int>(wa.top, wa.bottom - wh));
    HWND w = CreateWindowExW(WS_EX_DLGMODALFRAME, L"DivaAbout", T(L"Über", L"About"), style, x, y, ww, wh, g_wnd, nullptr,
                             GetModuleHandleW(nullptr), nullptr);
    ui::dark_caption(w);
    int cy = 20;
    for (size_t i = 0; i < std::size(items); i++) {
        cy += items[i].gap;
        int cx = M, cw = tw;
        if (items[i].id == ABOUT_LINK) {   // klickbar nur über dem Namen
            cw = ui::detail::text_width(items[i].f, items[i].t.c_str()) + 4;
            cx = (W - cw) / 2;
        }
        HWND c = CreateWindowExW(0, L"STATIC", txt[i].c_str(), WS_CHILD | WS_VISIBLE | SS_CENTER | SS_NOPREFIX | SS_EDITCONTROL | (items[i].id == ABOUT_LINK ? SS_NOTIFY : 0),
                                 cx, cy, cw, hs[i], w, (HMENU)(INT_PTR)items[i].id, GetModuleHandleW(nullptr), nullptr);
        SendMessageW(c, WM_SETFONT, (WPARAM)items[i].f, TRUE);
        cy += hs[i];
    }
    auto btn = [&](const wchar_t* t, int bx, int bw, int id, DWORD extra) {
        HWND b = CreateWindowExW(0, L"BUTTON", t, WS_CHILD | WS_VISIBLE | WS_TABSTOP | ui::square_style(L"BUTTON", extra), bx, ch - 52, bw, 34, w,
                                 (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
        SendMessageW(b, WM_SETFONT, (WPARAM)g_font, TRUE);
        return ui::square(b, extra);
    };
    HWND ok;
    if (!license_file().empty()) {
        btn(T(L"Lizenz anzeigen", L"Show license"), W / 2 - 170, 160, ABOUT_LICENSE, 0);
        ok = btn(L"OK", W / 2 + 10, 160, IDOK, BS_DEFPUSHBUTTON);
    } else ok = btn(L"OK", (W - 160) / 2, 160, IDOK, BS_DEFPUSHBUTTON);
    g_about_done = false;
    EnableWindow(g_wnd, FALSE);
    ShowWindow(w, SW_SHOW);
    SetFocus(ok);
    MSG m;
    while (!g_about_done) {
        if (GetMessageW(&m, nullptr, 0, 0) <= 0) { PostQuitMessage((int)m.wParam); break; }
        if (!IsDialogMessageW(w, &m)) { TranslateMessage(&m); DispatchMessageW(&m); }
    }
    EnableWindow(g_wnd, TRUE);
    SetForegroundWindow(g_wnd);
}

// ---------------------------------------------------------------- Deinstallieren
void fill_uninstall_list() {   // Knöpfe nur wenn was da ist
    bool any = false;
    for (int i = 0; i < 3; i++) any |= game_ready(i);
    EnableWindow(g_btn_uninst_game, any);
    std::error_code ec;
    EnableWindow(g_btn_del_saves, fs::exists(L.saves, ec) && !fs::is_empty(L.saves, ec));
}

bool remove_dir(const fs::path& p) {
    std::error_code ec;
    fs::remove_all(p, ec);
    return !ec;
}

void uninstall_game() {
    // Menü mit installierten Spielen
    HMENU m = CreatePopupMenu();
    for (int i = 0; i < 3; i++)
        if (game_ready(i)) AppendMenuW(m, MF_STRING, 1 + i, GAMES[i].title);
    RECT rc;
    GetWindowRect(g_btn_uninst_game, &rc);
    const int pick = TrackPopupMenu(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN | TPM_NONOTIFY, rc.left, rc.bottom, 0, g_wnd, nullptr);
    DestroyMenu(m);
    if (pick < 1) return;
    const int gi = pick - 1;
    if (msg(g_en ? L"Uninstall " + std::wstring(GAMES[gi].title) + L"?\n\nThe built game will be deleted. Your ISO and your save data are kept; "
                   L"you can reinstall it at any time."
                 : std::wstring(GAMES[gi].title) + L" deinstallieren?\n\nDas gebaute Spiel wird gelöscht. Deine ISO und deine Spielstände bleiben erhalten; "
                   L"du kannst es jederzeit neu installieren.",
            T(L"Spiel deinstallieren", L"Uninstall game"), IDI_UNINSTALL, MB_YESNO | MB_DEFBUTTON2) != IDYES)
        return;
    const bool ok = remove_dir(game_dir(gi)) & remove_dir(L.data / L"work" / GAMES[gi].key);
    g_state.erase(std::wstring(L"iso_") + GAMES[gi].key);
    g_state.erase(std::wstring(L"built_") + GAMES[gi].key);
    save_state();
    refresh_tiles();
    fill_uninstall_list();
    if (ok) msg(std::wstring(GAMES[gi].title) + T(L" wurde deinstalliert.", L" was uninstalled."), T(L"Spiel deinstallieren", L"Uninstall game"), IDI_SUCCESS);
    else msg(T(L"Nicht alles konnte gelöscht werden. Läuft das Spiel noch?", L"Not everything could be deleted. Is the game still running?"),
             T(L"Spiel deinstallieren", L"Uninstall game"), IDI_ERROR_);
}

void delete_saves() {
    if (msg(T(L"Alle Spielstände löschen?\n\nDas kann nicht rückgängig gemacht werden.\nOrdner: ",
              L"Delete all save data?\n\nThis cannot be undone.\nFolder: ") + L.saves.wstring(),
            T(L"Spielstände löschen", L"Delete save data"), IDI_WARNING_, MB_YESNO | MB_DEFBUTTON2) != IDYES)
        return;
    std::error_code ec;
    bool ok = true;
    for (auto& e : fs::directory_iterator(L.saves, ec)) { fs::remove_all(e.path(), ec); if (ec) ok = false; }
    fill_uninstall_list();
    if (ok) msg(T(L"Alle Spielstände wurden gelöscht.", L"All save data was deleted."), T(L"Spielstände löschen", L"Delete save data"), IDI_SUCCESS);
    else msg(T(L"Nicht alles konnte gelöscht werden. Läuft das Spiel noch?", L"Not everything could be deleted. Is the game still running?"),
             T(L"Spielstände löschen", L"Delete save data"), IDI_ERROR_);
}

// Registry-Key des Setups ("Apps"), Startmenü-Link
const wchar_t* const UNINSTALL_KEY = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\DIVA PSP Recomp";
fs::path start_menu_link() { return known_folder(FOLDERID_Programs) / L"DIVA PSP Recomp.lnk"; }
fs::path desktop_link() { return known_folder(FOLDERID_Desktop) / L"DIVA PSP Recomp.lnk"; }
bool is_installed() {   // Setup, kein Checkout
    std::error_code ec;
    return fs::equivalent(L.root, L.data, ec);
}

// alles weg: Spiele, Bau, Einstellungen, Links, Apps-Eintrag, optional Spielstände; die laufende Exe löscht ein cmd danach
bool uninstall_all() {
    if (msg(T(L"DIVA PSP Recomp komplett deinstallieren?\n\nGelöscht werden alle installierten Spiele, Einstellungen und die Verknüpfungen. "
              L"Deine ISO-Dateien bleiben unberührt.",
              L"Uninstall DIVA PSP Recomp completely?\n\nAll installed games, settings and the shortcuts will be deleted. "
              L"Your ISO files are not touched."),
            T(L"Alles deinstallieren", L"Uninstall everything"), IDI_UNINSTALL, MB_YESNO | MB_DEFBUTTON2) != IDYES)
        return false;
    std::error_code ec;
    const bool has_saves = fs::exists(L.saves, ec) && !fs::is_empty(L.saves, ec);
    bool keep_saves = false;
    if (has_saves) {
        const int a = msg(T(L"Spielstände behalten?\n\nJa: Spielstände bleiben im Ordner\n", L"Keep your save data?\n\nYes: save data stays in the folder\n") +
                              L.saves.wstring() +
                              T(L"\nNein: Spielstände werden ebenfalls gelöscht (nicht rückgängig zu machen).",
                                L"\nNo: save data is deleted as well (cannot be undone)."),
                          T(L"Alles deinstallieren", L"Uninstall everything"), IDI_WARNING_, MB_YESNOCANCEL);
        if (a == IDCANCEL) return false;
        keep_saves = a == IDYES;
    }
    // nur der eigene Ordner
    if (L.data.filename() != L"DIVA PSP Recomp" || L.data.parent_path() != known_folder(FOLDERID_LocalAppData)) {
        msg(T(L"Unerwarteter Installationsordner, es wird nichts gelöscht:\n", L"Unexpected install folder, nothing is deleted:\n") +
                L.data.wstring(), T(L"Alles deinstallieren", L"Uninstall everything"), IDI_ERROR_);
        return false;
    }
    const bool installed = is_installed();
    fs::remove(desktop_link(), ec);
    fs::remove(start_menu_link(), ec);
    RegDeleteTreeW(HKEY_CURRENT_USER, UNINSTALL_KEY);
    for (auto& e : fs::directory_iterator(L.data, ec))
        if (!(keep_saves && e.path().filename() == L"saves")) fs::remove_all(e.path(), ec);   // laufende Exe bleibt
    if (installed) {   // danach Exe (ggf. Ordner) löschen
        // cmd /s /c "...": nur das äußere Quote-Paar fällt weg
        std::wstring cl = L"\"" + (known_folder(FOLDERID_System) / L"cmd.exe").wstring() + L"\" /d /s /c \"\"" +
                          (known_folder(FOLDERID_System) / L"ping.exe").wstring() + L"\" -n 3 127.0.0.1 >nul & ";
        if (keep_saves) cl += L"del /f /q \"" + (L.data / L"DIVA Launcher.exe").wstring() + L"\"\"";
        else cl += L"rmdir /s /q \"" + L.data.wstring() + L"\"\"";
        STARTUPINFOW si = {sizeof si};
        PROCESS_INFORMATION pi = {};
        if (CreateProcessW(nullptr, cl.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, known_folder(FOLDERID_LocalAppData).c_str(), &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
    }
    msg(keep_saves ? T(L"Deinstalliert. Deine Spielstände liegen weiter in\n", L"Uninstalled. Your save data is still in\n") + L.saves.wstring()
                   : std::wstring(T(L"Deinstalliert.", L"Uninstalled.")),
        T(L"Alles deinstallieren", L"Uninstall everything"), IDI_SUCCESS);
    if (g_wnd) DestroyWindow(g_wnd);
    return true;
}

// ---------------------------------------------------------------- Hinweis beim Start (inoffizielles Fan-Projekt)
#define DISCLAIMER_TITLE T(L"Inoffizielles Fan-Projekt", L"Unofficial fan project")
#define DISCLAIMER_TEXT T( \
    L"DIVA PSP Recomp ist kein Produkt von SEGA oder Crypton Future Media und steht in keiner Verbindung zu ihnen. " \
    L"Es wird von ihnen weder unterstützt noch geprüft. Es ist ein kostenloses, nicht kommerzielles Fan-Projekt.\n\n" \
    L"Es sind keine Spieldateien enthalten, und es werden keine verteilt. Du brauchst deine eigene, rechtmäßig erworbene " \
    L"Kopie des Spiels. Das Spiel wird nur auf deinem PC aus deiner eigenen Kopie gebaut.\n\n" \
    L"Hatsune Miku: Project DIVA © SEGA. Hatsune Miku © Crypton Future Media, INC.", \
    L"DIVA PSP Recomp is not a product of SEGA or Crypton Future Media and is not affiliated with them. " \
    L"It is neither endorsed nor reviewed by them. It is a free, non-commercial fan project.\n\n" \
    L"No game files are included, and none are distributed. You need your own, legally obtained copy of the game. " \
    L"The game is built only on your PC from your own copy.\n\n" \
    L"Hatsune Miku: Project DIVA © SEGA. Hatsune Miku © Crypton Future Media, INC.")

void show_disclaimer(bool on_start) {
    if (on_start && g_state[L"disclaimer_hide"] == L"1") return;
    const bool hide = notice(g_wnd, L"DIVA PSP Recomp", DISCLAIMER_TITLE, DISCLAIMER_TEXT,
                             on_start ? T(L"Nicht mehr anzeigen", L"Don't show again") : nullptr);
    if (on_start && hide) { g_state[L"disclaimer_hide"] = L"1"; save_state(); }
}

std::wstring privacy_text() {
    return T(L"Kurz zum Datenschutz:\n\n"
             L"Der Launcher sucht auf GitHub nach Updates. Dabei sieht GitHub deine IP-Adresse, sonst wird nichts übertragen.\n\n"
             L"\"Fehler melden\" legt eine ZIP mit Logs, Einstellungen und PC-Infos (Windows, CPU, Grafikkarte) auf deinen Desktop "
             L"und öffnet dein Mailprogramm. Verschickt wird nichts automatisch, nur wenn du die E-Mail selbst abschickst.",
             L"A quick note on privacy:\n\n"
             L"The launcher checks GitHub for updates. GitHub sees your IP address, nothing else is sent.\n\n"
             L"\"Report a bug\" puts a ZIP with logs, settings and PC info (Windows, CPU, graphics card) on your desktop and opens your "
             L"e-mail program. Nothing is sent automatically, only if you send the e-mail yourself.");
}

// Design anwenden (Farben, Titelleiste, DarkMode_*-Themes, Menüs, Bilder)
void apply_theme() {
    init_theme_colors();
    const BOOL dark = g_dark;
    DwmSetWindowAttribute(g_wnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
    if (HMODULE ux = GetModuleHandleW(L"uxtheme.dll")) {   // dunkle Kontextmenüs
        using SetMode = int(WINAPI*)(int);
        using Flush = void(WINAPI*)();
        if (auto f = (SetMode)GetProcAddress(ux, MAKEINTRESOURCEA(135))) f(g_dark ? 2 : 0);
        if (auto f = (Flush)GetProcAddress(ux, MAKEINTRESOURCEA(136))) f();
    }
    for (HWND c = GetWindow(g_wnd, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
        wchar_t cls[32];
        GetClassNameW(c, cls, 32);
        if (_wcsicmp(cls, L"ComboBox") == 0) SetWindowTheme(c, g_dark ? L"DarkMode_CFD" : nullptr, nullptr);
        else if (_wcsicmp(cls, L"Button") == 0 || _wcsicmp(cls, L"msctls_progress32") == 0)
            SetWindowTheme(c, g_dark ? L"DarkMode_Explorer" : nullptr, nullptr);
        else if (_wcsicmp(cls, L"Edit") == 0) SetWindowTheme(c, g_dark ? L"DarkMode_CFD" : nullptr, nullptr);
    }
    if (g_tip) SetWindowTheme(g_tip, g_dark ? L"DarkMode_Explorer" : nullptr, nullptr);   // dunkle Tooltips
    const int k = g_dark ? 1 : 0;
    for (int i = 0; i < 3; i++) g_img_game[i] = g_img_dark[k][i];
    g_img_loading = g_img_dark[k][3];
    g_img_warning = g_img_dark[k][4];
    RedrawWindow(g_wnd, nullptr, nullptr, RDW_ERASE | RDW_INVALIDATE | RDW_FRAME | RDW_ALLCHILDREN);
}

// ---- Seite „Tastenbelegung“: je PSP-Knopf zwei Tastatur-Tasten (Klick, dann Taste drücken) und eine Controller-Taste
// nach Position (Auswahlliste). Gespeichert als key_<knopf> = <VK> <VK> und pad_<knopf> = <position> in settings.ini;
// die Runtime liest beides (run.cpp, window.cpp). Reihenfolge wie BUTTON_NAMES in rt.h.
const char* const KEY_NAMES[12] = {"up", "right", "down", "left", "circle", "cross", "square", "triangle", "start", "select", "l", "r"};
const char* const PAD_KEYS[12] = {"up", "right", "down", "left", "east", "south", "west", "north", "start", "back", "lb", "rb"};
const int KEY_DEFAULT[12][2] = {{VK_UP, 0}, {VK_RIGHT, 0}, {VK_DOWN, 0}, {VK_LEFT, 0}, {'D', 'L'}, {'S', 'K'}, {'A', 'J'}, {'W', 'I'},
                                {VK_RETURN, 0}, {VK_SPACE, 0}, {'Q', 0}, {'E', 0}};
HWND g_key_btn[12][2], g_key_pad[12], g_key_status;
int g_kv[12][2], g_kp[12];               // Tasten (VK, 0 = keine) und Controller-Position (Index in PAD_KEYS, 12 = keine)
int g_capture_row = -1, g_capture_col = 0;   // wartet auf einen Tastendruck für dieses Feld

const wchar_t* key_label(int i) {
    static const wchar_t* de[12] = {L"Steuerkreuz ↑", L"Steuerkreuz →", L"Steuerkreuz ↓", L"Steuerkreuz ←", L"○ Kreis", L"× Kreuz",
                                    L"□ Quadrat", L"△ Dreieck", L"START", L"SELECT", L"L", L"R"};
    static const wchar_t* en[12] = {L"D-pad ↑", L"D-pad →", L"D-pad ↓", L"D-pad ←", L"○ Circle", L"× Cross",
                                    L"□ Square", L"△ Triangle", L"START", L"SELECT", L"L", L"R"};
    return g_en ? en[i] : de[i];
}

std::wstring vk_name(int vk) {
    if (!vk) return L"—";
    UINT sc = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    switch (vk) {   // Tasten mit Erweiterungs-Bit (sonst nennt Windows die Ziffernblock-Variante)
    case VK_UP: case VK_DOWN: case VK_LEFT: case VK_RIGHT: case VK_INSERT: case VK_DELETE: case VK_HOME: case VK_END:
    case VK_PRIOR: case VK_NEXT: case VK_RCONTROL: case VK_RMENU: case VK_DIVIDE: case VK_NUMLOCK: sc |= 0x100; break;
    }
    wchar_t buf[64] = {};
    if (GetKeyNameTextW((LONG)(sc << 16), buf, 64) > 0) return buf;
    return L"#" + std::to_wstring(vk);
}

void key_refresh() {
    for (int i = 0; i < 12; i++) {
        for (int c = 0; c < 2; c++)
            SetWindowTextW(g_key_btn[i][c], (g_capture_row == i && g_capture_col == c) ? T(L"Taste drücken …", L"Press a key …")
                                                                                       : vk_name(g_kv[i][c]).c_str());
        SendMessageW(g_key_pad[i], CB_SETCURSEL, g_kp[i], 0);
    }
}

void key_defaults() {
    for (int i = 0; i < 12; i++) { g_kv[i][0] = KEY_DEFAULT[i][0]; g_kv[i][1] = KEY_DEFAULT[i][1]; g_kp[i] = i; }
}

void key_load(std::map<std::wstring, std::wstring>& m) {
    key_defaults();
    for (int i = 0; i < 12; i++) {
        const std::wstring k = L"key_" + fs::path(KEY_NAMES[i]).wstring(), p = L"pad_" + fs::path(KEY_NAMES[i]).wstring();
        if (m.count(k)) {
            int a = 0, b = 0;
            swscanf(m[k].c_str(), L"%d %d", &a, &b);
            g_kv[i][0] = std::clamp(a, 0, 255);
            g_kv[i][1] = std::clamp(b, 0, 255);
        }
        if (m.count(p)) {
            g_kp[i] = 12;   // "none" oder unbekannt
            for (int j = 0; j < 12; j++)
                if (u8(m[p]) == PAD_KEYS[j]) g_kp[i] = j;
        }
    }
}

std::string key_settings() {
    std::string s;
    for (int i = 0; i < 12; i++)
        s += std::string("key_") + KEY_NAMES[i] + " = " + std::to_string(g_kv[i][0]) + " " + std::to_string(g_kv[i][1]) + "\n" +
             "pad_" + KEY_NAMES[i] + " = " + (g_kp[i] < 12 ? PAD_KEYS[g_kp[i]] : "none") + "\n";
    return s;
}

void key_status(const std::wstring& s) { SetWindowTextW(g_key_status, s.c_str()); }

// Tastendruck während der Aufnahme; true = verbraucht
bool key_capture(const MSG& m) {
    if (g_capture_row < 0 || (m.message != WM_KEYDOWN && m.message != WM_SYSKEYDOWN)) return false;
    int vk = (int)m.wParam;
    if (vk == VK_SHIFT) vk = (MapVirtualKeyW((m.lParam >> 16) & 0xFF, MAPVK_VSC_TO_VK_EX) == VK_RSHIFT) ? VK_RSHIFT : VK_LSHIFT;
    if (vk == VK_CONTROL) vk = (m.lParam & (1 << 24)) ? VK_RCONTROL : VK_LCONTROL;
    if (vk == VK_MENU) vk = (m.lParam & (1 << 24)) ? VK_RMENU : VK_LMENU;
    const int row = g_capture_row, col = g_capture_col;
    g_capture_row = -1;
    if (vk == VK_ESCAPE) { key_status(L""); key_refresh(); return true; }
    if (vk == VK_DELETE || vk == VK_BACK) {
        g_kv[row][col] = 0;
        key_status(T(L"Taste entfernt.", L"Key removed."));
    } else if (vk >= VK_F1 && vk <= VK_F24) {
        key_status(T(L"F-Tasten sind für das Spielfenster reserviert (F3 Leistung, F11 Vollbild).",
                     L"F keys are reserved for the game window (F3 performance, F11 fullscreen)."));
    } else if (vk == VK_LWIN || vk == VK_RWIN || vk == VK_APPS) {
        key_status(T(L"Diese Taste geht nicht.", L"This key cannot be used."));
    } else {
        std::wstring note;
        for (int i = 0; i < 12; i++)   // doppelte Belegung: beim anderen Knopf entfernen und Bescheid sagen
            for (int c = 0; c < 2; c++)
                if (g_kv[i][c] == vk && !(i == row && c == col)) {
                    g_kv[i][c] = 0;
                    note = vk_name(vk) + T(L" war bei „", L" was on “") + key_label(i) + T(L"“ belegt, dort entfernt.", L"”, removed there.");
                }
        g_kv[row][col] = vk;
        key_status(note);
    }
    key_refresh();
    return true;
}

void show_key_page(bool on) {
    show_set_controls(!on);
    for (HWND h : g_key_ctl) ShowWindow(h, on ? SW_SHOW : SW_HIDE);
    g_capture_row = -1;
    if (on) {
        auto m = read_kv(settings_path());
        key_load(m);
        key_status(L"");
        key_refresh();
    }
}

// Tab Modding: nur ein Hinweis, kein Inhalt
void modding_notice() {
    notice(g_wnd, L"Modding", T(L"IN ARBEIT", L"IN PROGRESS"),
           T(L"Dieses Feature ist noch in Arbeit.\n\nGeplant sind Charting sowie der Export von Modellen und Texturen mit "
             L"Unterstützung für MMD und Blender.\n\nDas ist eine Absicht, kein festes Versprechen.",
             L"This feature is still in progress.\n\nPlanned are charting and exporting models and textures with "
             L"support for MMD and Blender.\n\nThis is a plan, not a firm promise."),
           nullptr);
}

// Wireframe angehakt: Warnung, bis "Nicht mehr anzeigen" gewählt wurde
void wire_notice() {
    if (g_state[L"wire_notice_hide"] == L"1") return;
    const wchar_t* text = T(L"Im Wireframe-Modus werden die 3D-Modelle nur als Gitterlinien gezeichnet und sind dadurch "
                            L"durchsichtig.\n\nDabei ist auch Mikus Unterwäsche sichtbar.\n\n"
                            L"Menüs, Schrift, Bilder und Noten bleiben normal, das Spiel bleibt spielbar. Nur mit Direct3D 11.",
                            L"In wireframe mode the 3D models are drawn as grid lines only, so they are see-through.\n\n"
                            L"This also makes Miku's underwear visible.\n\n"
                            L"Menus, text, pictures and notes stay normal, the game stays playable. Direct3D 11 only.");
    const bool hide = notice(g_wnd, T(L"Achtung", L"Attention"), T(L"ACHTUNG", L"WARNING"), text, T(L"Nicht mehr anzeigen", L"Don't show again"));
    if (hide) { g_state[L"wire_notice_hide"] = L"1"; save_state(); }
}

// ---------------------------------------------------------------- Updater (T87)
// prüft beim Start + alle 6 h die Releases in UPDATE_REPO; neuere Version = Box nur mit "Update installieren"
// Dateien (make_setup.py): DIVA-Update-<version>.zip + .sha256
// Ablauf: work\update, SHA-256, tar.exe, update.cmd ersetzt bin\ src\ (tools\ falls im Paket) + Exe, startet --updated
// danach Neubau der Spiele (built_<spiel> != Version); games\ saves\ config\ bleiben unberührt
struct SemVer { int v[3] = {}; std::string pre; bool ok = false; };

SemVer parse_ver(std::string s) {
    SemVer r;
    if (!s.empty() && (s[0] == 'v' || s[0] == 'V')) s.erase(0, 1);
    if (const size_t plus = s.find('+'); plus != std::string::npos) s.resize(plus);   // Build-Metadaten egal
    if (const size_t dash = s.find('-'); dash != std::string::npos) { r.pre = s.substr(dash + 1); s.resize(dash); }
    r.ok = sscanf(s.c_str(), "%d.%d.%d", &r.v[0], &r.v[1], &r.v[2]) == 3;
    // alpha.1 == alpha1
    std::string p;
    for (char c : r.pre) if (c != '.' && c != '-') p += (char)tolower((unsigned char)c);
    r.pre = p;
    return r;
}

// Vorabversionen: alpha2 < alpha10 < beta1; ohne Vorabversion ist neuer
int cmp_ver(const SemVer& a, const SemVer& b) {
    for (int i = 0; i < 3; i++) if (a.v[i] != b.v[i]) return a.v[i] < b.v[i] ? -1 : 1;
    if (a.pre.empty() || b.pre.empty()) return a.pre.empty() == b.pre.empty() ? 0 : a.pre.empty() ? 1 : -1;
    size_t i = 0, j = 0;
    while (i < a.pre.size() && j < b.pre.size()) {
        if (isdigit((unsigned char)a.pre[i]) && isdigit((unsigned char)b.pre[j])) {
            size_t i2 = i, j2 = j;
            while (i2 < a.pre.size() && isdigit((unsigned char)a.pre[i2])) i2++;
            while (j2 < b.pre.size() && isdigit((unsigned char)b.pre[j2])) j2++;
            const unsigned long long x = std::stoull(a.pre.substr(i, std::min<size_t>(i2 - i, 18)));
            const unsigned long long y = std::stoull(b.pre.substr(j, std::min<size_t>(j2 - j, 18)));
            if (x != y) return x < y ? -1 : 1;
            i = i2;
            j = j2;
        } else {
            if (a.pre[i] != b.pre[j]) return a.pre[i] < b.pre[j] ? -1 : 1;
            i++;
            j++;
        }
    }
    return i < a.pre.size() ? 1 : j < b.pre.size() ? -1 : 0;
}

// HTTPS-GET (WinHTTP); mit file: in die Datei, sonst Text in body
bool http_get(const std::wstring& url, std::string* body, const fs::path* file, DWORD timeout_ms, bool github_api) {
    URL_COMPONENTS uc = {sizeof uc};
    wchar_t host[256], path[2048], extra[2048];
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 2048;
    uc.lpszExtraInfo = extra;
    uc.dwExtraInfoLength = 2048;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) return false;
    const std::wstring hostname(host, uc.dwHostNameLength), object = std::wstring(path, uc.dwUrlPathLength) + std::wstring(extra, uc.dwExtraInfoLength);
    bool ok = false;
    HINTERNET ses = WinHttpOpen(L"DIVA-PSP-Recomp-Updater", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) ses = WinHttpOpen(L"DIVA-PSP-Recomp-Updater", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET con = ses ? WinHttpConnect(ses, hostname.c_str(), uc.nPort, 0) : nullptr;
    HINTERNET req = con ? WinHttpOpenRequest(con, L"GET", object.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                             uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
                        : nullptr;
    if (req) {
        WinHttpSetTimeouts(ses, (int)timeout_ms, (int)timeout_ms, (int)timeout_ms, (int)timeout_ms);
        if (github_api)
            WinHttpAddRequestHeaders(req, L"Accept: application/vnd.github+json\r\nX-GitHub-Api-Version: 2022-11-28", (DWORD)-1L, WINHTTP_ADDREQ_FLAG_ADD);
        DWORD status = 0, len = sizeof status;
        if (WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(req, nullptr) &&
            WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &len,
                                WINHTTP_NO_HEADER_INDEX) &&
            status == 200) {
            unsigned long long total = 0, got = 0;
            wchar_t cl[32] = {};
            DWORD cll = sizeof cl;
            if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX, cl, &cll, WINHTTP_NO_HEADER_INDEX))
                total = _wcstoui64(cl, nullptr, 10);
            std::ofstream out;
            if (file) out.open(*file, std::ios::binary);
            std::vector<char> buf(1 << 16);
            int last_pct = -1;
            ok = !file || (bool)out;
            for (DWORD n = 0; ok && WinHttpReadData(req, buf.data(), (DWORD)buf.size(), &n) && n;) {
                if (file) out.write(buf.data(), n);
                else body->append(buf.data(), n);
                got += n;
                if (file && total) {
                    const int pct = (int)(got * 100 / total);
                    if (pct != last_pct) {
                        last_pct = pct;
                        post_status(T(L"Update wird geladen … ", L"Downloading update … ") + std::to_wstring(pct) + L" %");
                    }
                }
            }
            if (file) { out.close(); ok = ok && (bool)out; }
            ok = ok && (!total || got == total);
        }
    }
    if (req) WinHttpCloseHandle(req);
    if (con) WinHttpCloseHandle(con);
    if (ses) WinHttpCloseHandle(ses);
    return ok;
}

// "key":"wert" ab Stelle p; reicht für die GitHub-Releaseliste
std::string json_value(const std::string& j, size_t from, const char* key, size_t* at = nullptr) {
    const std::string k = std::string("\"") + key + "\"";
    size_t p = j.find(k, from);
    if (p == std::string::npos) return {};
    if (at) *at = p;
    p += k.size();
    while (p < j.size() && (j[p] == ' ' || j[p] == ':' || j[p] == '\n' || j[p] == '\r' || j[p] == '\t')) p++;
    if (p >= j.size()) return {};
    if (j[p] != '"') {   // true/false/Zahl
        size_t e = p;
        while (e < j.size() && j[e] != ',' && j[e] != '}' && j[e] != ']') e++;
        return j.substr(p, e - p);
    }
    std::string v;
    for (p++; p < j.size() && j[p] != '"'; p++) {
        if (j[p] == '\\' && p + 1 < j.size()) p++;   // \/ \" \\ (kein \u in Tags/URLs)
        v += j[p];
    }
    return v;
}

struct UpdateInfo { std::string tag, zip_url, sha_url; };
std::atomic<bool> g_update_checking{false}, g_update_shown{false};
UpdateInfo* g_update_pending = nullptr;   // erst nach dem Bau zeigen

// neuere Version mit beiden Update-Dateien suchen
bool find_update(UpdateInfo& out) {
    std::string j;
    // DIVA_UPDATE_API nur für Tests (lokaler Server)
    wchar_t api[256] = L"https://api.github.com";
    if (const DWORD n = GetEnvironmentVariableW(L"DIVA_UPDATE_API", api, 256); n == 0 || n >= 256) wcscpy_s(api, L"https://api.github.com");
    if (!http_get(std::wstring(api) + L"/repos/" + UPDATE_REPO + L"/releases?per_page=30", &j, nullptr, 4000, true)) return false;
    SemVer best = parse_ver(u8(VERSION));
    bool found = false;
    size_t pos = 0;
    while (true) {
        size_t at = 0;
        const std::string tag = json_value(j, pos, "tag_name", &at);
        if (tag.empty()) break;
        size_t next = j.find("\"tag_name\"", at + 10);
        const std::string seg = j.substr(at, next == std::string::npos ? std::string::npos : next - at);
        pos = at + 10;
        if (json_value(seg, 0, "draft") == "true") continue;
        const SemVer v = parse_ver(tag);
        if (!v.ok || cmp_ver(v, best) <= 0) continue;
        std::string zip, sha;
        for (size_t a = 0;;) {
            size_t where = 0;
            const std::string u = json_value(seg, a, "browser_download_url", &where);
            if (u.empty()) break;
            a = where + 20;
            const std::string f = u.substr(u.rfind('/') + 1);
            auto ends = [&](const char* e) { const size_t n = strlen(e); return f.size() >= n && f.compare(f.size() - n, n, e) == 0; };
            if (f.rfind("DIVA-Update-", 0) != 0) continue;
            if (ends(".zip.sha256")) sha = u;
            else if (ends(".zip")) zip = u;
        }
        if (zip.empty() || sha.empty()) continue;
        best = v;
        out = {tag, zip, sha};
        found = true;
    }
    return found;
}

void update_check_async() {
    if (!*UPDATE_REPO || g_update_shown || g_update_checking.exchange(true)) return;
    std::thread([] {
        auto* u = new UpdateInfo;
        if (find_update(*u)) PostMessageW(g_wnd, WM_UPDATE_FOUND, 0, (LPARAM)u);
        else delete u;
        g_update_checking = false;
    }).detach();
}

std::string sha256_file(const fs::path& p) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE h = nullptr;
    std::string hex;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return hex;
    if (BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0) == 0) {
        std::ifstream f(p, std::ios::binary);
        std::vector<char> b(1 << 20);
        while (f) {
            f.read(b.data(), (std::streamsize)b.size());
            if (f.gcount() > 0) BCryptHashData(h, (PUCHAR)b.data(), (ULONG)f.gcount(), 0);
        }
        unsigned char d[32];
        if (BCryptFinishHash(h, d, 32, 0) == 0)
            for (unsigned char c : d) { char x[3]; snprintf(x, 3, "%02x", c); hex += x; }
        BCryptDestroyHash(h);
    }
    BCryptCloseAlgorithmProvider(alg, 0);
    return hex;
}

fs::path update_dir() { return L.data / L"work" / L"update"; }

// laden, prüfen, entpacken, update.cmd schreiben (Thread); leer = bereit
std::wstring prepare_update(const UpdateInfo& u) {
    std::error_code ec;
    const fs::path dir = update_dir();
    fs::remove_all(dir, ec);
    fs::create_directories(dir / L"new", ec);
    const fs::path zip = dir / L"update.zip";
    std::string sha;
    if (!http_get(fs::path(std::u8string(u.sha_url.begin(), u.sha_url.end())).wstring(), &sha, nullptr, 15000, false) ||
        !http_get(fs::path(std::u8string(u.zip_url.begin(), u.zip_url.end())).wstring(), nullptr, &zip, 30000, false))
        return T(L"Download fehlgeschlagen.", L"Download failed.");
    post_status(T(L"Update wird geprüft …", L"Checking update …"));
    sha = sha.substr(0, std::min<size_t>(sha.find_first_of(" \t\r\n"), 64));
    for (char& c : sha) c = (char)tolower((unsigned char)c);
    if (sha.size() != 64 || sha != sha256_file(zip)) return T(L"Die Prüfsumme stimmt nicht (Download beschädigt).", L"Checksum mismatch (download damaged).");
    post_status(T(L"Update wird entpackt …", L"Unpacking update …"));
    if (run_hidden(q(tar_exe()) + L" -x -f update.zip -C new", dir, 600000) != 0 || !fs::exists(dir / L"new" / L"DIVA Launcher.exe", ec))
        return T(L"Das Update konnte nicht entpackt werden.", L"The update could not be unpacked.");
    fs::remove(zip, ec);
    // Skript nur ASCII, Pfade über %LOCALAPPDATA%; Tools mit vollem System32-Pfad (sonst evtl. find aus Git)
    std::ofstream c(dir / L"update.cmd", std::ios::binary);
    c << "@echo off\r\n"
         "rem DIVA PSP Recomp: Update einspielen (geschrieben vom Launcher, T87)\r\n"
         "set \"DIVA_DIR=%LOCALAPPDATA%\\DIVA PSP Recomp\"\r\n"
         "set \"DIVA_NEW=%DIVA_DIR%\\work\\update\\new\"\r\n"
         "set \"DIVA_LOG=%DIVA_DIR%\\work\\update-log.txt\"\r\n"
         "set \"SYS=%SystemRoot%\\System32\"\r\n"
         "echo Update auf " << u.tag << " > \"%DIVA_LOG%\"\r\n"
         "set /a DIVA_WAIT=0\r\n"
         ":wait\r\n"
         "\"%SYS%\\tasklist.exe\" /FI \"PID eq " << GetCurrentProcessId() << "\" /NH 2>nul | \"%SYS%\\find.exe\" /I \".exe\" >nul || goto go\r\n"
         "set /a DIVA_WAIT+=1\r\n"
         "if %DIVA_WAIT% geq 60 goto go\r\n"
         "\"%SYS%\\ping.exe\" -n 2 127.0.0.1 >nul\r\n"
         "goto wait\r\n"
         ":go\r\n"
         "\"%SYS%\\robocopy.exe\" \"%DIVA_NEW%\\bin\" \"%DIVA_DIR%\\bin\" /MIR /R:10 /W:1 /NP /LOG+:\"%DIVA_LOG%\" >nul\r\n"
         "\"%SYS%\\robocopy.exe\" \"%DIVA_NEW%\\src\" \"%DIVA_DIR%\\src\" /MIR /R:10 /W:1 /NP /NFL /LOG+:\"%DIVA_LOG%\" >nul\r\n"
         "if exist \"%DIVA_NEW%\\tools\" \"%SYS%\\robocopy.exe\" \"%DIVA_NEW%\\tools\" \"%DIVA_DIR%\\tools\" /MIR /R:10 /W:1 /NP /NFL /LOG+:\"%DIVA_LOG%\" >nul\r\n"
         "set /a DIVA_TRY=0\r\n"
         ":exe\r\n"
         "copy /y \"%DIVA_NEW%\\DIVA Launcher.exe\" \"%DIVA_DIR%\\DIVA Launcher.exe\" >>\"%DIVA_LOG%\" 2>&1 && goto start\r\n"
         "set /a DIVA_TRY+=1\r\n"
         "if %DIVA_TRY% geq 20 goto start\r\n"
         "\"%SYS%\\ping.exe\" -n 2 127.0.0.1 >nul\r\n"
         "goto exe\r\n"
         ":start\r\n"
         "echo fertig >> \"%DIVA_LOG%\"\r\n"
         "start \"\" \"%DIVA_DIR%\\DIVA Launcher.exe\" --updated\r\n";
    c.close();
    if (!c) return T(L"Das Update-Skript konnte nicht geschrieben werden.", L"The update script could not be written.");
    return {};
}

// Pflicht-Box: nur ein Knopf, kein X, kein Esc
void update_dialog(const std::wstring& text) {
    ui::Dialog d;
    d.title = L"DIVA PSP Recomp";
    d.head = T(L"Update verfügbar", L"Update available");
    d.text = text;
    d.buttons[0] = T(L"Update installieren", L"Install update");
    d.ids[0] = IDOK;
    d.cancel = -1;
    ui::show(dlg_owner(), d);
}

void show_update_box(UpdateInfo* u) {
    std::unique_ptr<UpdateInfo> own(u);
    if (g_update_shown.exchange(true)) return;
    const std::wstring tag = fs::path(std::u8string(u->tag.begin(), u->tag.end())).wstring();
    if (!is_installed()) {   // Entwickler-Build: nur Hinweis
        SetWindowTextW(g_status, (T(L"Neue Version im Release-Repo: ", L"New version in the release repo: ") + tag +
                                  T(L" (Entwickler-Build: kein automatisches Update)", L" (developer build: no automatic update)")).c_str());
        return;
    }
    const std::wstring text = T(L"Neue Version: ", L"New version: ") + tag + T(L" (installiert: ", L" (installed: ") + VERSION + L")\n\n" +
                              T(L"Das Update dauert meist nur ein paar Minuten. Danach wird das Spiel neu gebaut. "
                                L"Deine Spielstände und Einstellungen bleiben erhalten.",
                                L"The update usually takes only a few minutes. Afterwards the game is rebuilt. "
                                L"Your save data and settings are kept.");
    update_dialog(text);
    // Launcher gesperrt, Fortschritt in der Statuszeile
    g_busy = true;
    refresh_tiles();
    show_page(false);
    SendMessageW(g_progress, PBM_SETMARQUEE, TRUE, 30);
    ShowWindow(g_progress, SW_SHOW);
    g_state[L"update_target"] = tag;
    save_state();
    std::thread([info = *u] {
        const std::wstring err = prepare_update(info);
        PostMessageW(g_wnd, WM_UPDATE_DONE, 0, (LPARAM) new std::wstring(err));
    }).detach();
}

// F12 + F1 zusammen, während die Neubau-Meldung offen ist: Meldung schließen, Neubau überspringen.
// Timer am Hauptfenster (läuft auch in der Schleife des Dialogs), prüft die echten Tasten ohne Fokus.
bool g_skip_rebuild = false;
void CALLBACK skip_rebuild_timer(HWND, UINT, UINT_PTR, DWORD) {
    static const bool test = GetEnvironmentVariableW(L"DIVA_TEST_SKIP_REBUILD", nullptr, 0) > 0;
    if (g_skip_rebuild || !(test || ((GetAsyncKeyState(VK_F12) & 0x8000) && (GetAsyncKeyState(VK_F1) & 0x8000)))) return;
    g_skip_rebuild = true;
    EnumThreadWindows(GetCurrentThreadId(), [](HWND h, LPARAM) -> BOOL {
        wchar_t c[32];
        GetClassNameW(h, c, 32);
        if (IsWindowVisible(h) && (wcscmp(c, L"DivaDialog") == 0 || wcscmp(c, L"#32770") == 0)) PostMessageW(h, WM_COMMAND, IDOK, 0);
        return TRUE;
    }, 0);
}

// Spiele mit anderer Bau-Version neu bauen (gemerkte ISO)
void rebuild_outdated() {
    if (g_busy) return;
    std::error_code ec;
    for (int i = 0; i < 3; i++) {
        if (!GAMES[i].supported || !game_ready(i) || g_state[std::wstring(L"built_") + GAMES[i].key] == VERSION) continue;
        const std::wstring iso = game_iso(i);
        g_skip_rebuild = false;
        constexpr UINT_PTR SKIP_TIMER = 0x5D1;
        const UINT_PTR tm = SetTimer(g_wnd, SKIP_TIMER, 50, skip_rebuild_timer);
        msg(std::wstring(GAMES[i].title) + T(L" wurde mit einer älteren Version gebaut und wird jetzt neu gebaut (dauert ein paar Minuten).",
                                             L" was built with an older version and is rebuilt now (takes a few minutes)."),
            L"DIVA PSP Recomp", IDI_WARNING_);
        if (tm) KillTimer(g_wnd, SKIP_TIMER);
        if (g_skip_rebuild) {   // F12 + F1: nicht neu bauen, nächstes Spiel
            g_state[std::wstring(L"built_") + GAMES[i].key] = VERSION;
            save_state();
            SetWindowTextW(g_status, (std::wstring(GAMES[i].title) + T(L": Neubau übersprungen (F12 + F1).", L": rebuild skipped (F12 + F1).")).c_str());
            continue;
        }
        if (!iso.empty() && fs::exists(iso, ec)) start_build(i, iso);
        else {
            msg(T(L"Die ISO wurde verschoben oder gelöscht. Bitte wähle sie neu aus.", L"The ISO was moved or deleted. Please select it again."),
                L"DIVA PSP Recomp", IDI_ERROR_);
            pick_iso();
        }
        return;   // eins nach dem anderen (WM_BUILD_DONE)
    }
}

// ---------------------------------------------------------------- Warnung zum Bastler-Schalter
// Bestätigen erst nach Eintippen von RISIKO / RISK, Knopf dann rot
struct RiskDlg { HWND edit, ok; bool armed, yes, done; HFONT head; HBRUSH edit_bg; };
RiskDlg g_risk;

LRESULT CALLBACK risk_proc(HWND w, UINT um, WPARAM wp, LPARAM lp) {
    RiskDlg& d = g_risk;
    switch (um) {
    case WM_COMMAND:
        if (LOWORD(wp) == 3 && HIWORD(wp) == EN_CHANGE) {
            wchar_t b[32] = {};
            GetWindowTextW(d.edit, b, 32);
            d.armed = _wcsicmp(b, T(L"RISIKO", L"RISK")) == 0;
            EnableWindow(d.ok, d.armed);
            InvalidateRect(d.ok, nullptr, TRUE);
        } else if (LOWORD(wp) == IDOK && d.armed) { d.yes = true; DestroyWindow(w); }
        else if (LOWORD(wp) == IDCANCEL) DestroyWindow(w);
        return 0;
    case WM_DRAWITEM: {   // grau, bis das Wort stimmt, dann rot
        auto* di = (DRAWITEMSTRUCT*)lp;
        if (di->CtlID != IDOK) { ui::draw_button(di, g_font); return TRUE; }   // Abbrechen: eckiger Knopf wie überall
        const bool down = di->itemState & ODS_SELECTED;
        const COLORREF bg = !d.armed ? (g_dark ? RGB(70, 70, 70) : RGB(204, 204, 204)) : down ? RGB(150, 25, 15) : RGB(196, 43, 28);
        HBRUSH br = CreateSolidBrush(bg);
        FillRect(di->hDC, &di->rcItem, br);
        DeleteObject(br);
        SetBkMode(di->hDC, TRANSPARENT);
        SetTextColor(di->hDC, d.armed ? RGB(255, 255, 255) : RGB(130, 130, 130));
        SelectObject(di->hDC, g_font);
        wchar_t t[64];
        GetWindowTextW(di->hwndItem, t, 64);
        DrawTextW(di->hDC, t, -1, &di->rcItem, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        if (d.armed && (di->itemState & ODS_FOCUS)) { RECT f = di->rcItem; InflateRect(&f, -3, -3); DrawFocusRect(di->hDC, &f); }
        return TRUE;
    }
    case WM_CTLCOLOREDIT:
        SetTextColor((HDC)wp, g_fg);
        SetBkColor((HDC)wp, g_dark ? RGB(45, 45, 45) : RGB(255, 255, 255));
        return (LRESULT)d.edit_bg;
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
        SetBkMode((HDC)wp, TRANSPARENT);
        SetTextColor((HDC)wp, g_fg);
        return (LRESULT)g_bg_brush;
    case WM_ERASEBKGND: {
        RECT rc;
        GetClientRect(w, &rc);
        FillRect((HDC)wp, &rc, g_bg_brush);
        return 1;
    }
    case WM_CLOSE: DestroyWindow(w); return 0;
    case WM_DESTROY: d.done = true; return 0;
    }
    return DefWindowProcW(w, um, wp, lp);
}

bool risk_dialog() {
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc = {};
        wc.lpfnWndProc = risk_proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"DivaRisk";
        RegisterClassW(&wc);
        reg = true;
    }
    RiskDlg& d = g_risk;
    d = {};
    d.head = CreateFontW(-22, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    d.edit_bg = CreateSolidBrush(g_dark ? RGB(45, 45, 45) : RGB(255, 255, 255));
    const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    RECT r = {0, 0, 580, 350};
    AdjustWindowRect(&r, style, FALSE);
    RECT o;
    GetWindowRect(g_wnd, &o);
    const int ww = r.right - r.left, wh = r.bottom - r.top;
    HWND w = CreateWindowExW(WS_EX_DLGMODALFRAME, L"DivaRisk", T(L"Achtung", L"Attention"), style, (o.left + o.right - ww) / 2,
                             (o.top + o.bottom - wh) / 2, ww, wh, g_wnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    const BOOL dark = g_dark;
    DwmSetWindowAttribute(w, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
    auto ctl = [&](const wchar_t* cls, const wchar_t* text, DWORD st, int x, int y, int cw, int ch, int id, HFONT f) {
        HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | ui::square_style(cls, st), x, y, cw, ch, w, (HMENU)(INT_PTR)id,
                                 GetModuleHandleW(nullptr), nullptr);
        SendMessageW(c, WM_SETFONT, (WPARAM)f, TRUE);
        return ui::square(c, st);
    };
    HWND icon = ctl(L"STATIC", L"", SS_ICON, 20, 22, 32, 32, 0, g_font);
    SendMessageW(icon, STM_SETICON, (WPARAM)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_WARNING_), IMAGE_ICON, 32, 32, 0), 0);
    ctl(L"STATIC", T(L"AUF EIGENES RISIKO", L"AT YOUR OWN RISK"), 0, 68, 22, 490, 32, 0, d.head);
    ctl(L"STATIC", ui::wrap_text(g_font, T(L"Damit baut der Launcher auch eine Fassung des Spiels, die er nicht kennt (andere Version, Region oder "
                     L"anderer Patch). Das ist nur für Bastler gedacht.\n\n"
                     L"Mögliche Folgen: Das Spiel stürzt ab, verhält sich falsch oder beschädigt deine Spielstände. "
                     L"Bitte melde Fehler nur mit einer unterstützten Fassung.\n\n"
                     L"Sichere vorher deine Spielstände. Zum Einschalten tippe RISIKO ein:",
                     L"With this, the launcher also builds a version of the game it doesn't know (a different version, region "
                     L"or patch). This is only meant for tinkerers.\n\n"
                     L"What can happen: the game crashes, behaves wrongly or damages your save data. "
                     L"Please only report bugs with a supported version.\n\n"
                     L"Back up your save data first. To turn it on, type RISK:"), 484).c_str(),
        SS_NOPREFIX, 68, 62, 490, 176, 0, g_font);
    d.edit = ctl(L"EDIT", L"", WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL, 68, 244, 220, 28, 3, g_font);
    d.ok = ctl(L"BUTTON", T(L"Ja, auf eigenes Risiko", L"Yes, at my own risk"), BS_OWNERDRAW | WS_TABSTOP | WS_DISABLED, 68, 296, 220, 36, IDOK, g_font);
    ctl(L"BUTTON", T(L"Abbrechen", L"Cancel"), WS_TABSTOP, 438, 296, 120, 36, IDCANCEL, g_font);
    if (g_dark) SetWindowTheme(d.edit, L"DarkMode_CFD", nullptr);
    EnableWindow(g_wnd, FALSE);
    ShowWindow(w, SW_SHOW);
    SetFocus(d.edit);
    MSG m;
    while (!d.done) {
        if (GetMessageW(&m, nullptr, 0, 0) <= 0) { PostQuitMessage((int)m.wParam); break; }
        if (!IsDialogMessageW(w, &m)) { TranslateMessage(&m); DispatchMessageW(&m); }
    }
    EnableWindow(g_wnd, TRUE);
    SetForegroundWindow(g_wnd);
    DeleteObject(d.head);
    DeleteObject(d.edit_bg);
    return d.yes;
}

// ---------------------------------------------------------------- Aufbau
HWND mk(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id, HFONT font, std::vector<HWND>* page) {
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | ui::square_style(cls, style), x, y, w, h, g_wnd, (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr),
                             nullptr);
    SendMessageW(c, WM_SETFONT, (WPARAM)font, TRUE);
    if (page) page->push_back(c);
    return ui::square(c, style);   // Knöpfe und Klapplisten eckig
}

HWND mk_combo(const wchar_t* label, int y, const wchar_t* const* items, int n, int id, std::vector<HWND>* page) {
    mk(L"STATIC", label, SS_NOTIFY, 40, y + 4, 200, 24, 0, g_font, page);   // SS_NOTIFY: Tooltip auch über dem Text
    HWND cb = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, 250, y, 420, 300, id, g_font, page);
    for (int i = 0; i < n; i++) SendMessageW(cb, CB_ADDSTRING, 0, (LPARAM)items[i]);
    return cb;
}

enum { ID_TILE = 100, ID_SETTINGS = 200, ID_SAVES, ID_REPORT, ID_ABOUT, ID_SAVE, ID_BACK, ID_XBRZ,
       ID_UNINST_GAME, ID_DEL_SAVES, ID_UNINST_ALL, ID_THEME, ID_XBRZ_LABEL, ID_LANG, ID_LAT, ID_LAT_LABEL, ID_LAT_RESET, ID_UNKNOWN, ID_UNKNOWN_LABEL,
       ID_RENDERER, ID_SCALE, ID_FPS, ID_WIDE, ID_EXCL, ID_EXCL_LABEL, ID_FULL, ID_FULL_LABEL,
       ID_WIRE, ID_WIRE_LABEL, ID_MOUSE, ID_MOUSE_LABEL, ID_KEYS, ID_KEY_SAVE, ID_KEY_BACK, ID_KEY_RESET, ID_OPEN_DIR, ID_HINTS, ID_SURVIVAL, ID_SURVIVAL_LABEL, ID_TAB_A = 850, ID_KEY_A = 1000, ID_PAD_A = 1100 };

// Kacheln 1st, 2nd, Extend nebeneinander (2nd und Extend gesperrt: in Arbeit)
inline int tile_x(int i) { return 30 + i * 240; }

// Steuerelemente anlegen (auch nach Sprachwechsel, vorher destroy_ui)
void build_ui() {
    if (!g_font) {
        g_font = CreateFontW(-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        g_font_big = CreateFontW(-28, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        g_font_tile = CreateFontW(-19, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        g_font_icon = CreateFontW(-14, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe MDL2 Assets");
        g_font_bold = CreateFontW(-16, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    }
    const std::wstring title = L"DIVA PSP Recomp " + std::wstring(VERSION);
    g_title = mk(L"STATIC", title.c_str(), WS_VISIBLE, 30, 20, 700, 40, 0, g_font_big, nullptr);
    for (int i = 0; i < 3; i++) {
        const int x = tile_x(i);
        mk(L"BUTTON", L"", BS_GROUPBOX | WS_VISIBLE, x, 74, 220, 236, 0, g_font, &g_main_ctl);
        g_tile_name[i] = mk(L"STATIC", GAMES[i].title, WS_VISIBLE | SS_CENTER, x + 10, 170, 200, 28, 0, g_font_tile, &g_main_ctl);
        if (GAMES[i].supported) g_tile_state[i] = mk(L"STATIC", L"", WS_VISIBLE | SS_CENTER, x + 10, 204, 200, 24, 0, g_font, &g_main_ctl);
        else g_tile_state[i] = mk(L"STATIC", L"", WS_VISIBLE | SS_LEFT, x + 78, 204, 132, 24, 0, g_font, &g_main_ctl);   // Warnsymbol
        g_tile_btn[i] = mk(L"BUTTON", L"", WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, x + 25, 250, 170, 44, ID_TILE + i, g_font_tile, &g_main_ctl);
    }
    g_status = mk(L"STATIC", T(L"Tipp: ISO-Datei einfach ins Fenster ziehen.", L"Tip: just drag the ISO file into this window."), WS_VISIBLE,
                  70, 326, 660, 44, 0, g_font, &g_main_ctl);
    g_progress = CreateWindowExW(0, PROGRESS_CLASSW, L"", WS_CHILD | PBS_MARQUEE, 30, 400, 700, 14, g_wnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    g_btn_settings = mk(L"BUTTON", T(L"Einstellungen", L"Settings"), WS_VISIBLE | WS_TABSTOP, 30, 444, 140, 36, ID_SETTINGS, g_font, &g_main_ctl);
    g_btn_about = mk(L"BUTTON", T(L"Über", L"About"), WS_VISIBLE | WS_TABSTOP, 180, 444, 140, 36, ID_ABOUT, g_font, &g_main_ctl);
    g_btn_report = mk(L"BUTTON", T(L"Fehler melden", L"Report a bug"), WS_VISIBLE | WS_TABSTOP, 590, 444, 140, 36, ID_REPORT, g_font, &g_main_ctl);

    // Seite Einstellungen: Tabs (Grafik, Steuerung, Launcher, Deinstallieren, Modding), darunter Speichern/Zurück.
    // g_set_ctl = immer sichtbar auf der Seite, g_tab_ctl[i] = nur im Tab i (show_set_controls).
    {
        const wchar_t* names[SET_TABS] = {T(L"Grafik", L"Graphics"), T(L"Steuerung", L"Controls"), L"Launcher", T(L"Deinstallieren", L"Uninstall"), L"Modding"};
        for (int i = 0; i < SET_TABS; i++)
            g_tab_btn[i] = mk(L"BUTTON", names[i], WS_TABSTOP | BS_OWNERDRAW, 30 + i * 116, 72, 116, 34, ID_TAB_A + i, g_font, &g_set_ctl);
    }
    // --- Tab Grafik
    std::vector<HWND>* const tg = &g_tab_ctl[0];
    const wchar_t* renderers[] = {T(L"CPU (Software)", L"CPU (software)"), T(L"Direct3D 11 (Grafikkarte)", L"Direct3D 11 (graphics card)"),
                                  T(L"Direct3D 11 WARP (ohne Grafikkarte)", L"Direct3D 11 WARP (no graphics card)")};
    g_cb_renderer = mk_combo(L"Renderer", 130, renderers, 3, ID_RENDERER, tg);
    const wchar_t* scales[] = {L"1×  480×272 (Original)", L"2×  960×544", L"3×  1440×816", L"4×  1920×1088 (1080p)", L"6×  2880×1632 (1440p)",
                               L"8×  3840×2176 (4K)"};
    g_cb_scale = mk_combo(T(L"Auflösung (intern)", L"Resolution (internal)"), 166, scales, 6, ID_SCALE, tg);
    const wchar_t* fps_names[] = {L"30 (Original)", L"60", L"120", L"240"};
    g_cb_fps = mk_combo(T(L"Bilder pro Sekunde", L"Frames per second"), 202, fps_names, 4, ID_FPS, tg);
    SetWindowPos(g_cb_fps, nullptr, 0, 0, 150, 300, SWP_NOMOVE | SWP_NOZORDER);
    // Breitbild rechts daneben: mehr 3D-Szene sichtbar, 2D bleibt unverzerrt (nur Direct3D 11)
    mk(L"STATIC", T(L"Breitbild", L"Widescreen"), SS_NOTIFY, 420, 206, 100, 24, 0, g_font, tg);
    g_cb_wide = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, 520, 202, 150, 300, ID_WIDE, g_font, tg);
    {
        const wchar_t* wide_names[] = {T(L"Aus (Original)", L"Off (original)"), L"16:9", L"21:9", L"32:9"};
        for (const wchar_t* t : wide_names) SendMessageW(g_cb_wide, CB_ADDSTRING, 0, (LPARAM)t);
    }
    g_ck_xbrz = mk(L"BUTTON", L"", BS_AUTOCHECKBOX | WS_TABSTOP, 40, 248, 18, 24, ID_XBRZ, g_font, tg);
    mk(L"STATIC", T(L"Texturfilter xBRZ", L"Texture filter xBRZ"), SS_NOTIFY, 62, 250, 186, 24, ID_XBRZ_LABEL, g_font, tg);
    // Fun-Modus: 3D als Gitterlinien (nur Direct3D 11), Warnung beim Anhaken
    g_ck_wire = mk(L"BUTTON", L"", BS_AUTOCHECKBOX | WS_TABSTOP, 40, 284, 18, 24, ID_WIRE, g_font, tg);
    mk(L"STATIC", L"Wireframe", SS_NOTIFY, 62, 286, 186, 24, ID_WIRE_LABEL, g_font, tg);

    // --- Tab Steuerung
    std::vector<HWND>* const tp = &g_tab_ctl[1];
    g_ck_full = mk(L"BUTTON", L"", BS_AUTOCHECKBOX | WS_TABSTOP, 40, 130, 18, 24, ID_FULL, g_font, tp);
    mk(L"STATIC", T(L"Im Vollbild starten", L"Start in fullscreen"), SS_NOTIFY, 62, 132, 600, 24, ID_FULL_LABEL, g_font, tp);
    // Maus: Linksklick = Kreis, Rechtsklick = Kreuz, Mausrad = Pfeil hoch/runter
    g_ck_mouse = mk(L"BUTTON", L"", BS_AUTOCHECKBOX | WS_TABSTOP, 40, 166, 18, 24, ID_MOUSE, g_font, tp);
    mk(L"STATIC", T(L"Maus im Spiel (Links = Kreis, Rechts = Kreuz, Rad = hoch/runter)", L"Mouse in game (left = circle, right = cross, wheel = up/down)"),
       SS_NOTIFY, 62, 168, 660, 24, ID_MOUSE_LABEL, g_font, tp);
    g_ck_excl = mk(L"BUTTON", L"", BS_AUTOCHECKBOX | WS_TABSTOP, 40, 202, 18, 24, ID_EXCL, g_font, tp);
    mk(L"STATIC", T(L"Exklusiver Ton (andere Programme stumm)", L"Exclusive audio (mutes other apps)"), SS_NOTIFY, 62, 204, 600, 24,
       ID_EXCL_LABEL, g_font, tp);
    // Überlebensmodus (Cheat): Lebensbalken sinkt nicht
    g_ck_survival = mk(L"BUTTON", L"", BS_AUTOCHECKBOX | WS_TABSTOP, 40, 238, 18, 24, ID_SURVIVAL, g_font, tp);
    mk(L"STATIC", T(L"Überlebensmodus (Lebensbalken sinkt nicht)", L"Survival mode (life bar never drops)"), SS_NOTIFY, 62, 240, 600, 24,
       ID_SURVIVAL_LABEL, g_font, tp);
    // Feste Latenz Taste->Bild (Häkchen, 50..500 ms, Standard 50), Knopf setzt auf 50 zurück
    g_ck_latency = mk(L"BUTTON", L"", BS_AUTOCHECKBOX | WS_TABSTOP, 40, 274, 18, 24, ID_LAT, g_font, tp);
    mk(L"STATIC", T(L"Feste Latenz (ms)", L"Fixed latency (ms)"), SS_NOTIFY, 62, 276, 160, 24, ID_LAT_LABEL, g_font, tp);
    g_ed_latency = mk(L"EDIT", L"", WS_BORDER | WS_TABSTOP | ES_NUMBER | ES_CENTER, 226, 271, 64, 26, 0, g_font, tp);
    SendMessageW(g_ed_latency, EM_SETLIMITTEXT, 3, 0);
    SendMessageW(g_ed_latency, EM_SETCUEBANNER, TRUE, (LPARAM)std::to_wstring(LATENCY_DEFAULT).c_str());
    g_btn_lat_reset = mk(L"BUTTON", L"\xE895", WS_TABSTOP | BS_PUSHBUTTON, 296, 271, 28, 26, ID_LAT_RESET, g_font_icon, tp);   // zwei Pfeile im Kreis
    mk(L"BUTTON", T(L"Tastenbelegung …", L"Key bindings …"), WS_TABSTOP, 40, 318, 230, 30, ID_KEYS, g_font, tp);

    // --- Tab Launcher
    std::vector<HWND>* const tl = &g_tab_ctl[2];
    const wchar_t* themes[] = {T(L"Wie Windows", L"Like Windows"), T(L"Hell", L"Light"), T(L"Dunkel", L"Dark")};
    g_cb_theme = mk_combo(T(L"Design (Launcher)", L"Theme (launcher)"), 130, themes, 3, ID_THEME, tl);
    const wchar_t* langs[] = {L"Deutsch", L"English"};
    g_cb_lang = mk_combo(T(L"Sprache", L"Language"), 166, langs, 2, ID_LANG, tl);
    g_ck_unknown = mk(L"BUTTON", L"", BS_CHECKBOX | WS_TABSTOP, 40, 212, 18, 24, ID_UNKNOWN, g_font, tl);
    mk(L"STATIC", T(L"Unbekannte Fassung trotzdem bauen (auf eigenes Risiko)", L"Build an unknown version anyway (at your own risk)"),
       SS_NOTIFY, 62, 214, 660, 24, ID_UNKNOWN_LABEL, g_font, tl);
    mk(L"BUTTON", T(L"Installationsordner öffnen", L"Open install folder"), WS_TABSTOP, 40, 252, 260, 30, ID_OPEN_DIR, g_font, tl);
    g_btn_saves = mk(L"BUTTON", T(L"Spielstand-Ordner öffnen", L"Open save data folder"), WS_TABSTOP, 310, 252, 260, 30, ID_SAVES, g_font, tl);
    mk(L"BUTTON", T(L"Ausgeblendete Hinweise wieder anzeigen", L"Show hidden notices again"), WS_TABSTOP, 40, 292, 530, 30, ID_HINTS, g_font, tl);

    // --- Tab Deinstallieren
    std::vector<HWND>* const tu = &g_tab_ctl[3];
    mk(L"STATIC", T(L"Ein Spiel, deine Spielstände oder alles entfernen. Du wirst vorher noch einmal gefragt.",
                    L"Remove a game, your save data or everything. You will be asked again first."),
       0, 40, 128, 690, 24, 0, g_font, tu);
    g_btn_uninst_game = mk(L"BUTTON", T(L"Spiel deinstallieren …", L"Uninstall game …"), WS_TABSTOP, 40, 168, 220, 30, ID_UNINST_GAME, g_font, tu);
    g_btn_del_saves = mk(L"BUTTON", T(L"Spielstände löschen …", L"Delete save data …"), WS_TABSTOP, 270, 168, 220, 30, ID_DEL_SAVES, g_font, tu);
    g_btn_uninst_all = mk(L"BUTTON", T(L"Alles deinstallieren …", L"Uninstall everything …"), WS_TABSTOP | BS_OWNERDRAW, 500, 168, 220, 30, ID_UNINST_ALL,
                          g_font, tu);

    // --- immer da
    g_btn_save = mk(L"BUTTON", T(L"Speichern", L"Save"), WS_TABSTOP | BS_DEFPUSHBUTTON, 30, 444, 140, 36, ID_SAVE, g_font, &g_set_ctl);
    g_btn_back = mk(L"BUTTON", T(L"Zurück", L"Back"), WS_TABSTOP, 180, 444, 140, 36, ID_BACK, g_font, &g_set_ctl);

    // Seite Tastenbelegung
    mk(L"STATIC", T(L"Tastenbelegung (alle Spiele)", L"Key bindings (all games)"), 0, 30, 70, 600, 30, 0, g_font_tile, &g_key_ctl);
    mk(L"STATIC", T(L"PSP-Knopf", L"PSP button"), 0, 40, 104, 120, 22, 0, g_font, &g_key_ctl);
    mk(L"STATIC", T(L"Taste 1", L"Key 1"), SS_CENTER, 170, 104, 150, 22, 0, g_font, &g_key_ctl);
    mk(L"STATIC", T(L"Taste 2", L"Key 2"), SS_CENTER, 330, 104, 150, 22, 0, g_font, &g_key_ctl);
    mk(L"STATIC", L"Controller", SS_CENTER, 490, 104, 220, 22, 0, g_font, &g_key_ctl);
    {
        const wchar_t* pads_de[13] = {L"Steuerkreuz ↑", L"Steuerkreuz →", L"Steuerkreuz ↓", L"Steuerkreuz ←", L"Rechts (○ / B)", L"Unten (× / A)",
                                      L"Links (□ / X)", L"Oben (△ / Y)", L"Start / Options", L"Select / Back / Share", L"L1 / LB", L"R1 / RB", L"—"};
        const wchar_t* pads_en[13] = {L"D-pad ↑", L"D-pad →", L"D-pad ↓", L"D-pad ←", L"Right (○ / B)", L"Bottom (× / A)",
                                      L"Left (□ / X)", L"Top (△ / Y)", L"Start / Options", L"Select / Back / Share", L"L1 / LB", L"R1 / RB", L"—"};
        for (int i = 0; i < 12; i++) {
            const int y = 128 + i * 25;
            mk(L"STATIC", key_label(i), 0, 40, y + 3, 125, 22, 0, g_font, &g_key_ctl);
            for (int c = 0; c < 2; c++)
                g_key_btn[i][c] = mk(L"BUTTON", L"", WS_TABSTOP | BS_PUSHBUTTON, 170 + c * 160, y, 150, 24, ID_KEY_A + i * 2 + c, g_font, &g_key_ctl);
            g_key_pad[i] = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, 490, y, 220, 400, ID_PAD_A + i, g_font, &g_key_ctl);
            for (const wchar_t* t : g_en ? pads_en : pads_de) SendMessageW(g_key_pad[i], CB_ADDSTRING, 0, (LPARAM)t);
        }
    }
    g_key_status = mk(L"STATIC", L"", 0, 40, 428, 690, 20, 0, g_font, &g_key_ctl);
    mk(L"BUTTON", T(L"Speichern", L"Save"), WS_TABSTOP | BS_DEFPUSHBUTTON, 30, 444, 140, 36, ID_KEY_SAVE, g_font, &g_key_ctl);
    mk(L"BUTTON", T(L"Zurück", L"Back"), WS_TABSTOP, 180, 444, 140, 36, ID_KEY_BACK, g_font, &g_key_ctl);
    mk(L"BUTTON", T(L"Standard", L"Defaults"), WS_TABSTOP, 590, 444, 140, 36, ID_KEY_RESET, g_font, &g_key_ctl);

    // Tooltips: kurze Erklärung zu jedem Häkchen und jeder Auswahl (auch über dem Text daneben)
    g_tip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, CW_USEDEFAULT, CW_USEDEFAULT,
                            CW_USEDEFAULT, CW_USEDEFAULT, g_wnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(g_tip, TTM_SETMAXTIPWIDTH, 0, 340);
    {   // Tooltips ohne runde Ecken (Windows 11), passend zu den eckigen Knöpfen
        const DWORD pref = 1;   // DWMWCP_DONOTROUND
        DwmSetWindowAttribute(g_tip, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &pref, sizeof pref);
    }
    SendMessageW(g_tip, TTM_SETDELAYTIME, TTDT_AUTOPOP, 30000);
    auto tip = [](std::initializer_list<HWND> ctls, const wchar_t* text) {
        for (HWND c : ctls) {
            if (!c) continue;
            TOOLINFOW ti = {};
            ti.cbSize = sizeof ti;
            ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
            ti.hwnd = g_wnd;
            ti.uId = (UINT_PTR)c;
            ti.lpszText = (LPWSTR)text;
            SendMessageW(g_tip, TTM_ADDTOOLW, 0, (LPARAM)&ti);
        }
    };
    auto with_label = [](HWND c) { return GetWindow(c, GW_HWNDPREV); };   // Text links vom Auswahlfeld
    auto label = [](int id) { return GetDlgItem(g_wnd, id); };
    tip({g_cb_renderer, with_label(g_cb_renderer)},
        T(L"Womit das Spiel gezeichnet wird. Direct3D 11 nutzt die Grafikkarte und ist meist die beste Wahl. "
          L"WARP und CPU sind nur für PCs ohne passende Grafikkarte.",
          L"How the game is drawn. Direct3D 11 uses the graphics card and is usually the best choice. "
          L"WARP and CPU are only for PCs without a suitable graphics card."));
    tip({g_cb_scale, with_label(g_cb_scale)},
        T(L"Wie scharf das Bild berechnet wird. Höher ist schärfer, braucht aber mehr Leistung der Grafikkarte.",
          L"How sharp the picture is rendered. Higher is sharper but needs more graphics card power."));
    tip({g_cb_fps, with_label(g_cb_fps)},
        T(L"Wie oft pro Sekunde ein neues Bild kommt. 30 ist wie auf der PSP; mehr wirkt flüssiger.",
          L"How many new pictures per second. 30 is like on the PSP; more looks smoother."));
    tip({g_cb_wide, with_label(g_cb_wide)},
        T(L"Zeigt links und rechts mehr von der 3D-Szene. Menüs und Schrift bleiben unverzerrt. Nur mit Direct3D 11.",
          L"Shows more of the 3D scene on the left and right. Menus and text stay undistorted. Direct3D 11 only."));
    tip({g_ck_xbrz, label(ID_XBRZ_LABEL)},
        T(L"Glättet die Kanten der Original-Texturen (klassischer Pixelfilter). Nur mit Direct3D 11.",
          L"Smooths the edges of the original textures (classic pixel filter). Direct3D 11 only."));
    tip({g_ck_wire, label(ID_WIRE_LABEL)},
        T(L"Spaßmodus: 3D-Modelle werden nur als Gitterlinien gezeichnet. Das Spiel bleibt spielbar. Nur mit Direct3D 11.",
          L"Fun mode: 3D models are drawn as grid lines only. The game stays playable. Direct3D 11 only."));
    tip({g_ck_full, label(ID_FULL_LABEL)},
        T(L"Das Spiel startet gleich im Vollbild. Im Spiel wechselst du jederzeit mit F11.",
          L"The game starts in fullscreen right away. In the game, F11 switches at any time."));
    tip({g_ck_mouse, label(ID_MOUSE_LABEL)},
        T(L"Spielen mit der Maus: Linksklick = Kreis, Rechtsklick = Kreuz, Mausrad = hoch/runter.",
          L"Play with the mouse: left click = circle, right click = cross, wheel = up/down."));
    tip({g_ck_excl, label(ID_EXCL_LABEL)},
        T(L"Das Spiel nutzt die Soundkarte allein: etwas weniger Verzögerung beim Ton, andere Programme sind solange stumm.",
          L"The game uses the sound card on its own: slightly less audio delay, other apps are muted meanwhile."));
    tip({g_ck_survival, label(ID_SURVIVAL_LABEL)},
        T(L"Der Lebensbalken sinkt nicht, ein Song kann nicht verloren gehen. Gut zum Üben schwerer Stellen.",
          L"The life bar never drops, so you cannot fail a song. Good for practicing hard parts."));
    tip({g_ck_latency, label(ID_LAT_LABEL), g_ed_latency},
        T(L"Hält die Zeit vom Tastendruck bis zum Bild immer gleich lang (50 bis 500 ms, Standard 50). "
          L"So liegt der Song genau auf deinen Knopfdrücken. Schafft dein PC den Wert nicht, wird er ignoriert.",
          L"Keeps the time from button press to picture always the same (50 to 500 ms, default 50). "
          L"The song then lines up exactly with your button presses. If your PC cannot reach the value, it is ignored."));
    tip({g_btn_lat_reset}, T(L"Auf Standard (50 ms) zurücksetzen", L"Reset to default (50 ms)"));
    tip({g_cb_theme, with_label(g_cb_theme)},
        T(L"Hell, dunkel oder wie in Windows eingestellt. Gilt sofort.", L"Light, dark or as set in Windows. Applies right away."));
    tip({g_cb_lang, with_label(g_cb_lang)},
        T(L"Sprache des Launchers. Gilt sofort.", L"Language of the launcher. Applies right away."));
    tip({g_ck_unknown, label(ID_UNKNOWN_LABEL)},
        T(L"Baut auch eine Fassung des Spiels, die der Launcher nicht kennt. Nur für Bastler, auf eigenes Risiko.",
          L"Also builds a version of the game the launcher does not know. Only for tinkerers, at your own risk."));
    for (HWND c : g_key_pad)
        tip({c}, T(L"Welche Controller-Taste diesen PSP-Knopf auslöst.", L"Which controller button triggers this PSP button."));

    refresh_tiles();
}

// Steuerelemente entfernen, danach build_ui + apply_theme
void destroy_ui() {
    while (HWND c = GetWindow(g_wnd, GW_CHILD)) DestroyWindow(c);
    if (g_tip) { DestroyWindow(g_tip); g_tip = nullptr; }   // Popup, kein Kind
    g_main_ctl.clear();
    g_set_ctl.clear();
    for (auto& t : g_tab_ctl) t.clear();
    g_key_ctl.clear();
}

bool g_settings_page = false;

void paint(HDC dc) {
    Gdiplus::Graphics g(dc);
    g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
    if (!g_settings_page) {
        for (int i = 0; i < 3; i++) {
            if (!g_img_game[i]) continue;
            const int x = tile_x(i) + 110 - 40;
            if (GAMES[i].supported) g.DrawImage(g_img_game[i], x, 92, 80, 80);
            else {   // noch nicht verfügbar: blass
                Gdiplus::ColorMatrix cm = {{{1, 0, 0, 0, 0}, {0, 1, 0, 0, 0}, {0, 0, 1, 0, 0}, {0, 0, 0, 0.3f, 0}, {0, 0, 0, 0, 1}}};
                Gdiplus::ImageAttributes ia;
                ia.SetColorMatrix(&cm);
                g.DrawImage(g_img_game[i], Gdiplus::Rect(x, 92, 80, 80), 0, 0, 64, 64, Gdiplus::UnitPixel, &ia);
                if (g_img_warning) g.DrawImage(g_img_warning, tile_x(i) + 52, 204, 22, 22);
            }
        }
        if (g_busy && g_img_loading) g.DrawImage(g_img_loading, 30, 326, 30, 30);
    } else if (g_tab_btn[0] && IsWindowVisible(g_tab_btn[0])) {   // Einstellungen: feine Linie unter der Tab-Leiste
        RECT line = {30, 106, 730, 107};
        HBRUSH lb = CreateSolidBrush(g_dark ? RGB(70, 70, 70) : RGB(215, 215, 215));
        FillRect(dc, &line, lb);
        DeleteObject(lb);
    }
}

// Einstellungen verlassen (Zurück, Fenster schließen): bei Änderungen fragen. false = bleiben
bool confirm_leave_settings(bool force = false) {
    if (!force && !settings_dirty()) return true;
    ui::Dialog d;
    d.title = T(L"Einstellungen", L"Settings");
    d.icon = IDI_WARNING_;
    d.text = T(L"Du hast Einstellungen geändert, aber noch nicht gespeichert.\n\nÄnderungen speichern?",
               L"You changed settings but did not save them yet.\n\nSave the changes?");
    d.buttons[0] = T(L"Speichern", L"Save");
    d.buttons[1] = T(L"Nicht speichern", L"Don't save");
    d.buttons[2] = T(L"Abbrechen", L"Cancel");
    d.ids[0] = IDYES; d.ids[1] = IDNO; d.ids[2] = IDCANCEL;
    d.cancel = 2;
    const int r = ui::show(dlg_owner(), d);
    if (r == IDCANCEL) return false;
    if (r == IDYES) {
        g_capture_row = -1;
        save_settings_ui();
        SetWindowTextW(g_status, T(L"Einstellungen gespeichert.", L"Settings saved."));
    }
    return true;
}

LRESULT CALLBACK wnd_proc(HWND w, UINT um, WPARAM wp, LPARAM lp) {
    switch (um) {
    case WM_DRAWITEM: {   // Tabs der Einstellungen; schwarzer Knopf mit weißem Text ("Alles deinstallieren"); sonst eckige Knöpfe
        auto* d = (DRAWITEMSTRUCT*)lp;
        if (d->CtlID >= ID_TAB_A && d->CtlID < ID_TAB_A + SET_TABS) {
            const bool sel = (int)d->CtlID - ID_TAB_A == g_set_tab;
            FillRect(d->hDC, &d->rcItem, g_bg_brush);
            SetBkMode(d->hDC, TRANSPARENT);
            const COLORREF dim = g_dark ? RGB(150, 150, 150) : RGB(110, 110, 110);
            SetTextColor(d->hDC, sel ? g_fg : dim);
            SelectObject(d->hDC, sel ? g_font_bold : g_font);
            wchar_t t[64];
            GetWindowTextW(d->hwndItem, t, 64);
            RECT r = d->rcItem;
            r.bottom -= 4;
            DrawTextW(d->hDC, t, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            if (sel) {   // Strich unter dem gewählten Tab
                RECT u = {d->rcItem.left + 10, d->rcItem.bottom - 3, d->rcItem.right - 10, d->rcItem.bottom};
                HBRUSH fb = CreateSolidBrush(g_fg);
                FillRect(d->hDC, &u, fb);
                DeleteObject(fb);
            }
            if (d->itemState & ODS_FOCUS) { RECT f = d->rcItem; InflateRect(&f, -3, -3); f.bottom -= 2; DrawFocusRect(d->hDC, &f); }
            return TRUE;
        }
        if (d->CtlType != ODT_BUTTON) break;
        if (d->CtlID != ID_UNINST_ALL) { ui::draw_button(d, g_font); return TRUE; }   // alle anderen Knöpfe: eckig
        const bool down = d->itemState & ODS_SELECTED, focus = d->itemState & ODS_FOCUS;
        HBRUSH bg = CreateSolidBrush(down ? RGB(60, 60, 60) : RGB(0, 0, 0));
        FillRect(d->hDC, &d->rcItem, bg);
        DeleteObject(bg);
        SetBkMode(d->hDC, TRANSPARENT);
        SetTextColor(d->hDC, RGB(255, 255, 255));
        SelectObject(d->hDC, g_font);
        wchar_t t[64];
        GetWindowTextW(d->hwndItem, t, 64);
        DrawTextW(d->hDC, t, -1, &d->rcItem, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        if (g_dark) {   // dunkel: heller Rand
            HBRUSH frame = CreateSolidBrush(RGB(200, 200, 200));
            FrameRect(d->hDC, &d->rcItem, frame);
            DeleteObject(frame);
        }
        if (focus) { RECT f = d->rcItem; InflateRect(&f, -3, -3); DrawFocusRect(d->hDC, &f); }
        return TRUE;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        paint(dc);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_ERASEBKGND: {
        RECT rc;
        GetClientRect(w, &rc);
        FillRect((HDC)wp, &rc, g_bg_brush);
        return 1;
    }
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
        SetBkMode((HDC)wp, TRANSPARENT);
        SetTextColor((HDC)wp, g_fg);
        SetBkColor((HDC)wp, g_bg);
        return (LRESULT)g_bg_brush;
    case WM_SETTINGCHANGE:   // hell/dunkel
        if (lp && wcscmp((const wchar_t*)lp, L"ImmersiveColorSet") == 0) apply_theme();
        break;
    case WM_COMMAND: {
        const int id = LOWORD(wp);
        if (id >= ID_TILE && id < ID_TILE + 3) {
            const int gi = id - ID_TILE;
            if (game_ready(gi)) play(gi); else pick_iso();
        } else if (id == ID_TAB_A + MODDING_TAB) modding_notice();
        else if (id >= ID_TAB_A && id < ID_TAB_A + SET_TABS) set_tab(id - ID_TAB_A);
        else if (id == ID_SETTINGS) show_page(true);
        else if (id == ID_BACK) { if (confirm_leave_settings()) show_page(false); }
        else if (id == ID_SAVE) { save_settings_ui(); show_page(false); SetWindowTextW(g_status, T(L"Einstellungen gespeichert.", L"Settings saved.")); }
        else if (id == ID_LANG && HIWORD(wp) == CBN_SELCHANGE) {   // Sprache sofort, Seite neu aufbauen
            const bool en = SendMessageW(g_cb_lang, CB_GETCURSEL, 0, 0) == 1;
            if (en != g_en) {
                save_settings_ui();
                g_en = en;
                g_state[L"lang"] = en ? L"en" : L"de";
                save_state();
                set_setting("lang", en ? "en" : "de");
                destroy_ui();
                build_ui();
                apply_theme();
                show_page(true);
            }
        } else if (id == ID_THEME && HIWORD(wp) == CBN_SELCHANGE) {   // Design sofort
            static const wchar_t* keys[] = {L"system", L"light", L"dark"};
            g_state[L"theme"] = keys[std::clamp((int)SendMessageW(g_cb_theme, CB_GETCURSEL, 0, 0), 0, 2)];
            save_state();
            apply_theme();
        } else if (id == ID_LAT_RESET) {
            SetWindowTextW(g_ed_latency, std::to_wstring(LATENCY_DEFAULT).c_str());
        } else if (id == ID_LAT) {
            const bool on = SendMessageW(g_ck_latency, BM_GETCHECK, 0, 0) == BST_CHECKED;
            if (on && GetWindowTextLengthW(g_ed_latency) == 0) SetWindowTextW(g_ed_latency, std::to_wstring(LATENCY_DEFAULT).c_str());   // Standard 50
            EnableWindow(g_ed_latency, on);
            EnableWindow(g_btn_lat_reset, on);
        } else if (id == ID_LAT_LABEL && HIWORD(wp) == STN_CLICKED) {
            SendMessageW(g_ck_latency, BM_SETCHECK, SendMessageW(g_ck_latency, BM_GETCHECK, 0, 0) == BST_CHECKED ? BST_UNCHECKED : BST_CHECKED, 0);
            SendMessageW(g_wnd, WM_COMMAND, MAKEWPARAM(ID_LAT, BN_CLICKED), (LPARAM)g_ck_latency);
        } else if (id == ID_XBRZ_LABEL && HIWORD(wp) == STN_CLICKED) {
            SendMessageW(g_ck_xbrz, BM_SETCHECK, SendMessageW(g_ck_xbrz, BM_GETCHECK, 0, 0) == BST_CHECKED ? BST_UNCHECKED : BST_CHECKED, 0);
            SendMessageW(g_wnd, WM_COMMAND, MAKEWPARAM(ID_XBRZ, BN_CLICKED), (LPARAM)g_ck_xbrz);
        }
        else if (id == ID_UNKNOWN || (id == ID_UNKNOWN_LABEL && HIWORD(wp) == STN_CLICKED)) {   // Bastler-Schalter
            const bool on = g_state[L"unknown_version"] != L"1" && risk_dialog();
            if (on) g_state[L"unknown_version"] = L"1"; else g_state.erase(L"unknown_version");
            save_state();
            SendMessageW(g_ck_unknown, BM_SETCHECK, on, 0);
        }
        else if ((id == ID_EXCL_LABEL || id == ID_FULL_LABEL || id == ID_MOUSE_LABEL || id == ID_WIRE_LABEL || id == ID_SURVIVAL_LABEL) && HIWORD(wp) == STN_CLICKED) {   // Text klickbar
            HWND c = id == ID_EXCL_LABEL ? g_ck_excl : id == ID_FULL_LABEL ? g_ck_full : id == ID_MOUSE_LABEL ? g_ck_mouse : id == ID_SURVIVAL_LABEL ? g_ck_survival : g_ck_wire;
            SendMessageW(c, BM_SETCHECK, SendMessageW(c, BM_GETCHECK, 0, 0) == BST_CHECKED ? BST_UNCHECKED : BST_CHECKED, 0);
            if (c == g_ck_wire && SendMessageW(c, BM_GETCHECK, 0, 0) == BST_CHECKED) wire_notice();
        }
        else if (id == ID_WIRE && SendMessageW(g_ck_wire, BM_GETCHECK, 0, 0) == BST_CHECKED) wire_notice();
        else if (id == ID_KEYS) show_key_page(true);
        else if (id == ID_KEY_BACK) show_key_page(false);
        else if (id == ID_KEY_SAVE) { g_capture_row = -1; save_settings_ui(); show_key_page(false); }
        else if (id == ID_KEY_RESET) { key_defaults(); g_capture_row = -1; key_status(T(L"Standardbelegung wiederhergestellt (noch nicht gespeichert).", L"Default bindings restored (not saved yet).")); key_refresh(); }
        else if (id >= ID_KEY_A && id < ID_KEY_A + 24) { g_capture_row = (id - ID_KEY_A) / 2; g_capture_col = (id - ID_KEY_A) % 2;
            key_status(T(L"Neue Taste drücken (Esc = abbrechen, Entf = leeren).", L"Press the new key (Esc = cancel, Del = clear).")); key_refresh(); }
        else if (id >= ID_PAD_A && id < ID_PAD_A + 12 && HIWORD(wp) == CBN_SELCHANGE) {
            const int row = id - ID_PAD_A, sel = (int)SendMessageW(g_key_pad[row], CB_GETCURSEL, 0, 0);
            std::wstring note;
            for (int i = 0; i < 12; i++)
                if (i != row && sel < 12 && g_kp[i] == sel) { g_kp[i] = 12; note = std::wstring(T(L"Diese Controller-Taste war bei „", L"This controller button was on “")) + key_label(i) + T(L"“, dort entfernt.", L"”, removed there."); }
            g_kp[row] = sel;
            key_status(note);
            key_refresh();
        }
        else if (id == ID_UNINST_GAME) uninstall_game();
        else if (id == ID_DEL_SAVES) delete_saves();
        else if (id == ID_UNINST_ALL) uninstall_all();
        else if (id == ID_OPEN_DIR) ShellExecuteW(w, L"open", L.data.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        else if (id == ID_HINTS) {   // alle "Nicht mehr anzeigen" zurücknehmen
            for (const wchar_t* k : {L"disclaimer_hide", L"wire_notice_hide"}) g_state.erase(k);
            save_state();
            notice(g_wnd, L"Launcher", T(L"Hinweise", L"Notices"), T(L"Alle ausgeblendeten Hinweise werden wieder angezeigt.",
                                                                     L"All hidden notices will be shown again."), nullptr);
        }
        else if (id == ID_SAVES) ShellExecuteW(w, L"open", L.saves.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        else if (id == ID_REPORT) report_bug();
        else if (id == ID_ABOUT) about();
        return 0;
    }
    case WM_DROPFILES: {
        wchar_t file[MAX_PATH];
        if (DragQueryFileW((HDROP)wp, 0, file, MAX_PATH)) add_iso(file);
        DragFinish((HDROP)wp);
        return 0;
    }
    case WM_STATUS: {
        auto* s = (std::wstring*)lp;
        SetWindowTextW(g_status, s->c_str());
        delete s;
        return 0;
    }
    case WM_GAME_FAILED: {   // Spiel sofort beendet: Grund zeigen
        auto* t = (std::wstring*)lp;
        msg(T(L"Das Spiel hat sich sofort beendet (Code ", L"The game closed right away (code ") + std::to_wstring((unsigned)wp) + L").\n\n" + *t,
            T(L"Spielen", L"Play"), IDI_ERROR_);
        delete t;
        return 0;
    }
    case WM_GAME_CRASHED: {
        wchar_t c[16];
        swprintf(c, 16, L"0x%08X", (unsigned)wp);
        if (msg(T(L"Das Spiel wurde unerwartet beendet (Code ", L"The game closed unexpectedly (code ") + std::wstring(c) +
                    T(L").\n\nJetzt einen Fehlerbericht erstellen?", L").\n\nCreate a bug report now?"),
                T(L"Absturz", L"Crash"), IDI_ERROR_, MB_YESNO) == IDYES)
            report_bug();
        return 0;
    }
    case WM_TIMER:   // alle 6 h Update-Check
        if (wp == 1) update_check_async();
        return 0;
    case WM_UPDATE_FOUND:
        if (g_busy && !g_update_shown) {   // Bau läuft: später
            delete g_update_pending;
            g_update_pending = (UpdateInfo*)lp;
        } else if (!g_update_shown) show_update_box((UpdateInfo*)lp);
        else delete (UpdateInfo*)lp;
        return 0;
    case WM_UPDATE_DONE: {
        std::unique_ptr<std::wstring> err((std::wstring*)lp);
        if (err->empty()) {   // Skript starten, dann beenden
            // ".\" davor: NoDefaultCurrentDirectoryInExePath
            std::wstring cl = (known_folder(FOLDERID_System) / L"cmd.exe").wstring() + L" /d /c .\\update.cmd";
            STARTUPINFOW si = {sizeof si};
            PROCESS_INFORMATION pi = {};
            if (CreateProcessW(nullptr, cl.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, update_dir().c_str(), &si, &pi)) {
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
                DestroyWindow(w);
                return 0;
            }
            *err = T(L"Das Update-Skript konnte nicht gestartet werden.", L"The update script could not be started.");
        }
        g_busy = false;
        g_update_shown = false;
        ShowWindow(g_progress, SW_HIDE);
        refresh_tiles();
        SetWindowTextW(g_status, T(L"Update fehlgeschlagen.", L"Update failed."));
        msg(T(L"Das Update konnte nicht installiert werden:\n", L"The update could not be installed:\n") + *err +
                T(L"\n\nPrüfe deine Internetverbindung. Beim nächsten Start des Launchers wird es erneut versucht.",
                  L"\n\nCheck your internet connection. It will be tried again the next time the launcher starts."),
            T(L"Update", L"Update"), IDI_ERROR_);
        return 0;
    }
    case WM_BUILD_DONE: {
        auto* err = (std::wstring*)lp;
        g_busy = false;
        ShowWindow(g_progress, SW_HIDE);
        refresh_tiles();
        if (err->empty()) {
            g_state[std::wstring(L"built_") + GAMES[wp].key] = VERSION;   // für Neubau nach Update
            g_state[std::wstring(L"toml_") + GAMES[wp].key] = g_built_toml[wp];
            save_state();
            SetWindowTextW(g_status, (std::wstring(GAMES[wp].title) + T(L" ist installiert. Prüfe kurz die Einstellungen, dann \"Spielen\".",
                                                                      L" is installed. Check the settings, then \"Play\".")).c_str());
            write_default_settings();
            msg(std::wstring(GAMES[wp].title) + T(L" ist installiert.\nPrüfe kurz die Einstellungen, dann \"Spielen\".",
                                                  L" is installed.\nCheck the settings, then \"Play\"."), L"Installation", IDI_SUCCESS);
            show_page(true);
        } else {
            SetWindowTextW(g_status, T(L"Installation fehlgeschlagen.", L"Installation failed."));
            msg(*err, L"Installation", IDI_ERROR_);
            if (!game_ready((int)wp)) remove_dir(game_dir((int)wp));   // keine Reste (ISO-Kopie, EBOOT) eines abgebrochenen Baus
        }
        const bool ok = err->empty();
        delete err;
        if (g_update_pending) {   // Update von vorhin zeigen
            UpdateInfo* u = g_update_pending;
            g_update_pending = nullptr;
            show_update_box(u);
        } else if (ok) rebuild_outdated();   // nur nach Erfolg, sonst Endlosschleife
        return 0;
    }
    case WM_CLOSE:   // ungespeicherte Einstellungen: fragen
        if (!confirm_leave_settings()) return 0;
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(w, um, wp, lp);
}

// ---------------------------------------------------------------- Testmodus --screenshot
//   "DIVA Launcher.exe" --screenshot <datei.bmp> --page <seite> [--lang de|en] [--theme light|dark]
// zeigt die Seite bzw. das Fenster, speichert es als BMP und beendet sich. DIVA_DATA_DIR = eigener Datenordner.
using ui::save_window_bmp;
void pump_ms(DWORD ms) {
    const ULONGLONG end = GetTickCount64() + ms;
    MSG m;
    while (GetTickCount64() < end) {
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
        Sleep(10);
    }
}
std::wstring g_shot_file;   // Fenster: Bild des obersten eigenen Fensters, dann schließen (Timer im modalen Fenster)
void CALLBACK shot_popup_timer(HWND, UINT, UINT_PTR id, DWORD) {
    HWND p = nullptr;
    EnumThreadWindows(GetCurrentThreadId(), [](HWND h, LPARAM lp) -> BOOL {
        if (h != g_wnd && IsWindowVisible(h) && (GetWindowLongW(h, GWL_STYLE) & WS_CAPTION) == WS_CAPTION) { *(HWND*)lp = h; return FALSE; }
        return TRUE;
    }, (LPARAM)&p);
    if (!p) return;
    KillTimer(nullptr, id);
    save_window_bmp(p, g_shot_file, false);
    PostMessageW(p, WM_CLOSE, 0, 0);
    PostMessageW(p, WM_COMMAND, IDOK, 0);
}
int screenshot_page(const std::wstring& file, const std::wstring& page) {
    ShowWindow(g_wnd, SW_SHOWNOACTIVATE);
    UpdateWindow(g_wnd);
    static const wchar_t* tabs[] = {L"graphics", L"controls", L"launcher", L"uninstall"};
    int tab = -1;
    for (int i = 0; i < 4; i++) if (page == tabs[i]) tab = i;
    if (tab >= 0) { show_page(true); set_tab(tab); }
    else if (page == L"keys") { show_page(true); show_key_page(true); }
    else if (page != L"home") {   // Fenster
        g_shot_file = file;
        pump_ms(300);
        SetTimer(nullptr, 0, 400, shot_popup_timer);
        if (page == L"about") about();
        else if (page == L"disclaimer") show_disclaimer(true);
        else if (page == L"privacy") msg(privacy_text(), T(L"Datenschutz", L"Privacy"), IDI_ABOUT);
        else if (page == L"message") msg(T(L"Die ISO wurde verschoben oder gelöscht. Bitte wähle sie neu aus.", L"The ISO was moved or deleted. Please select it again."),
                                         T(L"Spielen", L"Play"), IDI_ERROR_);
        else if (page == L"unsaved") { show_page(true); confirm_leave_settings(true); }
        else if (page == L"note") { std::wstring n; note_dialog(n); }
        else if (page == L"mailfail") mail_failed_dialog(known_folder(FOLDERID_Desktop) / L"DIVA-Fehlerbericht-20261219-120000.zip",
                                                         T(L"Beim Song X stürzt das Spiel nach dem Laden ab.", L"The game crashes after loading song X."));
        else if (page == L"update") update_dialog(T(L"Neue Version: 0.8.0 (installiert: ", L"New version: 0.8.0 (installed: ") + std::wstring(VERSION) + L")");
        else if (page == L"risk") risk_dialog();
        else if (page == L"wire") wire_notice();
        else if (page == L"modding") modding_notice();
        else if (page == L"saves") delete_saves();
        else if (page == L"uninstall_all") uninstall_all();
        else if (page == L"crash") msg(T(L"Das Spiel wurde unerwartet beendet (Code 0xC0000005).\n\nJetzt einen Fehlerbericht erstellen?",
                                         L"The game closed unexpectedly (code 0xC0000005).\n\nCreate a bug report now?"), T(L"Absturz", L"Crash"), IDI_ERROR_, MB_YESNO);
        pump_ms(200);
        DestroyWindow(g_wnd);
        return 0;
    }
    pump_ms(500);
    const bool ok = save_window_bmp(g_wnd, file, true);
    DestroyWindow(g_wnd);
    return ok ? 0 : 1;
}

} // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX icc = {sizeof icc, ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    Gdiplus::GdiplusStartupInput gsi;
    ULONG_PTR gdip = 0;
    Gdiplus::GdiplusStartup(&gdip, &gsi, nullptr);
    const int ids[2][5] = {{IDP_GAME_1ST, IDP_GAME_2ND, IDP_GAME_EXTEND, IDP_LOADING, IDP_WARNING},
                           {IDP_GAME_1ST_W, IDP_GAME_2ND_W, IDP_GAME_EXTEND_W, IDP_LOADING_W, IDP_WARNING_W}};
    for (int k = 0; k < 2; k++)
        for (int i = 0; i < 5; i++) g_img_dark[k][i] = load_png(ids[k][i]);
    std::wstring shot, shot_page = L"home", shot_lang, shot_theme;   // Testmodus --screenshot
    {
        int argc = 0;
        wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        for (int i = 1; i + 1 < argc; i++) {
            if (wcscmp(argv[i], L"--screenshot") == 0) shot = argv[++i];
            else if (wcscmp(argv[i], L"--page") == 0) shot_page = argv[++i];
            else if (wcscmp(argv[i], L"--lang") == 0) shot_lang = argv[++i];
            else if (wcscmp(argv[i], L"--theme") == 0) shot_theme = argv[++i];
        }
        LocalFree(argv);
    }
    find_layout();
    if (!shot.empty()) {
        wchar_t dd[MAX_PATH];
        if (GetEnvironmentVariableW(L"DIVA_DATA_DIR", dd, MAX_PATH)) {
            L.data = dd;
            L.saves = L.data / L"saves";
            L.cfg = L.data / L"config";
            std::error_code ec;
            fs::create_directories(L.cfg, ec);
            fs::create_directories(L.saves, ec);
        }
    }
    g_state = read_kv(L.cfg / L"launcher.ini");
    if (!shot.empty()) {
        if (!shot_lang.empty()) g_state[L"lang"] = shot_lang;
        if (!shot_theme.empty()) g_state[L"theme"] = shot_theme;
    }
    {   // Sprache: gespeichert, sonst Windows (de -> de, sonst en)
        const std::wstring lang = g_state[L"lang"];
        g_en = lang == L"en" || (lang != L"de" && PRIMARYLANGID(GetUserDefaultUILanguage()) != LANG_GERMAN);
    }
    bool updated = false;
    {   // Aufrufe ohne Fenster
        int argc = 0;
        wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        // --install-test <iso>: baut 1st, Ergebnis in work\install-test.txt
        if (argc == 3 && wcscmp(argv[1], L"--install-test") == 0) {
            fs::create_directories(L.data / L"work");
            const std::wstring err = build_game(0, argv[2]);
            std::ofstream f(L.data / L"work" / L"install-test.txt");
            f << (err.empty() ? "OK" : u8(err)) << "\n";
            if (err.empty()) {
                g_state[std::wstring(L"built_") + GAMES[0].key] = VERSION;
                g_state[std::wstring(L"iso_") + GAMES[0].key] = own_iso(0).wstring();
                save_state();
            }
            return err.empty() ? 0 : 1;
        }
        if (argc == 2 && wcscmp(argv[1], L"--uninstall") == 0) {   // aus "Apps"
            uninstall_all();
            CoUninitialize();
            return 0;
        }
        updated = argc == 2 && wcscmp(argv[1], L"--updated") == 0;
        LocalFree(argv);
    }
    init_theme_colors();
    WNDCLASSW wc = {};
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    wc.lpszClassName = L"DivaLauncher";
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_APP));
    RegisterClassW(&wc);
    RECT rc = {0, 0, 760, 504};
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&rc, style, FALSE);
    const std::wstring caption = L"DIVA PSP Recomp " + std::wstring(VERSION);
    g_wnd = CreateWindowExW(WS_EX_ACCEPTFILES, wc.lpszClassName, caption.c_str(), style, CW_USEDEFAULT, CW_USEDEFAULT,
                            rc.right - rc.left, rc.bottom - rc.top, nullptr, nullptr, inst, nullptr);
    build_ui();
    apply_theme();
    if (!shot.empty()) return screenshot_page(shot, shot_page);
    ShowWindow(g_wnd, show);
    UpdateWindow(g_wnd);
    if (updated) {   // nach update.cmd
        std::error_code ec;
        fs::remove_all(update_dir(), ec);
        const std::wstring target = g_state[L"update_target"];
        g_state.erase(L"update_target");
        save_state();
        if (target.empty() || cmp_ver(parse_ver(u8(target)), parse_ver(u8(VERSION))) == 0)
            msg(T(L"Update installiert: Version ", L"Update installed: version ") + std::wstring(VERSION), L"DIVA PSP Recomp", IDI_SUCCESS);
        else
            msg(T(L"Das Update auf ", L"The update to ") + target +
                    T(L" hat nicht geklappt (Launcher-Datei gesperrt?). Details: work\\update-log.txt. Es wird erneut versucht.",
                      L" did not work (launcher file locked?). Details: work\\update-log.txt. It will be tried again."),
                L"DIVA PSP Recomp", IDI_ERROR_);
    }
    show_disclaimer(true);   // Fan-Projekt-Hinweis, bis "Nicht mehr anzeigen"
    if (g_state[L"privacy_seen"] != L"1") {   // einmalig: Hinweis Netz
        msg(privacy_text(), T(L"Datenschutz", L"Privacy"), IDI_ABOUT);
        g_state[L"privacy_seen"] = L"1";
        save_state();
    }
    rebuild_outdated();                                // veraltete Spiele
    update_check_async();                              // T87
    SetTimer(g_wnd, 1, 6u * 3600u * 1000u, nullptr);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        if (key_capture(m)) continue;   // Tastenbelegung: Taste aufnehmen
        if (IsDialogMessageW(g_wnd, &m)) continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    CoUninitialize();
    return 0;
}
