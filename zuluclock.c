/*
 * Zulu Clock - a native Win32 dual clock showing local time and Zulu (UTC).
 * No runtime, no installer: a single self-contained .exe.
 *
 * Build (MinGW-w64):
 *   windres zuluclock.rc -O coff -o zuluclock_res.o
 *   gcc -O2 -s -static -municode -mwindows zuluclock.c zuluclock_res.o \
 *       -o ZuluClock.exe -luser32 -lgdi32 -ladvapi32 -ldwmapi
 *
 * Right-click (or keys H / S / T / C) for options.
 */
#ifndef UNICODE
#define UNICODE
#endif
#define _UNICODE
#define _WIN32_WINNT 0x0A00
#define WINVER 0x0A00
#include <windows.h>
#include <dwmapi.h>
#include <stdio.h>
#include <wchar.h>

#define APP_NAME   L"Zulu Clock"
#define REG_KEY    L"Software\\ZuluClock"
#define TIMER_ID   1
#define IDM_24H    101
#define IDM_SECS   102
#define IDM_TOP    103
#define IDM_COPY   104
#define IDM_ABOUT  105
#define IDM_EXIT   106

/* Colours (COLORREF is 0x00BBGGRR) */
#define C_LOCAL_BG  RGB(0x12,0x0d,0x0b)
#define C_LOCAL_INK RGB(0xf4,0xef,0xec)
#define C_LOCAL_MUT RGB(0xa9,0x9f,0x9a)
#define C_ZULU_BG   RGB(0xff,0x4a,0x1c)
#define C_ZULU_INK  RGB(0x12,0x0d,0x0b)
#define C_ZULU_MUT  RGB(0x4a,0x1a,0x0c)
#define C_FOOT_BG   RGB(0x0c,0x0c,0x0c)

static BOOL g_h24 = TRUE, g_secs = TRUE, g_top = FALSE;
static int  g_lastSec = -1;
static DWORD g_copiedUntil = 0;
static WCHAR g_copiedText[64];

static const WCHAR *WK[] = {L"Sun",L"Mon",L"Tue",L"Wed",L"Thu",L"Fri",L"Sat"};
static const WCHAR *MO[] = {L"Jan",L"Feb",L"Mar",L"Apr",L"May",L"Jun",
                            L"Jul",L"Aug",L"Sep",L"Oct",L"Nov",L"Dec"};
static const WCHAR *MOU[] = {L"JAN",L"FEB",L"MAR",L"APR",L"MAY",L"JUN",
                             L"JUL",L"AUG",L"SEP",L"OCT",L"NOV",L"DEC"};

/* ---------- settings (HKCU\Software\ZuluClock) ---------- */
static DWORD RegGet(const WCHAR *name, DWORD def) {
    HKEY k; DWORD v = def, sz = sizeof v, type;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, REG_KEY, 0, KEY_READ, &k) == ERROR_SUCCESS) {
        if (RegQueryValueExW(k, name, NULL, &type, (BYTE*)&v, &sz) != ERROR_SUCCESS || type != REG_DWORD) v = def;
        RegCloseKey(k);
    }
    return v;
}
static void RegPut(const WCHAR *name, DWORD v) {
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, REG_KEY, 0, NULL, 0, KEY_WRITE, NULL, &k, NULL) == ERROR_SUCCESS) {
        RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE*)&v, sizeof v);
        RegCloseKey(k);
    }
}
static void SaveSettings(void) {
    RegPut(L"Use24h", g_h24); RegPut(L"Seconds", g_secs); RegPut(L"OnTop", g_top);
}

