#define UNICODE
#define _UNICODE

#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <gdiplus.h>

#include <string>
#include <vector>
#include <fstream>

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "shell32.lib")

static const wchar_t* kWndClass = L"MindraChatLogWnd";
static const wchar_t* kTitle    = L"Mindra";

static HWND gHwndMain = NULL;
static HWND gChatView = NULL;
static HWND gChatIn   = NULL;
static HWND gLogView  = NULL;

static int  gSplitterX = 520;
static bool gDraggingSplitter = false;

struct ChromeState {
    PROCESS_INFORMATION pi;
    HWND hwnd;
    std::wstring chromeExe;
    std::wstring userDataDir;
    std::wstring lastUrl;
    DWORD lastPid;
    int debugPort;
    ChromeState() : hwnd(NULL), lastPid(0), debugPort(9222) { ZeroMemory(&pi, sizeof(pi)); }
};
static ChromeState gChrome;

static ULONG_PTR gGdiToken = 0;

// ---- utilities
static std::wstring exe_dir() {
    wchar_t buf[MAX_PATH] = {0};
    GetModuleFileNameW(NULL, buf, MAX_PATH);
    std::wstring p = buf;
    size_t pos = p.find_last_of(L"\\/");
    if (pos != std::wstring::npos) p = p.substr(0, pos);
    return p;
}
static std::wstring join_path(const std::wstring& a, const std::wstring& b) {
    if (a.empty()) return b;
    if (a.back() == L'\\' || a.back() == L'/') return a + b;
    return a + L"\\" + b;
}
static bool file_exists(const std::wstring& path) {
    DWORD a = GetFileAttributesW(path.c_str());
    return (a != INVALID_FILE_ATTRIBUTES) && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
static bool ensure_dir_recursive(const std::wstring& path) {
    if (path.empty()) return false;
    DWORD a = GetFileAttributesW(path.c_str());
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) return true;

    size_t pos = path.find_last_of(L"\\/");
    if (pos != std::wstring::npos) {
        std::wstring parent = path.substr(0, pos);
        if (!parent.empty() && !ensure_dir_recursive(parent)) return false;
    }
    if (CreateDirectoryW(path.c_str(), NULL)) return true;
    DWORD e = GetLastError();
    return e == ERROR_ALREADY_EXISTS;
}
static std::wstring now_stamp() {
    SYSTEMTIME st; GetLocalTime(&st);
    wchar_t b[64];
    wsprintfW(b, L"%04d%02d%02d_%02d%02d%02d_%03d",
              st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    return b;
}
static RECT primary_workarea() {
    RECT r = {0,0,1280,720};
    HMONITOR mon = MonitorFromWindow(GetDesktopWindow(), MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi;
    ZeroMemory(&mi, sizeof(mi));
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(mon, &mi)) r = mi.rcWork;
    return r;
}

static void append_text(HWND hEdit, const std::wstring& line) {
    if (!hEdit) return;
    int len = GetWindowTextLengthW(hEdit);
    SendMessageW(hEdit, EM_SETSEL, (WPARAM)len, (LPARAM)len);
    std::wstring s = line;
    s += L"\r\n";
    SendMessageW(hEdit, EM_REPLACESEL, FALSE, (LPARAM)s.c_str());
    SendMessageW(hEdit, EM_SCROLLCARET, 0, 0);
}

static void log_line(const std::wstring& s) {
    append_text(gLogView, s);
    std::wofstream f(join_path(exe_dir(), L"mindra_ui.log").c_str(), std::ios::app);
    if (f) f << s << L"\n";
}

static void chat_line(const std::wstring& s) {
    append_text(gChatView, s);
    std::wofstream f(join_path(exe_dir(), L"mindra_chat.log").c_str(), std::ios::app);
    if (f) f << s << L"\n";
}

static std::wstring trim(const std::wstring& in) {
    size_t a = 0;
    while (a < in.size() && (in[a] == L' ' || in[a] == L'\t' || in[a] == L'\r' || in[a] == L'\n')) a++;
    size_t b = in.size();
    while (b > a && (in[b-1] == L' ' || in[b-1] == L'\t' || in[b-1] == L'\r' || in[b-1] == L'\n')) b--;
    return in.substr(a, b - a);
}

static bool starts_with(const std::wstring& s, const std::wstring& prefix) {
    if (s.size() < prefix.size()) return false;
    return s.compare(0, prefix.size(), prefix) == 0;
}

static std::vector<std::wstring> split_ws(const std::wstring& s) {
    std::vector<std::wstring> out;
    std::wstring cur;
    for (size_t i = 0; i < s.size(); ++i) {
        wchar_t c = s[i];
        if (c == L' ' || c == L'\t') {
            if (!cur.empty()) { out.push_back(cur); cur.clear(); }
        } else {
            cur.push_back(c);
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

static std::wstring normalize_url(const std::wstring& raw) {
    std::wstring u = trim(raw);
    if (u.empty()) return u;
    if (starts_with(u, L"http://") || starts_with(u, L"https://") || starts_with(u, L"chrome://") ||
        starts_with(u, L"about:") || starts_with(u, L"edge://")) {
        return u;
    }
    return L"https://" + u;
}

static std::wstring find_chrome_exe_guess() {
    wchar_t* localAppData = 0; size_t sz = 0;
    _wdupenv_s(&localAppData, &sz, L"LOCALAPPDATA");
    if (localAppData) {
        std::wstring p = localAppData; free(localAppData);
        std::wstring c1 = join_path(join_path(p, L"Google\\Chrome\\Application"), L"chrome.exe");
        if (file_exists(c1)) return c1;
    }
    wchar_t* pf = 0; sz = 0;
    _wdupenv_s(&pf, &sz, L"PROGRAMFILES");
    if (pf) {
        std::wstring p = pf; free(pf);
        std::wstring c2 = join_path(join_path(p, L"Google\\Chrome\\Application"), L"chrome.exe");
        if (file_exists(c2)) return c2;
    }
    wchar_t* pf86 = 0; sz = 0;
    _wdupenv_s(&pf86, &sz, L"PROGRAMFILES(X86)");
    if (pf86) {
        std::wstring p = pf86; free(pf86);
        std::wstring c3 = join_path(join_path(p, L"Google\\Chrome\\Application"), L"chrome.exe");
        if (file_exists(c3)) return c3;
    }
    return L"";
}

// ---- Chrome window handle by PID
struct FindWindowByPidCtx {
    DWORD pid;
    HWND hwndFound;
};
static BOOL CALLBACK enum_windows_by_pid(HWND hwnd, LPARAM lParam) {
    FindWindowByPidCtx* ctx = (FindWindowByPidCtx*)lParam;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != ctx->pid) return TRUE;
    if (!IsWindowVisible(hwnd)) return TRUE;

    HWND owner = GetWindow(hwnd, GW_OWNER);
    if (owner != NULL) return TRUE;

    RECT rc;
    GetWindowRect(hwnd, &rc);
    if ((rc.right - rc.left) < 200 || (rc.bottom - rc.top) < 200) return TRUE;

    ctx->hwndFound = hwnd;
    return FALSE;
}
static HWND wait_for_window_by_pid(DWORD pid, int timeoutMs) {
    DWORD start = GetTickCount();
    while ((int)(GetTickCount() - start) < timeoutMs) {
        FindWindowByPidCtx ctx;
        ctx.pid = pid;
        ctx.hwndFound = NULL;
        EnumWindows(enum_windows_by_pid, (LPARAM)&ctx);
        if (ctx.hwndFound) return ctx.hwndFound;
        Sleep(120);
    }
    return NULL;
}

static bool chrome_running() {
    if (!gChrome.pi.hProcess) return false;
    DWORD code = 0;
    if (!GetExitCodeProcess(gChrome.pi.hProcess, &code)) return false;
    return code == STILL_ACTIVE;
}

static void chrome_clear() {
    gChrome.hwnd = NULL;
    gChrome.lastPid = 0;
    gChrome.userDataDir.clear();
    if (gChrome.pi.hThread) { CloseHandle(gChrome.pi.hThread); gChrome.pi.hThread = NULL; }
    if (gChrome.pi.hProcess) { CloseHandle(gChrome.pi.hProcess); gChrome.pi.hProcess = NULL; }
    ZeroMemory(&gChrome.pi, sizeof(gChrome.pi));
}

static bool chrome_start_with_url(const std::wstring& urlNormalized) {
    if (chrome_running()) {
        log_line(L"INFO: Chrome already running.");
        return true;
    }

    std::wstring chromeExe = gChrome.chromeExe;
    if (chromeExe.empty()) chromeExe = find_chrome_exe_guess();
    if (chromeExe.empty() || !file_exists(chromeExe)) {
        log_line(L"ERR: chrome.exe not found.");
        return false;
    }
    gChrome.chromeExe = chromeExe;

    std::wstring profileBase = join_path(exe_dir(), L"chrome_profile_ai");
    ensure_dir_recursive(profileBase);
    std::wstring profileDir = join_path(profileBase, now_stamp());
    ensure_dir_recursive(profileDir);
    gChrome.userDataDir = profileDir;
    gChrome.lastUrl = urlNormalized;

    std::wstring cmd = L"\"" + chromeExe + L"\"";
    cmd += L" --remote-debugging-port=" + std::to_wstring(gChrome.debugPort);
    cmd += L" --user-data-dir=\"" + profileDir + L"\"";
    cmd += L" --remote-allow-origins=*";
    cmd += L" --no-first-run --no-default-browser-check";
    cmd += L" \"" + urlNormalized + L"\"";

    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);

    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(L'\0');

    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));

    BOOL ok = CreateProcessW(NULL, buf.data(), NULL, NULL, FALSE,
                             CREATE_NEW_PROCESS_GROUP, NULL, NULL, &si, &pi);
    if (!ok) {
        log_line(L"ERR: failed to launch Chrome.");
        return false;
    }

    gChrome.pi = pi;
    gChrome.lastPid = pi.dwProcessId;

    log_line(L"INFO: Chrome launched. pid=" + std::to_wstring(gChrome.lastPid));
    WaitForInputIdle(gChrome.pi.hProcess, 6000);

    gChrome.hwnd = wait_for_window_by_pid(gChrome.lastPid, 15000);
    if (!gChrome.hwnd) log_line(L"WARN: Chrome window not found yet.");
    else log_line(L"INFO: Chrome hwnd found.");

    return true;
}

