// Gemeinsame Fenster im Launcher-Design (hell/dunkel) für Launcher und Setup:
// Meldungen mit bis zu drei Knöpfen, optionalem Symbol oder großer Überschrift, Häkchen "Nicht mehr anzeigen"
// und einem markierbaren, schreibgeschützten Textfeld (zum Kopieren von Hand).
#pragma once
#include <windows.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <commctrl.h>

#include <algorithm>
#include <cstdio>
#include <string>

namespace ui {

struct Theme {
    bool dark = false;
    COLORREF bg = RGB(255, 255, 255), fg = RGB(0, 0, 0), dim = RGB(110, 110, 110), field_bg = RGB(243, 243, 243);
    HBRUSH brush = nullptr, field = nullptr;
};
inline Theme theme;

inline bool system_prefers_dark() {
    DWORD v = 1, size = sizeof v;
    return RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme",
                        RRF_RT_REG_DWORD, nullptr, &v, &size) == ERROR_SUCCESS && v == 0;
}

inline void set_theme(bool dark) {
    theme.dark = dark;
    theme.bg = dark ? RGB(32, 32, 32) : RGB(255, 255, 255);
    theme.fg = dark ? RGB(240, 240, 240) : RGB(0, 0, 0);
    theme.dim = dark ? RGB(160, 160, 160) : RGB(100, 100, 100);
    theme.field_bg = dark ? RGB(45, 45, 45) : RGB(243, 243, 243);
    if (theme.brush) DeleteObject(theme.brush);
    if (theme.field) DeleteObject(theme.field);
    theme.brush = CreateSolidBrush(theme.bg);
    theme.field = CreateSolidBrush(theme.field_bg);
}

inline void dark_caption(HWND w) {
    const BOOL d = theme.dark;
    DwmSetWindowAttribute(w, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &d, sizeof d);
}

// ---- Eckige Knöpfe und Klapplisten (hell und dunkel)
// Windows 11 zeichnet Knöpfe und Klapplisten abgerundet. Damit alles zu den eckigen Kacheln passt, sind alle normalen
// Knöpfe selbst gezeichnet (BS_OWNERDRAW, square_style vor dem Anlegen, square nach dem Anlegen) und die Klapplisten
// über eine Unterklasse selbst gemalt. Farben und Rahmenstärke wie die bisherigen Windows-Knöpfe.
struct CtlColors { COLORREF face, face_hot, face_down, face_off, border, border_off, accent, text, text_off, arrow; };
inline CtlColors ctl_colors() {
    if (theme.dark)
        return {RGB(51, 51, 51), RGB(62, 62, 62), RGB(40, 40, 40), RGB(51, 51, 51), RGB(155, 155, 155), RGB(64, 64, 64), RGB(255, 255, 255),
                RGB(240, 240, 240), RGB(120, 120, 120), RGB(200, 200, 200)};
    return {RGB(253, 253, 253), RGB(245, 245, 245), RGB(236, 236, 236), RGB(249, 249, 249), RGB(208, 208, 208), RGB(233, 233, 233), RGB(0, 120, 212),
            RGB(0, 0, 0), RGB(160, 160, 160), RGB(96, 96, 96)};
}
inline void fill_rect(HDC dc, const RECT& r, COLORREF c) {
    HBRUSH b = CreateSolidBrush(c);
    FillRect(dc, &r, b);
    DeleteObject(b);
}
inline void frame_rect(HDC dc, const RECT& r, COLORREF c) {
    HBRUSH b = CreateSolidBrush(c);
    FrameRect(dc, &r, b);
    DeleteObject(b);
}

constexpr const wchar_t* PROP_BTN = L"DivaBtn";   // eigener eckiger Knopf
constexpr const wchar_t* PROP_DEF = L"DivaDef";   // Standardknopf (Rahmen in Akzentfarbe, solange kein anderer Knopf den Fokus hat)
constexpr const wchar_t* PROP_HOT = L"DivaHot";   // Maus darüber