/* ---------- time helpers ---------- */
static BOOL IsLeap(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }
static int DayOfYear(const SYSTEMTIME *t) {
    static const int cum[] = {0,31,59,90,120,151,181,212,243,273,304,334};
    int d = cum[t->wMonth - 1] + t->wDay;
    if (t->wMonth > 2 && IsLeap(t->wYear)) d++;
    return d;
}
/* Offset of local time from UTC in minutes (e.g. -360 for CST), and zone name */
static int LocalOffset(WCHAR *zoneName, int cch) {
    DYNAMIC_TIME_ZONE_INFORMATION tz;
    DWORD r = GetDynamicTimeZoneInformation(&tz);
    LONG bias = tz.Bias;
    const WCHAR *nm = tz.StandardName;
    if (r == TIME_ZONE_ID_DAYLIGHT) { bias += tz.DaylightBias; nm = tz.DaylightName; }
    else if (r == TIME_ZONE_ID_STANDARD) bias += tz.StandardBias;
    if (zoneName) lstrcpynW(zoneName, nm, cch);
    return -bias;
}
static void FormatOffset(int off, WCHAR *buf, int cch) {
    int a = off < 0 ? -off : off;
    swprintf(buf, cch, L"UTC%lc%02d:%02d", off < 0 ? 0x2212 : L'+', a / 60, a % 60);
}

/* ---------- drawing ---------- */
static HFONT MakeFont(int px, int weight, const WCHAR *face) {
    if (px < 6) px = 6;
    return CreateFontW(-px, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                       DEFAULT_PITCH | FF_SWISS, face);
}
static SIZE Measure(HDC dc, HFONT f, const WCHAR *s) {
    SIZE sz = {0, 0};
    HFONT old = SelectObject(dc, f);
    GetTextExtentPoint32W(dc, s, lstrlenW(s), &sz);
    SelectObject(dc, old);
    return sz;
}

typedef struct {
    const WCHAR *label, *digits, *suffix, *line1;
    COLORREF on, off;
} Panel;

/* ---------- seven-segment display ---------- */
#define SLANT 0.07
#define SS 3                       /* supersampling factor for smooth segment edges */
static const BYTE SEG[10] = {      /* bits: a b c d e f g  ->  0..6 */
    0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F
};
static double g_base; /* y of the digit baseline, for slant */
static void Poly(HDC dc, double (*pt)[2], int n) {
    POINT p[8];
    for (int i = 0; i < n; i++) {
        p[i].x = (LONG)(pt[i][0] + (g_base - pt[i][1]) * SLANT + 0.5);
        p[i].y = (LONG)(pt[i][1] + 0.5);
    }
    Polygon(dc, p, n);
}
static void HSeg(HDC dc, double x0, double x1, double yc, double t) {
    double g = t * 0.14, h = t / 2;
    double pt[6][2] = {{x0+g,yc},{x0+g+h,yc-h},{x1-g-h,yc-h},{x1-g,yc},{x1-g-h,yc+h},{x0+g+h,yc+h}};
    Poly(dc, pt, 6);
}
static void VSeg(HDC dc, double xc, double y0, double y1, double t) {
    double g = t * 0.14, h = t / 2;
    double pt[6][2] = {{xc,y0+g},{xc+h,y0+g+h},{xc+h,y1-g-h},{xc,y1-g},{xc-h,y1-g-h},{xc-h,y0+g+h}};
    Poly(dc, pt, 6);
}
static void Digit(HDC dc, double x, double y, double w, double hgt, double t, BYTE mask) {
    double l = x + t/2, r = x + w - t/2, top = y + t/2, mid = y + hgt/2, bot = y + hgt - t/2;
    if (mask & 0x01) HSeg(dc, l, r, top, t);
    if (mask & 0x02) VSeg(dc, r, top, mid, t);
    if (mask & 0x04) VSeg(dc, r, mid, bot, t);
    if (mask & 0x08) HSeg(dc, l, r, bot, t);
    if (mask & 0x10) VSeg(dc, l, mid, bot, t);
    if (mask & 0x20) VSeg(dc, l, top, mid, t);
    if (mask & 0x40) HSeg(dc, l, r, mid, t);
}
static void Dot(HDC dc, double cx, double cy, double t) {
    double h = t * 0.55;
    double pt[4][2] = {{cx-h,cy-h},{cx+h,cy-h},{cx+h,cy+h},{cx-h,cy+h}};
    Poly(dc, pt, 4);
}
/* Unit widths, as fractions of digit height H */
#define DW 0.54   /* digit width   */
#define DG 0.15   /* gap after a digit */
#define CW 0.26   /* colon cell    */
#define TH 0.125  /* segment thickness */
static double DigitsWidth(const WCHAR *s) {
    double w = 0;
    for (; *s; s++) w += (*s == L':') ? CW : DW + (s[1] && s[1] != L':' ? DG : 0);
    return w;
}
/* Draw a digit string ("07:53:12", " 7:53") with ghost segments. Spaces = unlit 8. */
static void DrawDigits(HDC dc, double x, double y, double H, const WCHAR *s, COLORREF on, COLORREF off) {
    double t = H * TH;
    HPEN np = SelectObject(dc, GetStockObject(NULL_PEN));
    HBRUSH bOn = CreateSolidBrush(on), bOff = CreateSolidBrush(off);
    g_base = y + H;
    for (; *s; s++) {
        if (*s == L':') {
            double cx = x + CW * H / 2;
            SelectObject(dc, bOn);
            Dot(dc, cx, y + H * 0.30, t); Dot(dc, cx, y + H * 0.72, t);
            x += CW * H;
            continue;
        }
        SelectObject(dc, bOff); Digit(dc, x, y, DW * H, H, t, 0x7F);
        if (*s >= L'0' && *s <= L'9') { SelectObject(dc, bOn); Digit(dc, x, y, DW * H, H, t, SEG[*s - L'0']); }
        x += DW * H + (s[1] && s[1] != L':' ? DG * H : 0);
    }
    SelectObject(dc, np);
    DeleteObject(bOn); DeleteObject(bOff);
}