static bool chrome_ensure_running_default() {
    if (chrome_running()) return true;
    log_line(L"INFO: Chrome not running, starting...");
    return chrome_start_with_url(L"about:blank");
}

// ---- FIX: open new tab in OUR Chrome instance (profile) by passing --user-data-dir
static bool chrome_new_tab_in_our_instance(const std::wstring& urlNormalized) {
    std::wstring chromeExe = gChrome.chromeExe;
    if (chromeExe.empty()) chromeExe = find_chrome_exe_guess();
    if (chromeExe.empty() || !file_exists(chromeExe)) {
        log_line(L"ERR: chrome.exe not found.");
        return false;
    }
    gChrome.chromeExe = chromeExe;

    if (gChrome.userDataDir.empty()) {
        log_line(L"WARN: userDataDir is empty. falling back to ShellExecute (may open default Chrome).");
        HINSTANCE r = ShellExecuteW(NULL, L"open", urlNormalized.c_str(), NULL, NULL, SW_SHOWNORMAL);
        if ((INT_PTR)r <= 32) {
            log_line(L"ERR: ShellExecute failed for url.");
            return false;
        }
        log_line(L"INFO: ShellExecute open url ok.");
        return true;
    }

    std::wstring cmd = L"\"" + chromeExe + L"\"";
    cmd += L" --user-data-dir=\"" + gChrome.userDataDir + L"\"";
    cmd += L" --new-tab \"" + urlNormalized + L"\"";

    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(L'\0');

    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);

    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));

    BOOL ok = CreateProcessW(NULL, buf.data(), NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi);
    if (!ok) {
        log_line(L"ERR: failed to request new tab for our instance.");
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    log_line(L"INFO: requested new tab (our profile): " + urlNormalized);
    return true;
}