// Eckiger Knopf (BS_OWNERDRAW); Schrift aus WM_GETFONT, sonst font
inline void draw_button(const DRAWITEMSTRUCT* d, HFONT font = nullptr) {
    const CtlColors c = ctl_colors();
    const bool down = d->itemState & ODS_SELECTED, off = d->itemState & ODS_DISABLED, hot = GetPropW(d->hwndItem, PROP_HOT) != nullptr;
    HWND f = GetFocus();
    const bool accent = !off && (f == d->hwndItem || (GetPropW(d->hwndItem, PROP_DEF) && !(f && GetPropW(f, PROP_BTN))));
    fill_rect(d->hDC, d->rcItem, theme.bg);
    RECT r = d->rcItem;
    InflateRect(&r, -1, -1);   // 1 px Abstand wie bei den Windows-Knöpfen
    fill_rect(d->hDC, r, off ? c.face_off : down ? c.face_down : hot ? c.face_hot : c.face);
    frame_rect(d->hDC, r, off ? c.border_off : accent ? c.accent : c.border);
    wchar_t t[128];
    GetWindowTextW(d->hwndItem, t, 128);
    SetBkMode(d->hDC, TRANSPARENT);
    SetTextColor(d->hDC, off ? c.text_off : c.text);
    HFONT own = (HFONT)SendMessageW(d->hwndItem, WM_GETFONT, 0, 0);
    HGDIOBJ o = SelectObject(d->hDC, own ? own : font ? font : (HFONT)GetStockObject(DEFAULT_GUI_FONT));
    if (down) OffsetRect(&r, 0, 1);
    DrawTextW(d->hDC, t, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(d->hDC, o);
}

namespace detail {
inline void set_hot(HWND w, bool hot) {
    if ((GetPropW(w, PROP_HOT) != nullptr) == hot) return;
    if (hot) {
        SetPropW(w, PROP_HOT, (HANDLE)1);
        TRACKMOUSEEVENT t = {sizeof t, TME_LEAVE, w, 0};
        TrackMouseEvent(&t);
    } else RemovePropW(w, PROP_HOT);
    InvalidateRect(w, nullptr, FALSE);
}
// Standardknöpfe neben w neu zeichnen (ihr Rahmen hängt davon ab, ob ein anderer Knopf den Fokus hat)
inline void refresh_defaults(HWND w) {
    for (HWND c = GetWindow(GetParent(w), GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT))
        if (GetPropW(c, PROP_DEF)) InvalidateRect(c, nullptr, FALSE);
}
inline LRESULT CALLBACK button_sub(HWND w, UINT m, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR) {
    switch (m) {
    case WM_MOUSEMOVE: set_hot(w, true); break;
    case WM_MOUSELEAVE: set_hot(w, false); break;
    case WM_SETFOCUS:
    case WM_KILLFOCUS: {
        const LRESULT r = DefSubclassProc(w, m, wp, lp);
        refresh_defaults(w);
        return r;
    }
    case WM_GETDLGCODE:   // Eingabetaste löst den Knopf mit Fokus aus, wie bei normalen Windows-Knöpfen
        return DLGC_BUTTON | (GetFocus() == w ? DLGC_DEFPUSHBUTTON : DLGC_UNDEFPUSHBUTTON);
    case BM_SETSTYLE:   // Windows macht beim Fokuswechsel aus Knöpfen wieder normale Knöpfe: selbst gezeichnet bleiben
        wp = (wp & ~(WPARAM)BS_TYPEMASK) | BS_OWNERDRAW;
        break;
    case WM_NCDESTROY:
        RemovePropW(w, PROP_BTN);
        RemovePropW(w, PROP_DEF);
        RemovePropW(w, PROP_HOT);
        RemoveWindowSubclass(w, button_sub, id);
        break;
    }
    return DefSubclassProc(w, m, wp, lp);
}

inline void paint_combo(HWND w, HDC target) {
    const CtlColors c = ctl_colors();
    RECT rc;
    GetClientRect(w, &rc);
    HDC dc = CreateCompatibleDC(target);
    HBITMAP bmp = CreateCompatibleBitmap(target, rc.right, rc.bottom);
    HGDIOBJ ob = SelectObject(dc, bmp);
    const bool off = !IsWindowEnabled(w), hot = GetPropW(w, PROP_HOT) != nullptr, focus = GetFocus() == w;
    fill_rect(dc, rc, off ? c.face_off : hot ? c.face_hot : c.face);
    frame_rect(dc, rc, off ? c.border_off : focus ? c.accent : c.border);
    const int sel = (int)SendMessageW(w, CB_GETCURSEL, 0, 0);
    std::wstring t;
    if (sel >= 0) {
        const int n = (int)SendMessageW(w, CB_GETLBTEXTLEN, sel, 0);
        if (n > 0) {
            t.assign(n, L'\0');
            SendMessageW(w, CB_GETLBTEXT, sel, (LPARAM)t.data());
            t.resize(wcslen(t.c_str()));
        }
    }
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, off ? c.text_off : c.text);
    HFONT f = (HFONT)SendMessageW(w, WM_GETFONT, 0, 0);
    HGDIOBJ of = SelectObject(dc, f ? f : (HFONT)GetStockObject(DEFAULT_GUI_FONT));
    RECT tr = {rc.left + 5, rc.top, rc.right - 24, rc.bottom};
    DrawTextW(dc, t.c_str(), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, of);
    HPEN pen = CreatePen(PS_SOLID, 1, off ? c.text_off : c.arrow);   // Pfeil nach unten
    HGDIOBJ op = SelectObject(dc, pen);
    const int ax = rc.right - 13, ay = (rc.top + rc.bottom) / 2;
    const POINT pts[3] = {{ax - 4, ay - 2}, {ax, ay + 2}, {ax + 5, ay - 3}};
    Polyline(dc, pts, 3);
    SelectObject(dc, op);
    DeleteObject(pen);
    BitBlt(target, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, ob);
    DeleteObject(bmp);
    DeleteDC(dc);
}
inline LRESULT CALLBACK combo_sub(HWND w, UINT m, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR) {
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        paint_combo(w, dc);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_PRINTCLIENT: paint_combo(w, (HDC)wp); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_MOUSELEAVE: set_hot(w, false); break;
    case WM_NCDESTROY:
        RemovePropW(w, PROP_HOT);
        RemoveWindowSubclass(w, combo_sub, id);
        break;
    case WM_MOUSEMOVE:
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
    case WM_ENABLE:
    case WM_KEYDOWN:
    case WM_CHAR:
    case WM_MOUSEWHEEL:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_SETTEXT:
    case CB_SETCURSEL:
    case CB_SELECTSTRING:
    case CB_RESETCONTENT:
    case CB_SHOWDROPDOWN: {   // Windows malt hier teils direkt (abgerundet): danach sofort eckig übermalen
        const LRESULT r = DefSubclassProc(w, m, wp, lp);
        if (m == WM_MOUSEMOVE) set_hot(w, true);
        RedrawWindow(w, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
        return r;
    }
    }
    return DefSubclassProc(w, m, wp, lp);
}
}  // namespace detail