#define C_PANEL   RGB(0x14,0x14,0x14)
#define C_WINDOW  RGB(0x06,0x06,0x06)
#define C_BEZEL   RGB(0x34,0x34,0x34)
#define C_LABEL   RGB(0x8c,0x88,0x84)
#define C_DATE    RGB(0xcf,0xcb,0xc7)
#define FACE      L"Bahnschrift"

static void DrawPanel(HDC dc, RECT r, const Panel *p, int dpi) {
    HBRUSH br = CreateSolidBrush(C_PANEL);
    FillRect(dc, &r, br); DeleteObject(br);

    int w = r.right - r.left, h = r.bottom - r.top;
    int pad = max(MulDiv(14, dpi, 96), MulDiv(min(w, h), 7, 100));
    int availW = w - 2 * pad;
    if (availW < 20) return;

    /* Suffix ("Z", "AM") width relative to H, measured at 100 px */
    double sufFrac = 0;
    if (p->suffix && *p->suffix) {
        HFONT f = MakeFont(34, FW_SEMIBOLD, FACE);
        sufFrac = (Measure(dc, f, p->suffix).cx + 10) / 100.0;
        DeleteObject(f);
    }
    double winPadF = 0.20;                         /* display-window padding, x H */
    double unitW = DigitsWidth(p->digits) + SLANT + (sufFrac > 0 ? 0.10 + sufFrac : 0) + 2 * winPadF;
    double H = availW / unitW;
    double capH = h * 0.42;
    if (H > capH) H = capH;

    int minSmall = MulDiv(11, dpi, 96);
    int labPx = min(MulDiv(17, dpi, 96), max(minSmall, (int)(H * 0.17)));
    int datPx = min(MulDiv(22, dpi, 96), max(minSmall, (int)(H * 0.21)));
    int lineLab = labPx * 14 / 10, lineDat = datPx * 14 / 10;
    int wpad = (int)(H * winPadF);
    int winW = (int)(unitW * H), winH = (int)H + 2 * wpad;
    int gap = max(MulDiv(6, dpi, 96), (int)(H * 0.10));
    int total = lineLab + gap + winH + gap + lineDat;
    int y = r.top + (h - total) / 2;
    int x = r.left + pad;

    /* Label */
    SetBkMode(dc, TRANSPARENT);
    SetTextAlign(dc, TA_LEFT | TA_TOP);
    HFONT fLab = MakeFont(labPx, FW_SEMIBOLD, FACE);
    HFONT o = SelectObject(dc, fLab);
    SetTextColor(dc, RGB(0xff,0xff,0xff));
    SetTextCharacterExtra(dc, labPx / 8);
    TextOutW(dc, x, y, p->label, lstrlenW(p->label));
    SetTextCharacterExtra(dc, 0);
    y += lineLab + gap;

    /* Display window (bezel) */
    RECT wr = { x, y, x + winW, y + winH };
    HBRUSH wb = CreateSolidBrush(C_WINDOW);
    HPEN pen = CreatePen(PS_SOLID, max(1, dpi / 96), C_BEZEL);
    HGDIOBJ ob = SelectObject(dc, wb), op = SelectObject(dc, pen);
    int rad = max(4, (int)(H * 0.08));
    RoundRect(dc, wr.left, wr.top, wr.right, wr.bottom, rad, rad);
    SelectObject(dc, ob); SelectObject(dc, op); DeleteObject(wb); DeleteObject(pen);

    /* Digits, drawn at SS x size and scaled down for anti-aliased edges */
    int dx = wr.left + wpad, dy = wr.top + wpad;
    int dW = (int)((DigitsWidth(p->digits) + SLANT) * H) + 2, dH = (int)H + 1;
    HDC ss = CreateCompatibleDC(dc);
    HBITMAP bm = CreateCompatibleBitmap(dc, dW * SS, dH * SS);
    HGDIOBJ obm = SelectObject(ss, bm);
    RECT all = {0, 0, dW * SS, dH * SS};
    HBRUSH bb = CreateSolidBrush(C_WINDOW); FillRect(ss, &all, bb); DeleteObject(bb);
    DrawDigits(ss, 0, 0, H * SS, p->digits, p->on, p->off);
    SetStretchBltMode(dc, HALFTONE); SetBrushOrgEx(dc, 0, 0, NULL);
    StretchBlt(dc, dx, dy, dW, dH, ss, 0, 0, dW * SS, dH * SS, SRCCOPY);
    SelectObject(ss, obm); DeleteObject(bm); DeleteDC(ss);

    /* Suffix, bottom-aligned with the digits */
    if (sufFrac > 0) {
        HFONT fs = MakeFont((int)(H * 0.34), FW_SEMIBOLD, FACE);
        SelectObject(dc, fs);
        SetTextColor(dc, p->on);
        SetTextAlign(dc, TA_LEFT | TA_BASELINE);
        TextOutW(dc, dx + (int)((DigitsWidth(p->digits) + SLANT + 0.10) * H), dy + (int)H, p->suffix, lstrlenW(p->suffix));
        SetTextAlign(dc, TA_LEFT | TA_TOP);
        SelectObject(dc, fLab); DeleteObject(fs);
    }
    y += winH + gap;

    /* Date */
    HFONT fDat = MakeFont(datPx, FW_NORMAL, FACE);
    SelectObject(dc, fDat); SetTextColor(dc, C_DATE);
    TextOutW(dc, x, y, p->line1, lstrlenW(p->line1));
    SelectObject(dc, o);
    DeleteObject(fLab); DeleteObject(fDat);
}