static void chrome_show() {
    if (!chrome_running()) { log_line(L"WARN: Chrome not running."); return; }
    if (!gChrome.hwnd) gChrome.hwnd = wait_for_window_by_pid(gChrome.lastPid, 2000);
    if (!gChrome.hwnd) { log_line(L"WARN: Chrome hwnd not found."); return; }
    ShowWindow(gChrome.hwnd, SW_SHOW);
    ShowWindow(gChrome.hwnd, SW_RESTORE);
    SetForegroundWindow(gChrome.hwnd);
    log_line(L"INFO: Chrome shown.");
}

static void chrome_hide() {
    if (!chrome_running()) { log_line(L"WARN: Chrome not running."); return; }
    if (!gChrome.hwnd) gChrome.hwnd = wait_for_window_by_pid(gChrome.lastPid, 2000);
    if (!gChrome.hwnd) { log_line(L"WARN: Chrome hwnd not found."); return; }
    ShowWindow(gChrome.hwnd, SW_MINIMIZE);
    log_line(L"INFO: Chrome minimized.");
}

static void chrome_close() {
    if (!chrome_running()) { log_line(L"INFO: Chrome already stopped."); chrome_clear(); return; }
    if (!gChrome.hwnd) gChrome.hwnd = wait_for_window_by_pid(gChrome.lastPid, 2000);

    if (gChrome.hwnd) {
        PostMessageW(gChrome.hwnd, WM_CLOSE, 0, 0);
        log_line(L"INFO: Sent WM_CLOSE to Chrome.");
    } else {
        log_line(L"WARN: Chrome hwnd not found, will terminate if needed.");
    }

    DWORD start = GetTickCount();
    while ((int)(GetTickCount() - start) < 3000) {
        if (!chrome_running()) break;
        Sleep(100);
    }

    if (chrome_running()) {
        TerminateProcess(gChrome.pi.hProcess, 0);
        log_line(L"WARN: TerminateProcess used.");
    } else {
        log_line(L"INFO: Chrome exited.");
    }

    chrome_clear();
}