// Stil vor dem Anlegen: normale Knöpfe werden selbst gezeichnet
inline DWORD square_style(const wchar_t* cls, DWORD style) {
    const DWORD t = style & BS_TYPEMASK;
    if (_wcsicmp(cls, L"BUTTON") == 0 && (t == BS_PUSHBUTTON || t == BS_DEFPUSHBUTTON)) return (style & ~(DWORD)BS_TYPEMASK) | BS_OWNERDRAW;
    return style;
}
// Nach dem Anlegen (style = Stil wie vor square_style): Knöpfe und Klapplisten eckig
inline HWND square(HWND c, DWORD style) {
    if (!c) return c;
    wchar_t cls[32] = {};
    GetClassNameW(c, cls, 32);
    const DWORD t = style & BS_TYPEMASK;
    if (_wcsicmp(cls, L"Button") == 0 && (t == BS_PUSHBUTTON || t == BS_DEFPUSHBUTTON)) {
        SetPropW(c, PROP_BTN, (HANDLE)1);
        if (t == BS_DEFPUSHBUTTON) SetPropW(c, PROP_DEF, (HANDLE)1);
        SetWindowSubclass(c, detail::button_sub, 1, 0);
    } else if (_wcsicmp(cls, L"ComboBox") == 0) {
        COMBOBOXINFO ci = {sizeof ci};
        if (GetComboBoxInfo(c, &ci) && ci.hwndList) {   // aufgeklappte Liste ebenfalls ohne runde Ecken
            const DWORD pref = 1;   // DWMWCP_DONOTROUND
            DwmSetWindowAttribute(ci.hwndList, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &pref, sizeof pref);
        }
        SetWindowSubclass(c, detail::combo_sub, 1, 0);
    }
    return c;
}