static void Paint(HWND hwnd, HDC dc) {
    RECT rc; GetClientRect(hwnd, &rc);
    int dpi = GetDpiForWindow(hwnd);
    int W = rc.right, H = rc.bottom;

    SYSTEMTIME lt, ut;
    GetLocalTime(&lt); GetSystemTime(&ut);
    int off = LocalOffset(NULL, 0);

    /* Local strings */
    WCHAR lBig[32], lSuf[4] = L"", lD[64];
    int hh = lt.wHour;
    if (!g_h24) { lstrcpyW(lSuf, hh < 12 ? L"AM" : L"PM"); hh %= 12; if (!hh) hh = 12; }
    if (g_secs) swprintf(lBig, 32, g_h24 ? L"%02d:%02d:%02d" : L"%2d:%02d:%02d", hh, lt.wMinute, lt.wSecond);
    else        swprintf(lBig, 32, g_h24 ? L"%02d:%02d" : L"%2d:%02d", hh, lt.wMinute);
    swprintf(lD, 64, L"%ls %d %ls %d", WK[lt.wDayOfWeek], lt.wDay, MO[lt.wMonth - 1], lt.wYear);

    /* Zulu strings */
    WCHAR zBig[32], zD[64];
    if (g_secs) swprintf(zBig, 32, L"%02d:%02d:%02d", ut.wHour, ut.wMinute, ut.wSecond);
    else        swprintf(zBig, 32, L"%02d:%02d", ut.wHour, ut.wMinute);
    swprintf(zD, 64, L"%ls %d %ls %d", WK[ut.wDayOfWeek], ut.wDay, MO[ut.wMonth - 1], ut.wYear);

    /* Footer */
    int footH = MulDiv(30, dpi, 96);
    if (H < footH * 4) footH = 0;
    int bodyH = H - footH;

    RECT rl, rz;
    if (W >= bodyH * 13 / 10) { /* side by side */
        rl = (RECT){0, 0, W / 2, bodyH};
        rz = (RECT){W / 2, 0, W, bodyH};
    } else {                    /* stacked */
        rl = (RECT){0, 0, W, bodyH / 2};
        rz = (RECT){0, bodyH / 2, W, bodyH};
    }
    Panel pl = { L"LOCAL", lBig, lSuf, lD, RGB(0xff,0xb0,0x00), RGB(0x2a,0x1e,0x04) };
    Panel pz = { L"ZULU  (UTC)", zBig, L"Z", zD, RGB(0xff,0x4a,0x1c), RGB(0x2c,0x10,0x09) };
    DrawPanel(dc, rl, &pl, dpi);
    DrawPanel(dc, rz, &pz, dpi);
    {   /* hairline divider between the two instruments */
        HBRUSH dv = CreateSolidBrush(RGB(0x2a,0x2a,0x2a));
        RECT d = rz; if (rz.left > 0) d.right = d.left + max(1, dpi / 96); else d.bottom = d.top + max(1, dpi / 96);
        FillRect(dc, &d, dv); DeleteObject(dv);
    }

    if (footH) {
        RECT rf = {0, bodyH, W, H};
        HBRUSH br = CreateSolidBrush(C_FOOT_BG); FillRect(dc, &rf, br); DeleteObject(br);
        WCHAR f[160];
        if (GetTickCount() < g_copiedUntil) {
            swprintf(f, 160, L"Copied %ls to the clipboard", g_copiedText);
        } else {
            int a = off < 0 ? -off : off;
            WCHAR diff[64];
            if (off == 0) lstrcpyW(diff, L"Local time is Zulu time");
            else if (a % 60) swprintf(diff, 64, L"Zulu is %d h %02d m %ls local", a / 60, a % 60, off < 0 ? L"ahead of" : L"behind");
            else swprintf(diff, 64, L"Zulu is %d h %ls local", a / 60, off < 0 ? L"ahead of" : L"behind");
            swprintf(f, 160, L"%ls    \x00B7    Right-click for options", diff);
        }
        HFONT ff = MakeFont(MulDiv(13, dpi, 96), FW_NORMAL, FACE);
        HFONT o = SelectObject(dc, ff);
        SetTextColor(dc, C_LABEL); SetBkMode(dc, TRANSPARENT);
        rf.left += MulDiv(14, dpi, 96); rf.right -= MulDiv(14, dpi, 96);
        DrawTextW(dc, f, -1, &rf, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        SelectObject(dc, o); DeleteObject(ff);
    }

    /* Taskbar shows Zulu time */
    WCHAR title[64];
    swprintf(title, 64, L"%02d:%02dZ \x00B7 " APP_NAME, ut.wHour, ut.wMinute);
    WCHAR cur[64]; GetWindowTextW(hwnd, cur, 64);
    if (lstrcmpW(cur, title)) SetWindowTextW(hwnd, title);
}

/* ---------- actions ---------- */
static void CopyZulu(HWND hwnd) {
    SYSTEMTIME ut; GetSystemTime(&ut);
    WCHAR s[64];
    swprintf(s, 64, L"%04d-%02d-%02d %02d:%02d:%02dZ", ut.wYear, ut.wMonth, ut.wDay, ut.wHour, ut.wMinute, ut.wSecond);
    if (!OpenClipboard(hwnd)) return;
    EmptyClipboard();
    size_t bytes = (lstrlenW(s) + 1) * sizeof(WCHAR);
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (hg) {
        memcpy(GlobalLock(hg), s, bytes); GlobalUnlock(hg);
        if (!SetClipboardData(CF_UNICODETEXT, hg)) GlobalFree(hg);
    }
    CloseClipboard();
    lstrcpynW(g_copiedText, s, 64);
    g_copiedUntil = GetTickCount() + 2000;
    InvalidateRect(hwnd, NULL, FALSE);
}
static void ApplyTopmost(HWND hwnd) {
    SetWindowPos(hwnd, g_top ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}
static void DoCommand(HWND hwnd, int id) {
    switch (id) {
    case IDM_24H:  g_h24 = !g_h24; break;
    case IDM_SECS: g_secs = !g_secs; break;
    case IDM_TOP:  g_top = !g_top; ApplyTopmost(hwnd); break;
    case IDM_COPY: CopyZulu(hwnd); return;
    case IDM_ABOUT:
        MessageBoxW(hwnd, L"Zulu Clock 1.1\n\nShows local time and Zulu (UTC) time.\n\n"
                    L"Keys:  H  12/24-hour local    S  seconds\n"
                    L"           T  always on top          C  copy Zulu time\n\n"
                    L"Settings are kept in HKCU\\Software\\ZuluClock.",
                    APP_NAME, MB_OK | MB_ICONINFORMATION);
        return;
    case IDM_EXIT: DestroyWindow(hwnd); return;
    default: return;
    }
    SaveSettings();
    InvalidateRect(hwnd, NULL, FALSE);
}
static void ShowMenu(HWND hwnd, int x, int y) {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING | (g_h24 ? MF_CHECKED : 0), IDM_24H,  L"24-hour local time\tH");
    AppendMenuW(m, MF_STRING | (g_secs ? MF_CHECKED : 0), IDM_SECS, L"Show seconds\tS");
    AppendMenuW(m, MF_STRING | (g_top ? MF_CHECKED : 0), IDM_TOP,  L"Always on top\tT");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, IDM_COPY, L"Copy Zulu time\tC");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, IDM_ABOUT, L"About");
    AppendMenuW(m, MF_STRING, IDM_EXIT,  L"Exit");
    SetForegroundWindow(hwnd);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, x, y, 0, hwnd, NULL);
    DestroyMenu(m);
    if (cmd) DoCommand(hwnd, cmd);
}