static void snap_windows() {
    if (!chrome_running()) { log_line(L"WARN: Chrome not running."); return; }
    if (!gChrome.hwnd) gChrome.hwnd = wait_for_window_by_pid(gChrome.lastPid, 2000);
    if (!gChrome.hwnd) { log_line(L"WARN: Chrome hwnd not found."); return; }

    RECT wa = primary_workarea();
    int W = wa.right - wa.left;
    int H = wa.bottom - wa.top;

    int leftW = (W * 65) / 100;
    int rightW = W - leftW;

    SetWindowPos(gHwndMain, NULL, wa.left + leftW, wa.top, rightW, H, SWP_NOZORDER | SWP_SHOWWINDOW);
    SetWindowPos(gChrome.hwnd, NULL, wa.left, wa.top, leftW, H, SWP_NOZORDER | SWP_SHOWWINDOW);

    log_line(L"INFO: snapped (left=Chrome, right=Mindra).");
}

static void status_report() {
    std::wstring s = L"STATUS: ";
    s += chrome_running() ? L"running" : L"stopped";
    if (chrome_running()) {
        s += L", pid=" + std::to_wstring(gChrome.lastPid);
        s += (gChrome.hwnd ? L", hwnd=ok" : L", hwnd=none");
        s += L", port=" + std::to_wstring(gChrome.debugPort);
        if (!gChrome.userDataDir.empty()) s += L", profile=" + gChrome.userDataDir;
        if (!gChrome.lastUrl.empty()) s += L", last=" + gChrome.lastUrl;
    }
    log_line(s);
}