inline HFONT font_body() {
    static HFONT f = CreateFontW(-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    return f;
}
inline HFONT font_head() {
    static HFONT f = CreateFontW(-34, 0, 0, 0, FW_HEAVY, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    return f;
}

struct Dialog {
    const wchar_t* title = L"";
    const wchar_t* head = nullptr;      // große Überschrift (optional, dann ohne Symbol)
    std::wstring text;
    int icon = 0;                       // Icon-Ressource (32 px) links neben dem Text, 0 = keins
    const wchar_t* buttons[3] = {};     // Beschriftungen von links nach rechts; nullptr = weniger Knöpfe
    int ids[3] = {IDOK, IDCANCEL, IDNO};
    int def = 0;                        // Index des Standardknopfs (Eingabetaste)
    int cancel = 0;                     // Index, den X und Esc auslösen; -1 = Fenster lässt sich so nicht schließen
    const wchar_t* hide = nullptr;      // Text des Häkchens, nullptr = kein Häkchen
    bool hidden = false;                // Ergebnis: Häkchen gesetzt
    std::wstring copy;                  // markierbarer Text (schreibgeschützt), leer = keiner
    int width = 560;
};

// Zeilenumbruch nur an Leerzeichen, vorab als \n eingefügt. Grund: Bei ostasiatischer Systemsprache (z.B. ja-JP) bricht
// DrawText/STATIC auch mitten in Wörtern nach Umlauten um ("unterstü|tzt").
inline std::wstring wrap_text(HFONT f, const std::wstring& t, int width) {
    HDC dc = GetDC(nullptr);
    HGDIOBJ o = SelectObject(dc, f);
    auto w = [&](const std::wstring& s) { SIZE z = {}; GetTextExtentPoint32W(dc, s.c_str(), (int)s.size(), &z); return (int)z.cx; };
    std::wstring out, line;
    size_t i = 0;
    while (i <= t.size()) {
        const size_t nl = t.find(L'\n', i);
        const std::wstring para = t.substr(i, nl == std::wstring::npos ? std::wstring::npos : nl - i);
        line.clear();
        size_t p = 0;
        while (p < para.size()) {
            size_t sp = para.find(L' ', p);
            const std::wstring word = para.substr(p, sp == std::wstring::npos ? std::wstring::npos : sp - p);
            const std::wstring cand = line.empty() ? word : line + L" " + word;
            if (!line.empty() && w(cand) > width) { out += line + L"\n"; line = word; }
            else line = cand;
            if (sp == std::wstring::npos) break;
            p = sp + 1;
        }
        out += line;
        if (nl == std::wstring::npos) break;
        out += L"\n";
        i = nl + 1;
    }
    SelectObject(dc, o);
    ReleaseDC(nullptr, dc);
    return out;
}

namespace detail {
constexpr int ID_CHECK = 100, ID_CHECK_LABEL = 101, ID_COPY = 300;
struct State { Dialog* d; HWND owner, check; int result; bool done; };

inline void finish(HWND w, State* s, int id) {
    if (s->done) return;
    s->result = id;
    if (s->check) s->d->hidden = SendMessageW(s->check, BM_GETCHECK, 0, 0) == BST_CHECKED;
    if (s->owner) EnableWindow(s->owner, TRUE);   // vor dem Schließen, sonst springt Windows zu einem anderen Programm
    DestroyWindow(w);
}

inline LRESULT CALLBACK proc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    auto* s = (State*)GetWindowLongPtrW(w, GWLP_USERDATA);
    switch (m) {
    case WM_COMMAND: {
        if (!s || s->done) break;
        const int id = LOWORD(wp);
        if (id == ID_CHECK_LABEL && HIWORD(wp) == STN_CLICKED && s->check) {
            SendMessageW(s->check, BM_SETCHECK, SendMessageW(s->check, BM_GETCHECK, 0, 0) == BST_CHECKED ? BST_UNCHECKED : BST_CHECKED, 0);
            return 0;
        }
        for (int i = 0; i < 3; i++)
            if (s->d->buttons[i] && s->d->ids[i] == id) { finish(w, s, id); return 0; }
        if (id == IDCANCEL && s->d->cancel >= 0) finish(w, s, s->d->ids[s->d->cancel]);        // Esc
        else if (id == IDOK && s->d->buttons[s->d->def]) finish(w, s, s->d->ids[s->d->def]);   // Eingabetaste
        return 0;
    }
    case DM_GETDEFID:
        if (s) return MAKELRESULT(s->d->ids[s->d->def], DC_HASDEFID);
        break;
    case WM_CLOSE:
        if (s && s->d->cancel >= 0) finish(w, s, s->d->ids[s->d->cancel]);
        return 0;
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
        if (GetDlgCtrlID((HWND)lp) == ID_COPY) {   // schreibgeschütztes Feld: leicht abgesetzt
            SetTextColor((HDC)wp, theme.fg);
            SetBkColor((HDC)wp, theme.field_bg);
            return (LRESULT)theme.field;
        }
        SetBkMode((HDC)wp, TRANSPARENT);
        SetTextColor((HDC)wp, theme.fg);
        SetBkColor((HDC)wp, theme.bg);
        return (LRESULT)theme.brush;
    case WM_DRAWITEM:
        draw_button((DRAWITEMSTRUCT*)lp, font_body());
        return TRUE;
    case WM_ERASEBKGND: {
        RECT rc;
        GetClientRect(w, &rc);
        FillRect((HDC)wp, &rc, theme.brush ? theme.brush : (HBRUSH)GetStockObject(WHITE_BRUSH));
        return 1;
    }
    case WM_DESTROY:
        if (s) s->done = true;
        return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}

inline int text_height(HFONT f, const wchar_t* t, int width, UINT flags) {
    RECT r = {0, 0, width, 0};
    HDC dc = GetDC(nullptr);
    HGDIOBJ o = SelectObject(dc, f);
    DrawTextW(dc, t, -1, &r, DT_CALCRECT | DT_WORDBREAK | DT_EDITCONTROL | DT_NOPREFIX | flags);
    SelectObject(dc, o);
    ReleaseDC(nullptr, dc);
    return r.bottom;
}
inline int text_width(HFONT f, const wchar_t* t) {
    RECT r = {0, 0, 0, 0};
    HDC dc = GetDC(nullptr);
    HGDIOBJ o = SelectObject(dc, f);
    DrawTextW(dc, t, -1, &r, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dc, o);
    ReleaseDC(nullptr, dc);
    return r.right;
}
}  // namespace detail

// Zeigt das Fenster modal; liefert die ID des gewählten Knopfs
inline int show(HWND owner, Dialog& d) {
    using namespace detail;
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc = {};
        wc.lpfnWndProc = proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
        wc.lpszClassName = L"DivaDialog";
        RegisterClassW(&wc);
        reg = true;
    }
    if (!theme.brush) set_theme(system_prefers_dark());
    if (owner && !IsWindowVisible(owner)) owner = nullptr;
    HFONT body = font_body(), big = font_head();
    const int W = d.width, M = 32;
    const bool with_icon = d.icon && !d.head;
    const int tx = with_icon ? M + 32 + 16 : M, tw = W - tx - M;
    const std::wstring head = d.head ? wrap_text(big, d.head, W - 2 * M - 6) : L"";
    const std::wstring text = wrap_text(body, d.text, tw - 6);
    const int head_h = d.head ? text_height(big, head.c_str(), W - 2 * M, DT_CENTER) + 6 : 0;
    int text_h = d.text.empty() ? 0 : text_height(body, text.c_str(), tw, 0) + 4;
    if (with_icon) text_h = std::max(text_h, 34);
    int copy_h = 0;
    const std::wstring copy = d.copy.empty() ? L"" : wrap_text(body, d.copy, tw - 26);
    if (!d.copy.empty()) copy_h = std::min(text_height(body, copy.c_str(), tw - 16, 0) + 14, 160);
    int nb = 0, bw = 110;
    for (int i = 0; i < 3; i++)
        if (d.buttons[i]) { nb++; bw = std::max(bw, text_width(body, d.buttons[i]) + 36); }
    const int ch = 22 + (d.head ? head_h + 12 : 0) + text_h + (copy_h ? 12 + copy_h : 0) + (d.hide ? 12 + 24 : 0) + 22 + 34 + 18;
    const DWORD style = WS_CAPTION | WS_SYSMENU | WS_POPUP;
    RECT wr = {0, 0, W, ch};
    AdjustWindowRectEx(&wr, style, FALSE, WS_EX_DLGMODALFRAME);
    const int ww = wr.right - wr.left, wh = wr.bottom - wr.top;
    RECT pr = {};
    if (owner) GetWindowRect(owner, &pr);
    else SystemParametersInfoW(SPI_GETWORKAREA, 0, &pr, 0);
    const int x = std::max<int>(0, (pr.left + pr.right - ww) / 2), y = std::max<int>(0, (pr.top + pr.bottom - wh) / 2);
    HWND w = CreateWindowExW(WS_EX_DLGMODALFRAME | (owner ? 0 : WS_EX_APPWINDOW), L"DivaDialog", d.title, style, x, y, ww, wh, owner, nullptr,
                             GetModuleHandleW(nullptr), nullptr);
    if (!w) return d.buttons[d.def] ? d.ids[d.def] : IDOK;
    if (d.cancel < 0) EnableMenuItem(GetSystemMenu(w, FALSE), SC_CLOSE, MF_BYCOMMAND | MF_GRAYED);
    if (!owner) SendMessageW(w, WM_SETICON, ICON_BIG, (LPARAM)LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1)));
    dark_caption(w);
    State st = {&d, owner, nullptr, d.buttons[d.def] ? d.ids[d.def] : IDOK, false};
    SetWindowLongPtrW(w, GWLP_USERDATA, (LONG_PTR)&st);
    auto add = [&](const wchar_t* cls, const wchar_t* t, DWORD s, int cx, int cy, int cw, int chh, int id, HFONT f, DWORD ex = 0) {
        HWND c = CreateWindowExW(ex, cls, t, WS_CHILD | WS_VISIBLE | square_style(cls, s), cx, cy, cw, chh, w, (HMENU)(INT_PTR)id,
                                 GetModuleHandleW(nullptr), nullptr);
        SendMessageW(c, WM_SETFONT, (WPARAM)f, TRUE);
        return square(c, s);
    };
    int cy = 22;
    if (d.head) {
        add(L"STATIC", head.c_str(), SS_CENTER | SS_NOPREFIX | SS_EDITCONTROL, M, cy, W - 2 * M, head_h, 0, big);
        cy += head_h + 12;
    }
    if (with_icon) {
        HWND ic = add(L"STATIC", L"", SS_ICON, M, cy, 32, 32, 0, body);
        SendMessageW(ic, STM_SETICON, (WPARAM)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(d.icon), IMAGE_ICON, 32, 32, 0), 0);
    }
    if (!d.text.empty()) add(L"STATIC", text.c_str(), SS_NOPREFIX | SS_EDITCONTROL, tx, cy + (with_icon && text_h <= 40 ? 6 : 0), tw, text_h, 0, body);
    cy += text_h;
    if (copy_h) {
        cy += 12;
        std::wstring c;   // Zeilenumbrüche für das Edit-Feld als \r\n
        for (wchar_t ch2 : copy) {
            if (ch2 == L'\r') continue;
            if (ch2 == L'\n') c += L'\r';
            c += ch2;
        }
        HWND e = add(L"EDIT", c.c_str(), ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_TABSTOP | WS_BORDER | (copy_h >= 160 ? WS_VSCROLL : 0), tx,
                     cy, tw, copy_h, ID_COPY, body);
        SendMessageW(e, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(7, 7));
        if (theme.dark) SetWindowTheme(e, L"DarkMode_Explorer", nullptr);
        cy += copy_h;
    }
    if (d.hide) {
        cy += 12;
        st.check = add(L"BUTTON", L"", BS_AUTOCHECKBOX | WS_TABSTOP, tx, cy, 18, 24, ID_CHECK, body);
        add(L"STATIC", d.hide, SS_NOTIFY | SS_NOPREFIX, tx + 24, cy + 2, tw - 24, 22, ID_CHECK_LABEL, body);
        if (theme.dark) SetWindowTheme(st.check, L"DarkMode_Explorer", nullptr);
        cy += 24;
    }
    RECT cr;
    GetClientRect(w, &cr);
    const int row = nb * bw + (nb - 1) * 10;
    HWND first = nullptr;
    for (int i = 0, k = 0; i < 3; i++) {
        if (!d.buttons[i]) continue;
        const DWORD bs = i == d.def ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON;
        HWND b = add(L"BUTTON", d.buttons[i], bs | WS_TABSTOP, (cr.right - row) / 2 + k * (bw + 10), cr.bottom - 52, bw, 34, d.ids[i], body);
        if (i == d.def) first = b;
        k++;
    }
    if (owner) EnableWindow(owner, FALSE);
    ShowWindow(w, SW_SHOW);
    SetForegroundWindow(w);
    if (first) SetFocus(first);
    MSG m;
    while (!st.done) {
        const BOOL r = GetMessageW(&m, nullptr, 0, 0);
        if (r <= 0) { if (r == 0) PostQuitMessage((int)m.wParam); break; }
        if (!IsDialogMessageW(w, &m)) { TranslateMessage(&m); DispatchMessageW(&m); }
    }
    if (owner) { EnableWindow(owner, TRUE); SetForegroundWindow(owner); }
    return st.result;
}