/* ---------- window ---------- */
static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        BOOL dark = TRUE;
        DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
        SetTimer(hwnd, TIMER_ID, 100, NULL);
        return 0;
    }
    case WM_TIMER: {
        SYSTEMTIME t; GetSystemTime(&t);
        static BOOL wasCopied = FALSE;
        BOOL copied = GetTickCount() < g_copiedUntil;
        if (t.wSecond != g_lastSec || copied != wasCopied) {
            g_lastSec = t.wSecond; wasCopied = copied;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(hwnd, &ps);
        RECT rc; GetClientRect(hwnd, &rc);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, max(rc.right, 1), max(rc.bottom, 1));
        HGDIOBJ ob = SelectObject(mem, bmp);
        Paint(hwnd, mem);
        BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, ob); DeleteObject(bmp); DeleteDC(mem);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_SIZE: InvalidateRect(hwnd, NULL, FALSE); return 0;
    case WM_DPICHANGED: {
        RECT *r = (RECT*)lp;
        SetWindowPos(hwnd, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_GETMINMAXINFO: {
        MINMAXINFO *mm = (MINMAXINFO*)lp;
        int dpi = GetDpiForWindow(hwnd); if (!dpi) dpi = 96;
        mm->ptMinTrackSize.x = MulDiv(260, dpi, 96);
        mm->ptMinTrackSize.y = MulDiv(180, dpi, 96);
        return 0;
    }
    case WM_CONTEXTMENU: {
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        if (x == -1 && y == -1) { POINT pt = {20, 20}; ClientToScreen(hwnd, &pt); x = pt.x; y = pt.y; }
        ShowMenu(hwnd, x, y);
        return 0;
    }
    case WM_CHAR:
        switch (towlower((wint_t)wp)) {
        case L'h': DoCommand(hwnd, IDM_24H); break;
        case L's': DoCommand(hwnd, IDM_SECS); break;
        case L't': DoCommand(hwnd, IDM_TOP); break;
        case L'c': DoCommand(hwnd, IDM_COPY); break;
        }
        return 0;
    case WM_KEYDOWN:
        if (wp == 'C' && (GetKeyState(VK_CONTROL) & 0x8000)) { CopyZulu(hwnd); return 0; }
        break;
    case WM_TIMECHANGE:
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    case WM_DESTROY: {
        WINDOWPLACEMENT wpl = { sizeof wpl };
        if (GetWindowPlacement(hwnd, &wpl)) {
            RECT r = wpl.rcNormalPosition;
            RegPut(L"X", (DWORD)r.left); RegPut(L"Y", (DWORD)r.top);
            RegPut(L"W", (DWORD)(r.right - r.left)); RegPut(L"H", (DWORD)(r.bottom - r.top));
            RegPut(L"Saved", 1);
        }
        SaveSettings();
        KillTimer(hwnd, TIMER_ID);
        PostQuitMessage(0);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE hPrev, PWSTR cmd, int show) {
    (void)hPrev; (void)cmd;
    /* Only one copy at a time: bring the existing window forward instead. */
    HANDLE mtx = CreateMutexW(NULL, TRUE, L"ZuluClock.SingleInstance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND other = FindWindowW(L"ZuluClockWnd", NULL);
        if (other) { ShowWindow(other, SW_RESTORE); SetForegroundWindow(other); }
        return 0;
    }

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    g_h24  = RegGet(L"Use24h", 1) != 0;
    g_secs = RegGet(L"Seconds", 1) != 0;
    g_top  = RegGet(L"OnTop", 0) != 0;

    WNDCLASSEXW wc = { sizeof wc };
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(1));
    wc.hIconSm = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                   GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.lpszClassName = L"ZuluClockWnd";
    RegisterClassExW(&wc);

    /* Default size scaled to the primary monitor's DPI; restore saved placement if still on-screen. */
    HDC sdc = GetDC(NULL); int dpi = GetDeviceCaps(sdc, LOGPIXELSX); ReleaseDC(NULL, sdc);
    int x = CW_USEDEFAULT, y = CW_USEDEFAULT, w = MulDiv(760, dpi, 96), h = MulDiv(300, dpi, 96);
    if (RegGet(L"Saved", 0)) {
        RECT r = { (int)RegGet(L"X", 0), (int)RegGet(L"Y", 0), 0, 0 };
        r.right = r.left + (int)RegGet(L"W", w); r.bottom = r.top + (int)RegGet(L"H", h);
        if (MonitorFromRect(&r, MONITOR_DEFAULTTONULL) && r.right - r.left > 100 && r.bottom - r.top > 80) {
            x = r.left; y = r.top; w = r.right - r.left; h = r.bottom - r.top;
        }
    }

    HWND hwnd = CreateWindowExW(g_top ? WS_EX_TOPMOST : 0, wc.lpszClassName, APP_NAME,
                                WS_OVERLAPPEDWINDOW, x, y, w, h, NULL, NULL, hInst, NULL);
    if (!hwnd) return 1;
    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);

    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
    if (mtx) CloseHandle(mtx);
    return 0;
}