// ---- Screenshot (PrintWindow -> PNG)
static int get_encoder_clsid(const WCHAR* format, CLSID* pClsid) {
    UINT num = 0, size = 0;
    Gdiplus::GetImageEncodersSize(&num, &size);
    if (size == 0) return -1;

    std::vector<BYTE> buf(size);
    Gdiplus::ImageCodecInfo* pInfo = (Gdiplus::ImageCodecInfo*)buf.data();
    Gdiplus::GetImageEncoders(num, size, pInfo);

    for (UINT j = 0; j < num; ++j) {
        if (wcscmp(pInfo[j].MimeType, format) == 0) {
            *pClsid = pInfo[j].Clsid;
            return (int)j;
        }
    }
    return -1;
}

static bool capture_window_png(HWND hwnd, const std::wstring& outPath) {
    if (!hwnd) return false;

    RECT rc;
    GetWindowRect(hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return false;

    HDC hdcScreen = GetDC(NULL);
    HDC hdcMem = CreateCompatibleDC(hdcScreen);
    HBITMAP hbmp = CreateCompatibleBitmap(hdcScreen, w, h);
    if (!hbmp) {
        DeleteDC(hdcMem);
        ReleaseDC(NULL, hdcScreen);
        return false;
    }
    HGDIOBJ old = SelectObject(hdcMem, hbmp);

    BOOL ok = PrintWindow(hwnd, hdcMem, PW_RENDERFULLCONTENT);
    if (!ok) {
        BitBlt(hdcMem, 0, 0, w, h, hdcScreen, rc.left, rc.top, SRCCOPY);
    }

    SelectObject(hdcMem, old);
    DeleteDC(hdcMem);
    ReleaseDC(NULL, hdcScreen);

    Gdiplus::Bitmap bmp(hbmp, NULL);
    DeleteObject(hbmp);

    CLSID clsid;
    if (get_encoder_clsid(L"image/png", &clsid) < 0) return false;

    return bmp.Save(outPath.c_str(), &clsid, NULL) == Gdiplus::Ok;
}

static void chrome_shot() {
    if (!chrome_running()) { log_line(L"WARN: Chrome not running."); return; }
    if (!gChrome.hwnd) gChrome.hwnd = wait_for_window_by_pid(gChrome.lastPid, 2000);
    if (!gChrome.hwnd) { log_line(L"WARN: Chrome hwnd not found."); return; }

    std::wstring outPng = join_path(exe_dir(), L"screenshot.png");
    if (capture_window_png(gChrome.hwnd, outPng)) log_line(L"OK: saved screenshot.png");
    else log_line(L"ERR: screenshot failed (DRM may block or window not visible).");
}

// ---- UI
static void create_child_edits(HWND hwnd) {
    HFONT font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);

    gChatView = CreateWindowExW(
        WS_EX_CLIENTEDGE, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | ES_LEFT | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | WS_VSCROLL,
        0, 0, 100, 100, hwnd, (HMENU)101, GetModuleHandleW(NULL), NULL
    );
    SendMessageW(gChatView, WM_SETFONT, (WPARAM)font, TRUE);

    gChatIn = CreateWindowExW(
        WS_EX_CLIENTEDGE, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | ES_LEFT | ES_AUTOHSCROLL,
        0, 0, 100, 24, hwnd, (HMENU)102, GetModuleHandleW(NULL), NULL
    );
    SendMessageW(gChatIn, WM_SETFONT, (WPARAM)font, TRUE);

    gLogView = CreateWindowExW(
        WS_EX_CLIENTEDGE, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | ES_LEFT | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | WS_VSCROLL,
        0, 0, 100, 100, hwnd, (HMENU)103, GetModuleHandleW(NULL), NULL
    );
    SendMessageW(gLogView, WM_SETFONT, (WPARAM)font, TRUE);

    SetFocus(gChatIn);

    chat_line(L"[mindra] /help でコマンド一覧");
    log_line(L"INFO: Mindra UI ready.");
}