// Testmodus: Fensterinhalt (client) oder ganzes Fenster als BMP speichern
inline bool save_window_bmp(HWND w, const std::wstring& file, bool client) {
    RECT rc;
    if (client) GetClientRect(w, &rc); else { GetWindowRect(w, &rc); OffsetRect(&rc, -rc.left, -rc.top); }
    const int W = rc.right, H = rc.bottom;
    HDC wdc = GetDC(w), mdc = CreateCompatibleDC(wdc);
    BITMAPINFO bi = {};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), W, -H, 1, 32, BI_RGB};
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(wdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(mdc, bmp);
    PrintWindow(w, mdc, (client ? PW_CLIENTONLY : 0) | 2 /* PW_RENDERFULLCONTENT */);
    SelectObject(mdc, old);
    bool ok = false;
    if (FILE* f = _wfopen(file.c_str(), L"wb")) {
        BITMAPFILEHEADER fh = {0x4D42, (DWORD)(sizeof fh + sizeof bi.bmiHeader + W * H * 4), 0, 0, (DWORD)(sizeof fh + sizeof bi.bmiHeader)};
        fwrite(&fh, sizeof fh, 1, f);
        fwrite(&bi.bmiHeader, sizeof bi.bmiHeader, 1, f);
        fwrite(bits, 4, (size_t)W * H, f);
        ok = fclose(f) == 0;
    }
    DeleteObject(bmp);
    DeleteDC(mdc);
    ReleaseDC(w, wdc);
    return ok;
}
}  // namespace ui