static void layout_children(HWND hwnd) {
    RECT rc;
    GetClientRect(hwnd, &rc);

    int pad = 10;
    int inputH = 26;
    int splitterW = 6;

    int W = rc.right - rc.left;
    int H = rc.bottom - rc.top;

    int minLeft = 240;
    int minRight = 220;
    if (gSplitterX < minLeft) gSplitterX = minLeft;
    if (gSplitterX > W - minRight) gSplitterX = W - minRight;

    int leftX = pad;
    int leftW = gSplitterX - pad - splitterW/2;

    int rightX = gSplitterX + splitterW/2;
    int rightW = W - rightX - pad;

    int topY = pad;
    int chatViewH = H - pad*2 - inputH - 6;

    MoveWindow(gChatView, leftX, topY, leftW, chatViewH, TRUE);
    MoveWindow(gChatIn,   leftX, topY + chatViewH + 6, leftW, inputH, TRUE);
    MoveWindow(gLogView,  rightX, topY, rightW, H - pad*2, TRUE);

    InvalidateRect(hwnd, NULL, TRUE);
}

static void draw_splitter(HDC hdc, HWND hwnd) {
    RECT rc;
    GetClientRect(hwnd, &rc);

    int pad = 10;
    int splitterW = 6;
    RECT s;
    s.left = gSplitterX - splitterW/2;
    s.right = gSplitterX + splitterW/2;
    s.top = pad;
    s.bottom = rc.bottom - pad;

    HBRUSH br = CreateSolidBrush(RGB(210, 210, 210));
    FillRect(hdc, &s, br);
    DeleteObject(br);
}

// ---- Commands
static void show_help() {
    chat_line(L"[mindra] Commands:");
    chat_line(L"  /open [url]    : start Chrome (url optional; default about:blank)");
    chat_line(L"  /url <url>     : open url in a new tab (our profile; auto-start if needed)");
    chat_line(L"  /show          : show Chrome");
    chat_line(L"  /hide          : minimize Chrome");
    chat_line(L"  /close         : close Chrome");
    chat_line(L"  /snap          : snap (left=Chrome, right=Mindra)");
    chat_line(L"  /shot          : save screenshot.png");
    chat_line(L"  /status        : show status");
    chat_line(L"  /help          : this help");
}

static void handle_command(const std::wstring& line) {
    std::wstring t = trim(line);
    if (t.empty()) return;

    if (t == L"/help") { show_help(); return; }
    if (t == L"/status") { status_report(); return; }
    if (t == L"/show") { chrome_show(); return; }
    if (t == L"/hide") { chrome_hide(); return; }
    if (t == L"/close") { chrome_close(); return; }
    if (t == L"/snap") { snap_windows(); return; }
    if (t == L"/shot") { chrome_shot(); return; }

    if (starts_with(t, L"/open")) {
        auto parts = split_ws(t);
        std::wstring url = L"about:blank";
        if (parts.size() >= 2) url = normalize_url(parts[1]);
        if (url.empty()) url = L"about:blank";

        if (chrome_start_with_url(url)) {
            chrome_show();
            snap_windows();
        }
        return;
    }

    if (starts_with(t, L"/url")) {
        auto parts = split_ws(t);
        if (parts.size() < 2) {
            chat_line(L"[mindra] usage: /url <url>");
            return;
        }
        std::wstring url = normalize_url(parts[1]);
        if (url.empty()) {
            chat_line(L"[mindra] invalid url");
            return;
        }

        if (!chrome_running()) {
            if (!chrome_ensure_running_default()) return;
            chrome_show();
            snap_windows();
        }

        if (chrome_new_tab_in_our_instance(url)) {
            gChrome.lastUrl = url;
            chrome_show();
        }
        return;
    }

    chat_line(L"[mindra] unknown command. try /help");
}

static void handle_chat_submit() {
    wchar_t buf[4096] = {0};
    GetWindowTextW(gChatIn, buf, 4096);
    std::wstring s = trim(buf);
    SetWindowTextW(gChatIn, L"");
    if (s.empty()) return;

    chat_line(L"> " + s);

    if (!s.empty() && s[0] == L'/') {
        handle_command(s);
    } else {
        log_line(L"INFO: received text (not executed): " + s);
        chat_line(L"[mindra] (v0.1) コマンドは / で始めてね。例: /url amazon.com");
    }
}

static WNDPROC gOrigChatInProc = NULL;
static LRESULT CALLBACK ChatInProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_KEYDOWN && wParam == VK_RETURN) {
        handle_chat_submit();
        return 0;
    }
    return CallWindowProcW(gOrigChatInProc, hwnd, msg, wParam, lParam);
}

// ---- Main window
static void on_close_all() {
    chrome_close();
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE: {
        gHwndMain = hwnd;
        std::wofstream(join_path(exe_dir(), L"mindra_ui.log").c_str(), std::ios::trunc);
        std::wofstream(join_path(exe_dir(), L"mindra_chat.log").c_str(), std::ios::trunc);

        create_child_edits(hwnd);
        gOrigChatInProc = (WNDPROC)SetWindowLongPtrW(gChatIn, GWLP_WNDPROC, (LONG_PTR)ChatInProc);
        return 0;
    }
    case WM_SIZE:
        layout_children(hwnd);
        return 0;

    case WM_LBUTTONDOWN: {
        int x = GET_X_LPARAM(lParam);
        int splitterW = 6;
        RECT rc;
        GetClientRect(hwnd, &rc);
        RECT hit = { gSplitterX - splitterW/2, 10, gSplitterX + splitterW/2, rc.bottom - 10 };
        if (x >= hit.left && x <= hit.right) {
            gDraggingSplitter = true;
            SetCapture(hwnd);
            return 0;
        }
        break;
    }
    case WM_MOUSEMOVE:
        if (gDraggingSplitter) {
            gSplitterX = GET_X_LPARAM(lParam);
            layout_children(hwnd);
            return 0;
        } else {
            int x = GET_X_LPARAM(lParam);
            int splitterW = 6;
            RECT rc;
            GetClientRect(hwnd, &rc);
            RECT hit = { gSplitterX - splitterW/2, 10, gSplitterX + splitterW/2, rc.bottom - 10 };
            if (x >= hit.left && x <= hit.right) {
                SetCursor(LoadCursor(NULL, IDC_SIZEWE));
                return 0;
            }
        }
        break;

    case WM_LBUTTONUP:
        if (gDraggingSplitter) {
            gDraggingSplitter = false;
            ReleaseCapture();
            return 0;
        }
        break;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        draw_splitter(hdc, hwnd);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_KEYDOWN:
        if (wParam == VK_F5) { snap_windows(); return 0; }
        if (wParam == VK_ESCAPE) { PostMessageW(hwnd, WM_CLOSE, 0, 0); return 0; }
        break;

    case WM_CLOSE:
        on_close_all();
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

int APIENTRY wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int nCmdShow) {
    Gdiplus::GdiplusStartupInput gdiplusStartupInput;
    if (Gdiplus::GdiplusStartup(&gGdiToken, &gdiplusStartupInput, NULL) != Gdiplus::Ok) {
        MessageBoxW(NULL, L"GDI+ init failed.", kTitle, MB_OK | MB_ICONERROR);
        return 1;
    }

    WNDCLASSW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = kWndClass;

    if (!RegisterClassW(&wc)) {
        MessageBoxW(NULL, L"RegisterClass failed.", kTitle, MB_OK | MB_ICONERROR);
        return 2;
    }

    HWND hwnd = CreateWindowExW(
        0, kWndClass, kTitle,
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 980, 620,
        NULL, NULL, hInst, NULL
    );
    if (!hwnd) {
        MessageBoxW(NULL, L"CreateWindow failed.", kTitle, MB_OK | MB_ICONERROR);
        return 3;
    }

    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (gGdiToken) {
        Gdiplus::GdiplusShutdown(gGdiToken);
        gGdiToken = 0;
    }
    return (int)msg.wParam;
}
