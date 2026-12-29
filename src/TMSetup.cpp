// TMSetup.cpp —— TMJitter 一键安装/卸载程序
//
// 设计目标：把原来「解压 → 手工复制 7 个文件 → 右键切皮肤 → 手动拉起」的五步，
// 压成「双击一次」。所有文件都编译进本 exe（见 scripts/gen-payload.py），
// 因此不需要旁边还有别的文件，也不会因为中文目录名在解压时被写坏而失效。
//
// 编译：
//   zig c++ -target x86_64-windows-gnu -O2 -Wl,--subsystem,windows -o bin/TMJitterSetup.exe build/payload.cpp src/TMSetup.cpp -luser32 -lgdi32 -lshell32 -ladvapi32 -lole32
//
// 行为：
//   1. 自动定位 TrafficMonitor 目录（运行中的进程 → 常见安装位置 → 扫描各盘）；
//      找不到就把内置的 V1.86 x64 便携包解压到 Program Files\TrafficMonitor（不可写则用
//      %LOCALAPPDATA%\Programs\TrafficMonitor），因此机器上没有 TM 也能一键装完；
//   2. 只在确实需要时才请求管理员权限（目标目录不可写 / TrafficMonitor 无法结束）；
//   3. 结束旧实例 → 写入 7 个文件 → 改 config.ini（切皮肤、开 CPU/内存、关皮肤自动适配、
//      必要时把皮肤位置上移让 82 单位高的双层面板留在屏幕内）；TM 若被设为「保存配置到
//      AppData 目录」，%APPDATA%\TrafficMonitor\config.ini 同步改写（v0.7.0）→
//      登记开机自启 → 启动 TM；
//      自启走「最高权限的计划任务」启动 TrafficMonitor，而不是 Run 项直接起 TMGraph：
//      Run 项拿不到管理员权限，会让叠加层被 UIPI 挡在皮肤之下（v0.6.1 的柱子消失）。
//   4. 等插件把 TMGraph.exe 拉起（拉不起来就自己拉），并确认叠加层窗口真的出现；
//   5. TMJitterSetup.exe --uninstall 反向清理。

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "TMPayload.h"

#define SKIN_DIR      L"皮肤11-抖动"
#define SKIN_FALLBACK L"皮肤11"
#define APP_TITLE     L"TMJitter 安装程序 v0.7.1"

static wchar_t g_tmDir[MAX_PATH] = L"";
static wchar_t g_exePath[MAX_PATH] = L"";
static wchar_t g_targetDir[MAX_PATH] = L"";   // --target：强制安装目录（可不存在）
static bool    g_uninstall = false;
static bool    g_quiet = false;
static bool    g_elevatedArg = false;
static bool    g_freshInstall = false;        // 本次由内置包新部署了 TrafficMonitor
static bool    g_noStart = false;             // --no-start：只写文件，不启动/重启 TM
static bool    g_noAutostart = false;         // --no-autostart：不碰计划任务（离线验证 / 测试用）
static HWND    g_ui = nullptr;
static HWND    g_status = nullptr;
static HFONT   g_font = nullptr;
static wchar_t g_log[4096] = L"";
static bool    g_failed = false;

// ---------------------------------------------------------------------------
// 界面
// ---------------------------------------------------------------------------
static int GetDpi()
{
    typedef UINT (WINAPI* PFN_GetDpiForSystem)();
    static PFN_GetDpiForSystem pfn = nullptr;
    static bool tried = false;
    if (!tried)
    {
        tried = true;
        HMODULE u = GetModuleHandleW(L"user32.dll");
        if (u) pfn = (PFN_GetDpiForSystem)(void*)GetProcAddress(u, "GetDpiForSystem");
    }
    if (pfn) return (int)pfn();
    HDC dc = GetDC(nullptr);
    int dpi = dc ? GetDeviceCaps(dc, LOGPIXELSX) : 96;
    if (dc) ReleaseDC(nullptr, dc);
    return dpi ? dpi : 96;
}

static void Pump()
{
    MSG m;
    while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE))
    {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}

static void WriteLog(const wchar_t* line)
{
    if (!g_tmDir[0]) return;
    static bool opened = false;
    static bool disabled = false;
    if (disabled) return;
    wchar_t path[MAX_PATH];
    wsprintfW(path, L"%s\\TMJitterSetup.log", g_tmDir);
    HANDLE h = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) { disabled = true; return; }
    if (!opened)
    {
        opened = true;
        const char* bom = "\xEF\xBB\xBF";
        DWORD w = 0;
        if (GetFileSize(h, nullptr) == 0) WriteFile(h, bom, 3, &w, nullptr);
        SYSTEMTIME st;
        GetLocalTime(&st);
        char head[96];
        int n = wsprintfA(head, "\r\n==== TMJitterSetup %04d-%02d-%02d %02d:%02d:%02d ====\r\n",
                          st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        DWORD wr = 0;
        WriteFile(h, head, (DWORD)n, &wr, nullptr);
    }
    char utf8[2048];
    int n = WideCharToMultiByte(CP_UTF8, 0, line, -1, utf8, sizeof(utf8) - 1, nullptr, nullptr);
    if (n > 1)
    {
        utf8[n - 1] = '\n';
        DWORD w = 0;
        WriteFile(h, utf8, (DWORD)n, &w, nullptr);
    }
    CloseHandle(h);
}

static void UiLog(const wchar_t* line)
{
    WriteLog(line);
    if (!g_ui || !g_status) return;
    int len = (int)wcslen(g_log);
    int room = (int)(sizeof(g_log) / sizeof(g_log[0])) - len - 4;
    if (room > 4)
    {
        lstrcpynW(g_log + len, line, room);
        len += (int)wcslen(g_log + len);
        lstrcpynW(g_log + len, L"\r\n", room);
    }
    SetWindowTextW(g_status, g_log);
    UpdateWindow(g_status);
    Pump();
}

static void UiFmt(const wchar_t* fmt, ...)
{
    wchar_t buf[1024];
    va_list ap;
    va_start(ap, fmt);
    wvsprintfW(buf, fmt, ap);
    va_end(ap);
    UiLog(buf);
}

static LRESULT CALLBACK UiProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_TIMER:
        KillTimer(h, 1);
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        g_ui = nullptr;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static void CreateUi(HINSTANCE hInst)
{
    if (g_quiet) return;
    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = UiProc;
    wc.hInstance = hInst;
    wc.hIcon = LoadIconW(nullptr, (LPCWSTR)IDI_APPLICATION);
    wc.hCursor = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = L"TMJitterSetupWnd";
    RegisterClassExW(&wc);

    int dpi = GetDpi();
    int w = MulDiv(620, dpi, 96), h = MulDiv(430, dpi, 96);
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    g_ui = CreateWindowExW(WS_EX_APPWINDOW, L"TMJitterSetupWnd", APP_TITLE,
                           WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
                           (sw - w) / 2, (sh - h) / 2, w, h,
                           nullptr, nullptr, hInst, nullptr);
    if (!g_ui) return;

    g_font = CreateFontW(-MulDiv(10, dpi, 96) - 1, 0, 0, 0, FW_NORMAL, 0, 0, 0,
                         DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                         CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    g_status = CreateWindowExW(0, L"STATIC", L"",
                               WS_CHILD | WS_VISIBLE | SS_LEFT,
                               MulDiv(18, dpi, 96), MulDiv(16, dpi, 96),
                               w - MulDiv(36, dpi, 96), h - MulDiv(50, dpi, 96),
                               g_ui, nullptr, hInst, nullptr);
    if (g_status && g_font) SendMessageW(g_status, WM_SETFONT, (WPARAM)g_font, TRUE);
    ShowWindow(g_ui, SW_SHOWNORMAL);
    UpdateWindow(g_ui);
    Pump();
}

// ---------------------------------------------------------------------------
// 进程 / 窗口
// ---------------------------------------------------------------------------
static bool FindProcPid(const wchar_t* exeName, DWORD* pid)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe;
    pe.dwSize = sizeof(pe);
    bool ok = false;
    if (Process32FirstW(snap, &pe))
    {
        do
        {
            if (_wcsicmp(pe.szExeFile, exeName) == 0) { *pid = pe.th32ProcessID; ok = true; break; }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return ok;
}

static bool ProcPath(DWORD pid, wchar_t* out, int cch)
{
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    DWORD n = (DWORD)cch;
    bool ok = QueryFullProcessImageNameW(h, 0, out, &n) != 0;
    CloseHandle(h);
    return ok;
}

static bool CanTerminate(const wchar_t* exeName)
{
    DWORD pid;
    if (!FindProcPid(exeName, &pid)) return true;
    HANDLE h = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    CloseHandle(h);
    return true;
}

static bool KillExe(const wchar_t* exeName)
{
    for (int i = 0; i < 6; i++)
    {
        DWORD pid = 0;
        if (!FindProcPid(exeName, &pid)) return true;
        HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
        if (!h) return false;
        TerminateProcess(h, 0);
        WaitForSingleObject(h, 4000);
        CloseHandle(h);
        Sleep(150);
    }
    DWORD still = 0;
    return !FindProcPid(exeName, &still);   // 尽力而为
}

struct WndFind { const wchar_t* prefix; int minW; int minH; HWND hit; };

static BOOL CALLBACK WndFindProc(HWND h, LPARAM lp)
{
    WndFind* f = (WndFind*)lp;
    wchar_t cls[128] = L"";
    GetClassNameW(h, cls, 128);
    if (wcsncmp(cls, f->prefix, wcslen(f->prefix)) != 0) return TRUE;
    if (!IsWindowVisible(h)) return TRUE;
    RECT r;
    if (!GetWindowRect(h, &r)) return TRUE;
    if (r.right - r.left < f->minW || r.bottom - r.top < f->minH) return TRUE;
    f->hit = h;
    return FALSE;
}

static HWND FindWndByPrefix(const wchar_t* prefix, int minW, int minH)
{
    WndFind f;
    f.prefix = prefix; f.minW = minW; f.minH = minH; f.hit = nullptr;
    EnumWindows(WndFindProc, (LPARAM)&f);
    return f.hit;
}

// ---------------------------------------------------------------------------
// 目录定位
// ---------------------------------------------------------------------------
static bool DirHasTm(const wchar_t* dir)
{
    if (!dir || !dir[0]) return false;
    wchar_t p[MAX_PATH];
    wsprintfW(p, L"%s\\TrafficMonitor.exe", dir);
    DWORD a = GetFileAttributesW(p);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static bool TryDir(const wchar_t* dir)
{
    if (!DirHasTm(dir)) return false;
    lstrcpynW(g_tmDir, dir, MAX_PATH);
    return true;
}

static bool ScanRootForTm(const wchar_t* root)
{
    wchar_t pat[MAX_PATH];
    wsprintfW(pat, L"%s\\TrafficMonitor*", root);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    do
    {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        wchar_t cand[MAX_PATH], inner[MAX_PATH];
        wsprintfW(cand, L"%s\\%s", root, fd.cFileName);
        wsprintfW(inner, L"%s\\TrafficMonitor", cand);
        if (TryDir(cand) || TryDir(inner)) { found = true; break; }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return found;
}

static bool AutoFindTm()
{
    DWORD pid;
    wchar_t exe[MAX_PATH];
    if (FindProcPid(L"TrafficMonitor.exe", &pid) && ProcPath(pid, exe, MAX_PATH))
    {
        wchar_t* s = wcsrchr(exe, L'\\');
        if (s) { *s = L'\0'; if (TryDir(exe)) return true; }
    }

    wchar_t buf[MAX_PATH];
    if (TryDir(g_exePath)) return true;      // 安装包被放进 TM 目录

    struct { const wchar_t* env; const wchar_t* sub; } cands[] = {
        { L"ProgramFiles",     L"TrafficMonitor" },
        { L"ProgramFiles(x86)",L"TrafficMonitor" },
        { L"LOCALAPPDATA",     L"TrafficMonitor" },
        { L"APPDATA",          L"TrafficMonitor" },
        { L"ProgramData",      L"TrafficMonitor" },
    };
    for (int i = 0; i < (int)(sizeof(cands) / sizeof(cands[0])); i++)
    {
        wchar_t base[MAX_PATH];
        if (!GetEnvironmentVariableW(cands[i].env, base, MAX_PATH)) continue;
        wsprintfW(buf, L"%s\\%s", base, cands[i].sub);
        if (TryDir(buf)) return true;
    }

    const wchar_t* home = L"";
    wchar_t homeBuf[MAX_PATH];
    if (GetEnvironmentVariableW(L"USERPROFILE", homeBuf, MAX_PATH)) home = homeBuf;
    const wchar_t* subs[] = { L"Desktop", L"Downloads", L"Documents" };
    for (int i = 0; i < 3; i++)
    {
        wsprintfW(buf, L"%s\\%s\\TrafficMonitor", home, subs[i]);
        if (TryDir(buf)) return true;
    }

    DWORD drives = GetLogicalDrives();
    for (int d = 0; d < 26; d++)
    {
        if (!(drives & (1u << d))) continue;
        wchar_t root[8];
        wsprintfW(root, L"%c:\\", (wchar_t)(L'A' + d));
        if (GetDriveTypeW(root) != DRIVE_FIXED) continue;
        if (ScanRootForTm(root)) return true;
    }
    return false;
}

static bool PickDir()
{
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    BROWSEINFOW bi;
    ZeroMemory(&bi, sizeof(bi));
    bi.lpszTitle = L"没有自动找到 TrafficMonitor，请选择 TrafficMonitor.exe 所在的文件夹";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    LPITEMIDLIST idl = SHBrowseForFolderW(&bi);
    bool ok = false;
    if (idl)
    {
        wchar_t p[MAX_PATH];
        if (SHGetPathFromIDListW(idl, p) && DirHasTm(p))
        {
            lstrcpynW(g_tmDir, p, MAX_PATH);
            ok = true;
        }
        CoTaskMemFree(idl);
    }
    CoUninitialize();
    return ok;
}

// ---------------------------------------------------------------------------
// 文件写入
// ---------------------------------------------------------------------------
static void NormalizeSlashes(wchar_t* s)
{
    for (; *s; s++) if (*s == L'/') *s = L'\\';
}

static bool EnsureParent(const wchar_t* fullPath)
{
    wchar_t tmp[MAX_PATH];
    lstrcpynW(tmp, fullPath, MAX_PATH);
    wchar_t* last = wcsrchr(tmp, L'\\');
    if (!last) return true;
    *last = L'\0';

    for (wchar_t* p = tmp; *p; p++)
    {
        if (*p == L'\\' && p != tmp && *(p - 1) != L':')
        {
            wchar_t save = *p;
            *p = L'\0';
            CreateDirectoryW(tmp, nullptr);
            *p = save;
        }
    }
    CreateDirectoryW(tmp, nullptr);
    DWORD a = GetFileAttributesW(tmp);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static bool WritePayloadFile(const TMPayloadEntry& e, wchar_t* err, int cch)
{
    wchar_t rel[MAX_PATH];
    if (!MultiByteToWideChar(CP_UTF8, 0, e.name_utf8, -1, rel, MAX_PATH)) return false;
    NormalizeSlashes(rel);

    wchar_t full[MAX_PATH];
    wsprintfW(full, L"%s\\%s", g_tmDir, rel);

    if (e.keep_if_exists && GetFileAttributesW(full) != INVALID_FILE_ATTRIBUTES)
    {
        UiFmt(L"  · 保留已有配置 %s", rel);
        return true;
    }
    if (!EnsureParent(full))
    {
        wsprintfW(err, L"无法创建目录：%s", full);
        return false;
    }
    HANDLE h = CreateFileW(full, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
    {
        wsprintfW(err, L"写入失败（%lu）：%s", GetLastError(), full);
        return false;
    }
    DWORD written = 0;
    BOOL ok = WriteFile(h, e.data, e.size, &written, nullptr);
    CloseHandle(h);
    if (!ok || written != e.size)
    {
        wsprintfW(err, L"写入不完整：%s", full);
        return false;
    }
    UiFmt(L"  · %s", rel);
    return true;
}

static bool WriteAllPayload(wchar_t* err, int cch)
{
    for (int i = 0; i < kPayloadCount; i++)
        if (!WritePayloadFile(kPayloadTable[i], err, cch)) return false;
    return true;
}

// ---------------------------------------------------------------------------
// 内置 TrafficMonitor（V1.86 x64 便携包，以 RCDATA 资源形式编进本 exe）
// 目标：机器上什么都没有时，双击一次也能得到完整悬浮窗。
// 许可证：Anti-996 License v1.0，第 1 条要求随每个再分发副本附带原文，故解压后写 LICENSE-TrafficMonitor.txt。
// ---------------------------------------------------------------------------
static bool LoadRcData(const wchar_t* name, const unsigned char** data, DWORD* size)
{
    HRSRC r = FindResourceW(nullptr, name, MAKEINTRESOURCEW(10));   // 10 = RT_RCDATA
    if (!r) return false;
    HGLOBAL g = LoadResource(nullptr, r);
    if (!g) return false;
    *data = (const unsigned char*)LockResource(g);
    *size = SizeofResource(nullptr, r);
    return *data != nullptr && *size != 0;
}

static bool CreateDirRecursive(const wchar_t* dir)
{
    wchar_t probe[MAX_PATH];
    wsprintfW(probe, L"%s\\~", dir);
    return EnsureParent(probe);
}

static void DeleteTree(const wchar_t* dir)
{
    wchar_t pat[MAX_PATH];
    wsprintfW(pat, L"%s\\*", dir);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h != INVALID_HANDLE_VALUE)
    {
        do
        {
            if (!lstrcmpW(fd.cFileName, L".") || !lstrcmpW(fd.cFileName, L"..")) continue;
            wchar_t s[MAX_PATH];
            wsprintfW(s, L"%s\\%s", dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            {
                DeleteTree(s);
            }
            else
            {
                SetFileAttributesW(s, FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(s);
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir);
}

static bool CopyTree(const wchar_t* src, const wchar_t* dst)
{
    if (!CreateDirRecursive(dst)) return false;
    wchar_t pat[MAX_PATH];
    wsprintfW(pat, L"%s\\*", src);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool ok = true;
    do
    {
        if (!lstrcmpW(fd.cFileName, L".") || !lstrcmpW(fd.cFileName, L"..")) continue;
        wchar_t s[MAX_PATH], d[MAX_PATH];
        wsprintfW(s, L"%s\\%s", src, fd.cFileName);
        wsprintfW(d, L"%s\\%s", dst, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        {
            if (!CopyTree(s, d)) ok = false;
        }
        else if (!CopyFileW(s, d, FALSE))
        {
            ok = false;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return ok;
}

static bool RunHidden(const wchar_t* cmd)
{
    wchar_t buf[1024];
    lstrcpynW(buf, cmd, 1024);
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    if (!CreateProcessW(nullptr, buf, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return false;
    WaitForSingleObject(pi.hProcess, 120000);
    DWORD rc = 1;
    GetExitCodeProcess(pi.hProcess, &rc);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return rc == 0;
}

static void WriteBundleLicense(const wchar_t* dir)
{
    const unsigned char* data = nullptr;
    DWORD size = 0;
    if (!LoadRcData(L"TMLICENSE", &data, &size)) return;
    wchar_t p[MAX_PATH];
    wsprintfW(p, L"%s\\LICENSE-TrafficMonitor.txt", dir);
    HANDLE h = CreateFileW(p, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD wr = 0;
    WriteFile(h, data, size, &wr, nullptr);
    CloseHandle(h);
}

// 解压内置 zip 到 targetDir（zip 内是单个 TrafficMonitor\ 目录，这里把它摊平）
static bool ExtractBundleTo(const wchar_t* targetDir, wchar_t* err, int cch)
{
    const unsigned char* zip = nullptr;
    DWORD zsize = 0;
    if (!LoadRcData(L"TMZIP", &zip, &zsize))
    {
        wsprintfW(err, L"内置 TrafficMonitor 包读取失败（exe 资源缺失，请重新下载安装包）");
        return false;
    }

    wchar_t sys[MAX_PATH];
    if (!GetSystemDirectoryW(sys, MAX_PATH))
    {
        wsprintfW(err, L"取不到 System32 路径");
        return false;
    }

    wchar_t temp[MAX_PATH];
    if (!GetTempPathW(MAX_PATH, temp)) lstrcpynW(temp, L"C:\\Windows\\Temp\\", MAX_PATH);
    wchar_t tmpZip[MAX_PATH], tmpDir[MAX_PATH];
    wsprintfW(tmpZip, L"%sTMJitter_TM186.zip", temp);
    wsprintfW(tmpDir, L"%sTMJitter_TM186", temp);

    HANDLE h = CreateFileW(tmpZip, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
    {
        wsprintfW(err, L"无法写入临时文件：%s", tmpZip);
        return false;
    }
    DWORD wr = 0;
    BOOL wok = WriteFile(h, zip, zsize, &wr, nullptr);
    CloseHandle(h);
    if (!wok || wr != zsize)
    {
        wsprintfW(err, L"临时文件写入不完整：%s", tmpZip);
        return false;
    }

    DeleteTree(tmpDir);
    CreateDirRecursive(tmpDir);

    wchar_t inner[MAX_PATH];
    wsprintfW(inner, L"%s\\TrafficMonitor", tmpDir);

    // 首选 Windows 自带的 bsdtar（Win10 1803+），失败再退回 PowerShell Expand-Archive
    wchar_t cmd[1024];
    wsprintfW(cmd, L"\"%s\\tar.exe\" -xf \"%s\" -C \"%s\"", sys, tmpZip, tmpDir);
    RunHidden(cmd);
    if (!DirHasTm(inner))
    {
        wsprintfW(cmd, L"\"%s\\WindowsPowerShell\\v1.0\\powershell.exe\" -NoProfile -ExecutionPolicy Bypass "
                       L"-Command \"Expand-Archive -LiteralPath '%s' -DestinationPath '%s' -Force\"",
                  sys, tmpZip, tmpDir);
        RunHidden(cmd);
    }
    if (!DirHasTm(inner))
    {
        wsprintfW(err, L"解压内置 TrafficMonitor 失败（tar 与 PowerShell 都未成功）");
        DeleteTree(tmpDir);
        DeleteFileW(tmpZip);
        return false;
    }

    if (!CreateDirRecursive(targetDir) || !CopyTree(inner, targetDir) || !DirHasTm(targetDir))
    {
        wsprintfW(err, L"复制 TrafficMonitor 到 %s 失败", targetDir);
        DeleteTree(tmpDir);
        DeleteFileW(tmpZip);
        return false;
    }

    WriteBundleLicense(targetDir);
    DeleteTree(tmpDir);
    DeleteFileW(tmpZip);
    UiFmt(L"  · 已解压内置 TrafficMonitor V1.86 x64 到 %s", targetDir);
    return true;
}

static bool ChooseBundleTarget(wchar_t* err, int cch)
{
    if (g_targetDir[0])
    {
        if (!ExtractBundleTo(g_targetDir, err, cch)) return false;
        lstrcpynW(g_tmDir, g_targetDir, MAX_PATH);
        return true;
    }

    wchar_t pf[MAX_PATH];
    if (GetEnvironmentVariableW(L"ProgramFiles", pf, MAX_PATH))
    {
        wchar_t cand[MAX_PATH];
        wsprintfW(cand, L"%s\\TrafficMonitor", pf);
        if (ExtractBundleTo(cand, err, cch)) { lstrcpynW(g_tmDir, cand, MAX_PATH); return true; }
        UiFmt(L"  · Program Files 不可写（%s），改用用户目录", pf);
    }

    wchar_t la[MAX_PATH];
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", la, MAX_PATH))
    {
        wchar_t cand[MAX_PATH];
        wsprintfW(cand, L"%s\\Programs\\TrafficMonitor", la);
        if (ExtractBundleTo(cand, err, cch)) { lstrcpynW(g_tmDir, cand, MAX_PATH); return true; }
    }
    return false;
}

static bool RunningTmInDir(const wchar_t* dir)
{
    DWORD pid;
    wchar_t exe[MAX_PATH];
    if (!FindProcPid(L"TrafficMonitor.exe", &pid)) return false;
    if (!ProcPath(pid, exe, MAX_PATH)) return false;
    wchar_t* s = wcsrchr(exe, L'\\');
    if (!s) return false;
    *s = L'\0';
    return lstrcmpiW(exe, dir) == 0;
}

// ---------------------------------------------------------------------------
// config.ini 处理（字节级，保留 UTF-8 BOM，绝不交给 WritePrivateProfileString 破坏中文）
// ---------------------------------------------------------------------------
static bool KeyIs(const char* line, const char* key)
{
    while (*line == ' ' || *line == '\t') line++;
    size_t n = strlen(key);
    if (strncmp(line, key, n) != 0) return false;
    const char* p = line + n;
    while (*p == ' ' || *p == '\t') p++;
    return *p == '=';
}

struct Buf { char* data; size_t len; size_t cap; };

static void BufApp(Buf* b, const char* s, size_t n)
{
    if (b->len + n + 1 > b->cap) n = (b->cap > b->len + 1) ? (b->cap - b->len - 1) : 0;
    if (n) memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = 0;
}

static void BufLine(Buf* b, const char* s, size_t n)
{
    BufApp(b, s, n);
    BufApp(b, "\r\n", 2);
}

// ---------------------------------------------------------------------------
// TrafficMonitor 可能读两份 config.ini 里的哪一份，由 程序目录\global_cfg.ini 的
// [config] portable_mode 决定（就是 TM 设置里的「配置文件保存位置」）：
//   portable_mode = 1（或缺省）→ <TM 目录>\config.ini
//   portable_mode = 0          → %APPDATA%\TrafficMonitor\config.ini
// v0.6.2 及以前只改程序目录那份：一旦 TM 被切到 AppData 模式，那边仍是出厂默认的
// 「皮肤11」+ 关 CPU/内存，本组件设置的皮肤/显示项等于没生效 —— 开机后看到的是
// 默认皮肤11（90×41 单层）被按 200 宽定位的叠加层盖掉半截（v0.7.0 修的"开机长歪"）。
// ---------------------------------------------------------------------------
static bool TmConfigInAppData(const wchar_t* tmDir)
{
    wchar_t g[MAX_PATH];
    wsprintfW(g, L"%s\\global_cfg.ini", tmDir);
    HANDLE f = CreateFileW(g, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;   // 没有该文件 = 便携默认
    // 手写解析，不用 GetPrivateProfileIntW：该文件带 UTF-8 BOM，profile API 认不出 [config] 段。
    char buf[1024] = "";
    DWORD rd = 0;
    ReadFile(f, buf, sizeof(buf) - 1, &rd, nullptr);
    CloseHandle(f);
    buf[rd] = 0;
    const char* p = buf;
    if (rd >= 3 && (unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) p += 3;
    bool inCfg = false;
    while (*p)
    {
        const char* s = p;
        while (*p && *p != '\r' && *p != '\n') p++;
        size_t len = (size_t)(p - s);
        while (*p == '\r' || *p == '\n') p++;
        while (len && (*s == ' ' || *s == '\t')) { s++; len--; }
        if (len && s[0] == '[')
        {
            inCfg = (len >= 8 && strncmp(s, "[config]", 8) == 0);
            continue;
        }
        if (inCfg && len > 14 && strncmp(s, "portable_mode", 13) == 0)
        {
            const char* q = s + 13;
            while (*q == ' ' || *q == '\t') q++;
            if (*q == '=')
            {
                q++;
                while (*q == ' ' || *q == '\t') q++;
                // TM 自己写的是 "true" / "false"；也兼容 1 / 0。true/1 = 便携（程序目录），
                // 其余（false / 0 / 空）= 配置放 AppData。
                return !(*q == '1' || *q == 't' || *q == 'T');
            }
        }
    }
    return false;
}

static bool AppDataConfigPath(wchar_t* out)
{
    wchar_t ad[MAX_PATH] = L"";
    if (!GetEnvironmentVariableW(L"APPDATA", ad, MAX_PATH)) return false;
    wsprintfW(out, L"%s\\TrafficMonitor\\config.ini", ad);
    return true;
}

// 改一份 config.ini：切皮肤 / 开 CPU 内存 / 关自动适配 / 收回越界位置。
// label 只用于界面与日志，说明改的是哪一份。
static bool PatchConfigFile(const wchar_t* path, const wchar_t* bak,
                            const wchar_t* label, wchar_t* err, int cch)
{
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE)
    {
        wsprintfW(err, L"找不到 %s（TrafficMonitor 是否真的在这个目录？）", path);
        return false;
    }
    DWORD size = GetFileSize(f, nullptr);
    if (size == INVALID_FILE_SIZE || size > 1024 * 1024) { CloseHandle(f); wsprintfW(err, L"config.ini 过大或读取失败"); return false; }
    char* in = (char*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size + 8);
    DWORD rd = 0;
    ReadFile(f, in, size, &rd, nullptr);
    CloseHandle(f);
    in[rd] = 0;

    bool bom = rd >= 3 && (unsigned char)in[0] == 0xEF && (unsigned char)in[1] == 0xBB && (unsigned char)in[2] == 0xBF;
    char* p = in + (bom ? 3 : 0);

    char skin_utf8[128] = "";
    WideCharToMultiByte(CP_UTF8, 0, SKIN_DIR, -1, skin_utf8, sizeof(skin_utf8), nullptr, nullptr);

    int px = (int)GetPrivateProfileIntW(L"config", L"position_x", -1, path);
    int py = (int)GetPrivateProfileIntW(L"config", L"position_y", -1, path);
    int nx = px, ny = py;
    bool fixPos = (px >= 0 && py >= 0);

    RECT wa;
    bool haveWa = SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0) != 0;
    int dpi = GetDpi();
    int skinW = MulDiv(200, dpi, 96);
    int skinH = MulDiv(82, dpi, 96);
    if (g_freshInstall && haveWa)
    {
        // 全新部署：直接放到工作区右下角，避免留一台机器上默认位置飘到屏幕外
        nx = wa.right - skinW - MulDiv(16, dpi, 96);
        ny = wa.bottom - skinH - MulDiv(16, dpi, 96);
        if (nx < wa.left) nx = wa.left;
        if (ny < wa.top) ny = wa.top;
        fixPos = true;
    }
    else if (fixPos && haveWa)
    {
        if (py + skinH > wa.bottom) ny = wa.bottom - skinH;
        if (ny < wa.top) ny = wa.top;
        if (px + skinW > wa.right) nx = wa.right - skinW;
        if (nx < wa.left) nx = wa.left;
    }

    Buf out;
    out.cap = (size_t)size * 2 + 8192;
    out.len = 0;
    out.data = (char*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, out.cap);
    if (!out.data) { HeapFree(GetProcessHeap(), 0, in); wsprintfW(err, L"内存不足"); return false; }

    bool inConfig = false, inSkins = false;
    bool gotSkin = false, gotCpu = false, gotAdapt = false, gotShort = false;
    bool gotPx = false, gotPy = false;

    while (*p)
    {
        const char* start = p;
        while (*p && *p != '\n' && *p != '\r') p++;
        size_t len = (size_t)(p - start);
        while (*p == '\r' || *p == '\n') p++;

        const char* t = start;
        size_t tl = len;
        while (tl && (*t == ' ' || *t == '\t')) { t++; tl--; }

        bool isSection = (tl > 1 && t[0] == '[');

        if (isSection)
        {
            if (inConfig && (!gotSkin || !gotCpu || !gotShort))
            {
                if (!gotSkin) { BufApp(&out, "skin_selected = ", 16); BufApp(&out, skin_utf8, strlen(skin_utf8)); BufApp(&out, "\r\n", 2); }
                if (!gotCpu) BufLine(&out, "show_cpu_memory = true", 22);
                if (!gotShort) BufLine(&out, "speed_short_mode = true", 23);
                inConfig = false;
            }
            if (inSkins && !gotAdapt)
            {
                BufLine(&out, "skin_auto_adapt = false", 23);
                inSkins = false;
            }
            inConfig = (tl >= 8 && strncmp(t, "[config]", 8) == 0);
            inSkins = (tl >= 7 && strncmp(t, "[skins]", 7) == 0);
            BufLine(&out, start, len);
            continue;
        }

        if (KeyIs(t, "skin_selected"))
        {
            BufApp(&out, "skin_selected = ", 16);
            BufApp(&out, skin_utf8, strlen(skin_utf8));
            BufApp(&out, "\r\n", 2);
            gotSkin = true;
            continue;
        }
        if (KeyIs(t, "show_cpu_memory"))
        {
            BufLine(&out, "show_cpu_memory = true", 22);
            gotCpu = true;
            continue;
        }
        if (KeyIs(t, "speed_short_mode"))
        {
            // 网速栏按短格式（3.2 K/s）设计：长格式 "13.83 KB/s" 比 53 单位宽的格子还宽，
            // 会向左溢出盖住皮肤位图上的箭头图标。TM 的出厂默认是 false，必须打开（v0.7.1）。
            BufLine(&out, "speed_short_mode = true", 23);
            gotShort = true;
            continue;
        }
        if (KeyIs(t, "skin_auto_adapt"))
        {
            BufLine(&out, "skin_auto_adapt = false", 23);
            gotAdapt = true;
            continue;
        }
        if (KeyIs(t, "position_x") && fixPos)
        {
            char nb[64];
            char num[32];
            _itoa(nx, num, 10);
            int n = wsprintfA(nb, "position_x = %s", num);
            BufLine(&out, nb, (size_t)n);
            gotPx = true;
            continue;
        }
        if (KeyIs(t, "position_y") && fixPos)
        {
            char nb[64];
            char num[32];
            _itoa(ny, num, 10);
            int n = wsprintfA(nb, "position_y = %s", num);
            BufLine(&out, nb, (size_t)n);
            gotPy = true;
            continue;
        }
        BufLine(&out, start, len);
    }

    if (inConfig && (!gotSkin || !gotCpu || !gotShort))
    {
        if (!gotSkin) { BufApp(&out, "skin_selected = ", 16); BufApp(&out, skin_utf8, strlen(skin_utf8)); BufApp(&out, "\r\n", 2); }
        if (!gotCpu) BufLine(&out, "show_cpu_memory = true", 22);
        if (!gotShort) BufLine(&out, "speed_short_mode = true", 23);
    }
    if (inSkins && !gotAdapt) BufLine(&out, "skin_auto_adapt = false", 23);
    if (fixPos && !gotPx) { char nb[64]; char num[32]; _itoa(nx, num, 10); int n = wsprintfA(nb, "position_x = %s", num); BufLine(&out, nb, (size_t)n); }
    if (fixPos && !gotPy) { char nb[64]; char num[32]; _itoa(ny, num, 10); int n = wsprintfA(nb, "position_y = %s", num); BufLine(&out, nb, (size_t)n); }

    CopyFileW(path, bak, FALSE);

    HANDLE wf = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
    if (wf == INVALID_HANDLE_VALUE)
    {
        HeapFree(GetProcessHeap(), 0, out.data);
        HeapFree(GetProcessHeap(), 0, in);
        wsprintfW(err, L"config.ini 无法写入：%lu", GetLastError());
        return false;
    }
    DWORD w = 0;
    if (bom) WriteFile(wf, "\xEF\xBB\xBF", 3, &w, nullptr);
    WriteFile(wf, out.data, (DWORD)out.len, &w, nullptr);
    CloseHandle(wf);

    if (g_freshInstall)
        UiFmt(L"  · 窗口按工作区右下角放置 (%d, %d)", nx, ny);
    else if (fixPos && (nx != px || ny != py))
        UiFmt(L"  · 皮肤高度翻倍，窗口位置微调为 (%d, %d)", nx, ny);
    UiFmt(L"  · %s：已切皮肤 %s，已开启 CPU/内存显示与网速短格式（原文件备份为 .tmjitter.bak）", label, SKIN_DIR);

    HeapFree(GetProcessHeap(), 0, out.data);
    HeapFree(GetProcessHeap(), 0, in);
    return true;
}

// 程序目录那份必须存在；若 TM 处于 AppData 模式，再同步改 %APPDATA%\TrafficMonitor\config.ini
// （不存在就从刚改好的程序目录那份复制一份，避免 TM 先用出厂默认把皮肤改回皮肤11）。
static void EnsureDirTree(const wchar_t* dir)
{
    wchar_t buf[MAX_PATH];
    lstrcpynW(buf, dir, MAX_PATH);
    for (wchar_t* p = buf; *p; p++)
    {
        if (*p == L'\\' && p != buf + 2)          // 跳过 "C:\" 的根分隔
        {
            *p = 0;
            CreateDirectoryW(buf, nullptr);
            *p = L'\\';
        }
    }
    CreateDirectoryW(buf, nullptr);
}

static bool PatchConfig(wchar_t* err, int cch)
{
    wchar_t path[MAX_PATH], bak[MAX_PATH];
    wsprintfW(path, L"%s\\config.ini", g_tmDir);
    wsprintfW(bak, L"%s\\config.ini.tmjitter.bak", g_tmDir);
    if (!PatchConfigFile(path, bak, L"程序目录 config.ini", err, cch)) return false;

    if (!TmConfigInAppData(g_tmDir)) return true;

    wchar_t apath[MAX_PATH] = L"";
    if (!AppDataConfigPath(apath)) return true;
    if (lstrcmpiW(apath, path) == 0) return true;

    wchar_t adir[MAX_PATH];
    lstrcpynW(adir, apath, MAX_PATH);
    wchar_t* slash = wcsrchr(adir, L'\\');
    if (slash) { *slash = 0; EnsureDirTree(adir); }
    if (GetFileAttributesW(apath) == INVALID_FILE_ATTRIBUTES)
    {
        if (!CopyFileW(path, apath, FALSE))
        {
            wsprintfW(err, L"无法创建 %s（错误 %lu）", apath, GetLastError());
            return false;
        }
    }

    wchar_t abak[MAX_PATH];
    wsprintfW(abak, L"%s\\config.ini.tmjitter.bak", adir);
    if (!PatchConfigFile(apath, abak, L"AppData config.ini", err, cch)) return false;
    UiLog(L"  · TrafficMonitor 设为「保存配置到 AppData 目录」，已同步改写 %APPDATA%\\TrafficMonitor\\config.ini");
    return true;
}

// ---------------------------------------------------------------------------
// 自启 / 启动
// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// 开机自启
//
// v0.6.1 及以前往 HKCU\...\Run 写 TMGraph.exe，这条自启本身就是一个 bug：
// Run 拉起的进程是 Medium，而 TrafficMonitor 的清单要求管理员权限（永远是 High），
// UIPI 于是拒绝叠加层插到皮肤之上 —— 表现就是"柱状图和最大延迟整块消失"。
//
// v0.6.2 改成：登录时用「最高权限」的计划任务启动 TrafficMonitor，叠加层由插件
// 在 TM 进程内 CreateProcess 拉起，两者权限天然一致。这也是 Windows 上让提权程序
// 开机自启且不弹 UAC 的唯一可靠做法（Run 项对 requireAdministrator 的程序无效）。
// ---------------------------------------------------------------------------
#define AUTOSTART_TASK L"TMJitter Overlay"
#define LEGACY_TASK    L"TMGraph"

static void DeleteLegacyAutostart()
{
    // 1) v0.6.1 的 Run 项（正是权限错配的来源）
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                      0, KEY_SET_VALUE, &k) == ERROR_SUCCESS)
    {
        RegDeleteValueW(k, L"TMGraph");
        RegCloseKey(k);
    }
    // 2) 更早版本留下的计划任务（常见于指向已删除的旧目录）
    wchar_t cmd[256];
    wsprintfW(cmd, L"schtasks /Delete /F /TN \"%s\"", LEGACY_TASK);
    RunHidden(cmd);
}

static bool SetAutostart(bool on)
{
    if (!on)
    {
        wchar_t cmd[512];
        wsprintfW(cmd, L"schtasks /Delete /F /TN \"%s\"", AUTOSTART_TASK);
        RunHidden(cmd);                 // 任务不存在也返回非 0，这里不当作失败
        DeleteLegacyAutostart();
        return true;
    }

    DeleteLegacyAutostart();

    wchar_t dir[MAX_PATH];
    lstrcpynW(dir, g_tmDir, MAX_PATH);
    NormalizeSlashes(dir);              // --target 可能带正斜杠，计划任务里必须全反斜杠

    // /TR 的值必须自带引号，而整个 /TR 参数又要被引号包住，所以内层引号写成 \"：
    //   schtasks /Create ... /TR "\"D:\...\TrafficMonitor.exe\"" /SC ONLOGON /RL HIGHEST
    // schtasks 按 C 运行库规则拆参数，\" 会被还原成字面引号 —— 与手工在命令行里
    // 敲的效果一致。
    wchar_t cmd[1024];
    wsprintfW(cmd,
              L"schtasks /Create /F /TN \"%s\" /TR \"\\\"%s\\TrafficMonitor.exe\\\"\" "
              L"/SC ONLOGON /RL HIGHEST",
              AUTOSTART_TASK, dir);
    if (!RunHidden(cmd))
    {
        // 不当作安装失败：自启登记失败只影响下次开机，本体已经装好了。
        UiLog(L"  · 计划任务登记失败，开机需手动启动 TrafficMonitor");
        return false;
    }
    return true;
}

static bool StartTm(wchar_t* err, int cch)
{
    wchar_t exe[MAX_PATH];
    wsprintfW(exe, L"%s\\TrafficMonitor.exe", g_tmDir);

    // TrafficMonitor 的清单要求管理员权限：直接 CreateProcess 会拿到 740，
    // 必须走 ShellExecute（清单/提权由外壳处理）。本进程自身已提权时不会二次弹 UAC。
    SHELLEXECUTEINFOW sei;
    ZeroMemory(&sei, sizeof(sei));
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"open";
    sei.lpFile = exe;
    sei.lpDirectory = g_tmDir;
    sei.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei))
    {
        DWORD e = GetLastError();
        if (e == ERROR_ELEVATION_REQUIRED)
        {
            sei.lpVerb = L"runas";
            if (ShellExecuteExW(&sei)) goto started;
            e = GetLastError();
        }
        wsprintfW(err, L"启动 TrafficMonitor 失败：%lu", e);
        return false;
    }
started:
    if (sei.hProcess) CloseHandle(sei.hProcess);
    return true;
}

static void StartOverlay()
{
    DWORD pid;
    if (FindProcPid(L"TMGraph.exe", &pid)) return;
    wchar_t exe[MAX_PATH];
    wsprintfW(exe, L"%s\\TMGraph.exe", g_tmDir);
    if (GetFileAttributesW(exe) == INVALID_FILE_ATTRIBUTES) return;
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    if (CreateProcessW(exe, nullptr, nullptr, nullptr, FALSE, 0, nullptr,
                       g_tmDir, &si, &pi))
    {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

static bool WaitFor(bool (*pred)(void*), void* ctx, int ms)
{
    for (int t = 0; t < ms; t += 120)
    {
        if (pred(ctx)) return true;
        Pump();
        Sleep(120);
    }
    return pred(ctx);
}

static bool PredTmWindow(void*)
{
    return FindWndByPrefix(L"TrafficMonitor", 40, 20) != nullptr;
}

static bool PredOverlay(void*)
{
    return FindWndByPrefix(L"TMGraphOverlay", 40, 20) != nullptr;
}

// ---------------------------------------------------------------------------
// 主流程
// ---------------------------------------------------------------------------
static bool IsElevated()
{
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
    TOKEN_ELEVATION te;
    DWORD n = 0;
    bool elev = false;
    if (GetTokenInformation(tok, TokenElevation, &te, sizeof(te), &n)) elev = te.TokenIsElevated != 0;
    CloseHandle(tok);
    return elev;
}

static bool DirWritableFor(const wchar_t* dir)
{
    if (!dir || !dir[0]) return false;
    CreateDirRecursive(dir);            // 目标目录可能还不存在（内置包首次部署）
    wchar_t p[MAX_PATH];
    wsprintfW(p, L"%s\\.tmjitter_write_test", dir);
    HANDLE h = CreateFileW(p, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}

static bool DirWritable()
{
    return DirWritableFor(g_tmDir[0] ? g_tmDir : g_targetDir);
}

static bool TmRunning()
{
    DWORD pid;
    return FindProcPid(L"TrafficMonitor.exe", &pid);
}

static void RelaunchElevated()
{
    const wchar_t* cmd = GetCommandLineW();
    const wchar_t* p = cmd;
    if (*p == L'"') { p++; while (*p && *p != L'"') p++; if (*p) p++; }
    else { while (*p && *p != L' ') p++; }
    while (*p == L' ') p++;

    wchar_t args[1024];
    lstrcpynW(args, p, 1024);
    wchar_t full[1200];
    wsprintfW(full, L"--elevated %s", args);

    HINSTANCE r = ShellExecuteW(nullptr, L"runas", g_exePath, full, nullptr, SW_SHOWNORMAL);
    if ((INT_PTR)r <= 32)
    {
        MessageBoxW(nullptr,
                    L"需要管理员权限才能写入 TrafficMonitor 目录或结束它的进程，但提权被取消。\n\n"
                    L"可以：右键本程序 → 以管理员身份运行。",
                    APP_TITLE, MB_ICONWARNING);
    }
}

static void StopAll()
{
    UiLog(L"正在结束旧的 TrafficMonitor / 叠加层…");
    HWND h = FindWndByPrefix(L"TrafficMonitor", 40, 20);
    if (h) PostMessageW(h, WM_CLOSE, 0, 0);
    for (int i = 0; i < 25; i++)
    {
        DWORD pid;
        if (!FindProcPid(L"TrafficMonitor.exe", &pid)) break;
        Pump();
        Sleep(120);
    }
    KillExe(L"TMGraph.exe");
    KillExe(L"TrafficMonitor.exe");
}

static int DoInstall()
{
    wchar_t err[512] = L"";
    bool sameAsRunning = false;
    bool startTm = false;

    if (!g_tmDir[0])
    {
        UiLog(L"没有检测到 TrafficMonitor —— 开始部署内置的 V1.86 x64 便携版…");
        if (!ChooseBundleTarget(err, 512))
        {
            UiFmt(L"  · 内置包部署失败：%s", err);
            UiLog(L"  · 改为手动指定已有的 TrafficMonitor 目录");
            if (!PickDir()) { g_failed = true; goto fail; }
            err[0] = L'\0';
        }
        else
        {
            g_freshInstall = true;
        }
    }

    UiFmt(L"TrafficMonitor 目录：%s", g_tmDir);

    sameAsRunning = RunningTmInDir(g_tmDir);
    startTm = sameAsRunning || (g_freshInstall && !TmRunning());
    if (sameAsRunning)
        StopAll();
    else if (TmRunning())
        UiLog(L"  · 正在运行的实例在别的目录，不动它");
    else
        UiLog(L"  · 当前没有正在运行的 TrafficMonitor");

    UiLog(L"正在写入组件文件…");
    if (!WriteAllPayload(err, 512)) { g_failed = true; goto fail; }

    UiLog(L"正在应用皮肤与显示设置…");
    if (!PatchConfig(err, 512)) { g_failed = true; goto fail; }

    UiLog(L"正在登记开机自启…");
    if (g_noAutostart)
        UiLog(L"  · 已跳过（--no-autostart）");
    else if (SetAutostart(true))
        UiLog(L"  · 计划任务「TMJitter Overlay」：登录时以最高权限启动 TrafficMonitor");

    if (g_noStart || !startTm)
    {
        UiLog(L"");
        UiFmt(L"文件与配置已就绪（%s）。", g_freshInstall ? L"含内置 TrafficMonitor" : L"仅组件");
        UiLog(L"已跳过启动 TrafficMonitor；运行一次 TrafficMonitor.exe 即可看到悬浮窗。");
        return 0;
    }

    UiLog(L"正在启动 TrafficMonitor…");
    if (!StartTm(err, 512)) { g_failed = true; goto fail; }
    if (!WaitFor(PredTmWindow, nullptr, 12000)) { wsprintfW(err, L"TrafficMonitor 启动后没有出现悬浮窗"); g_failed = true; goto fail; }

    UiLog(L"正在等待延迟图自动挂载…");
    if (!WaitFor(PredOverlay, nullptr, 6000))
    {
        UiLog(L"  · 插件未自动拉起，改为直接启动 TMGraph.exe");
        StartOverlay();
        if (!WaitFor(PredOverlay, nullptr, 6000)) { wsprintfW(err, L"叠加层窗口没有出现（见 TMGraph.log）"); g_failed = true; goto fail; }
    }
    UiLog(L"  · 延迟图已贴合到悬浮窗左侧");

    UiLog(L"");
    UiFmt(L"安装完成。悬浮窗现在是 %s 皮肤 + 延迟柱状图。", SKIN_DIR);
    UiLog(L"窗口将在 3 秒后自动关闭。");
    return 0;

fail:
    UiFmt(L"");
    UiFmt(L"失败：%s", err);
    if (!g_quiet) MessageBoxW(g_ui, err, APP_TITLE, MB_ICONERROR);
    return 1;
}

// 卸载时把 skin_selected 从本组件的皮肤改回系统自带皮肤。
// 只按 UTF-8 字节比较——GetPrivateProfileString 读 UTF-8 文件会得到乱码，不能用来判断。
static bool MemHas(const char* s, size_t len, const char* needle)
{
    size_t n = strlen(needle);
    if (!n || n > len) return false;
    for (size_t i = 0; i + n <= len; i++)
        if (memcmp(s + i, needle, n) == 0) return true;
    return false;
}

static void ResetSkinSelectionIn(const wchar_t* cfg)
{
    HANDLE f = CreateFileW(cfg, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD size = GetFileSize(f, nullptr);
    if (size == INVALID_FILE_SIZE || size == 0 || size > 1024 * 1024) { CloseHandle(f); return; }
    char* b = (char*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size + 8);
    DWORD rd = 0;
    ReadFile(f, b, size, &rd, nullptr);
    b[rd] = 0;
    CloseHandle(f);

    bool bom = rd >= 3 && (unsigned char)b[0] == 0xEF && (unsigned char)b[1] == 0xBB && (unsigned char)b[2] == 0xBF;
    char* body = b + (bom ? 3 : 0);

    char our[128] = "", repl[128] = "";
    WideCharToMultiByte(CP_UTF8, 0, SKIN_DIR, -1, our, sizeof(our), nullptr, nullptr);
    WideCharToMultiByte(CP_UTF8, 0, SKIN_FALLBACK, -1, repl, sizeof(repl), nullptr, nullptr);

    char* lineStart = nullptr;
    char* lineEnd = nullptr;
    bool matched = false;
    char* p = body;
    while (*p)
    {
        char* s = p;
        while (*p && *p != '\r' && *p != '\n') p++;
        size_t len = (size_t)(p - s);
        char* eol = p;
        while (*p == '\r' || *p == '\n') p++;
        if (len > 14 && strncmp(s, "skin_selected", 13) == 0)
        {
            lineStart = s;
            lineEnd = eol;
            matched = MemHas(s, len, our);
            break;
        }
    }
    if (!lineStart || !matched)
    {
        HeapFree(GetProcessHeap(), 0, b);
        return;
    }

    char keep[256];
    int klen = wsprintfA(keep, "skin_selected = %s", repl);
    size_t head = (size_t)(lineStart - b);
    size_t tail = strlen(lineEnd);
    size_t total = head + (size_t)klen + tail;
    char* outb = (char*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, total + 8);
    if (outb)
    {
        memcpy(outb, b, head);
        memcpy(outb + head, keep, (size_t)klen);
        memcpy(outb + head + klen, lineEnd, tail);
        HANDLE w = CreateFileW(cfg, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (w != INVALID_HANDLE_VALUE)
        {
            DWORD ww = 0;
            if (bom) WriteFile(w, "\xEF\xBB\xBF", 3, &ww, nullptr);
            WriteFile(w, outb + (bom ? 3 : 0), (DWORD)(total - (bom ? 3 : 0)), &ww, nullptr);
            CloseHandle(w);
        }
        HeapFree(GetProcessHeap(), 0, outb);
    }
    HeapFree(GetProcessHeap(), 0, b);
}

// 程序目录与 AppData 两份都恢复（哪份在用就改哪份；另一份不存在时什么也不做）
static void ResetSkinSelection()
{
    wchar_t cfg[MAX_PATH];
    wsprintfW(cfg, L"%s\\config.ini", g_tmDir);
    ResetSkinSelectionIn(cfg);
    if (TmConfigInAppData(g_tmDir))
    {
        wchar_t apath[MAX_PATH] = L"";
        if (AppDataConfigPath(apath) && lstrcmpiW(apath, cfg) != 0)
            ResetSkinSelectionIn(apath);
    }
}

static int DoUninstall()
{
    wchar_t err[512] = L"";
    UiFmt(L"TrafficMonitor 目录：%s", g_tmDir);
    StopAll();

    UiLog(L"正在删除组件文件…");
    for (int i = 0; i < kPayloadCount; i++)
    {
        wchar_t rel[MAX_PATH], full[MAX_PATH];
        MultiByteToWideChar(CP_UTF8, 0, kPayloadTable[i].name_utf8, -1, rel, MAX_PATH);
        NormalizeSlashes(rel);
        wsprintfW(full, L"%s\\%s", g_tmDir, rel);
        if (DeleteFileW(full)) UiFmt(L"  · 删除 %s", rel);
    }
    wchar_t skin[MAX_PATH], log[MAX_PATH], bak[MAX_PATH];
    wsprintfW(skin, L"%s\\skins\\%s", g_tmDir, SKIN_DIR);
    RemoveDirectoryW(skin);
    wsprintfW(log, L"%s\\TMGraph.log", g_tmDir);
    DeleteFileW(log);
    wsprintfW(bak, L"%s\\config.ini.tmjitter.bak", g_tmDir);
    DeleteFileW(bak);

    UiLog(L"正在移除开机自启…");
    if (!g_noAutostart) SetAutostart(false);

    UiLog(L"正在恢复皮肤选择…");
    ResetSkinSelection();

    UiLog(L"正在重启 TrafficMonitor…");
    if (StartTm(err, 512))
    {
        if (!WaitFor(PredTmWindow, nullptr, 12000)) UiLog(L"  · TrafficMonitor 没有及时出现，请手动启动一次");
    }
    else
    {
        UiFmt(L"  · %s", err);
    }

    UiLog(L"");
    UiLog(L"已卸载：TrafficMonitor 本体与你的其它皮肤都保留。");
    UiLog(L"窗口将在 3 秒后自动关闭。");
    return 0;
}

static void ParseArgs()
{
    const wchar_t* cmd = GetCommandLineW();
    const wchar_t* p = cmd;
    if (*p == L'"') { p++; while (*p && *p != L'"') p++; if (*p) p++; }
    else { while (*p && *p != L' ') p++; }

    while (*p)
    {
        while (*p == L' ') p++;
        if (!*p) break;
        if (wcsncmp(p, L"--uninstall", 11) == 0) { g_uninstall = true; p += 11; }
        else if (wcsncmp(p, L"--quiet", 7) == 0) { g_quiet = true; p += 7; }
        else if (wcsncmp(p, L"--elevated", 10) == 0) { g_elevatedArg = true; p += 10; }
        else if (wcsncmp(p, L"--no-start", 10) == 0) { g_noStart = true; p += 10; }
        else if (wcsncmp(p, L"--no-autostart", 14) == 0) { g_noAutostart = true; p += 14; }
        else if (wcsncmp(p, L"--target", 8) == 0)
        {
            p += 8;
            while (*p == L' ' || *p == L'"') p++;
            wchar_t buf[MAX_PATH];
            int i = 0;
            while (*p && *p != L'"' && *p != L' ' && i < MAX_PATH - 1) buf[i++] = *p++;
            buf[i] = 0;
            while (*p && *p != L' ') p++;
            if (buf[0])
            {
                NormalizeSlashes(buf);          // 允许用户给 C:/foo/bar 这种写法
                lstrcpynW(g_targetDir, buf, MAX_PATH);
                // 目录里已有 TrafficMonitor 就直接用；没有则把内置包解压到这里
                if (DirHasTm(buf)) lstrcpynW(g_tmDir, buf, MAX_PATH);
            }
        }
        else if (wcsncmp(p, L"--dir", 5) == 0)
        {
            p += 5;
            while (*p == L' ' || *p == L'"') p++;
            wchar_t buf[MAX_PATH];
            int i = 0;
            while (*p && *p != L'"' && *p != L' ' && i < MAX_PATH - 1) buf[i++] = *p++;
            buf[i] = 0;
            while (*p && *p != L' ') p++;
            if (DirHasTm(buf)) lstrcpynW(g_tmDir, buf, MAX_PATH);
        }
        else { while (*p && *p != L' ') p++; }
    }
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR, int)
{
    SetProcessDPIAware();
    GetModuleFileNameW(nullptr, g_exePath, MAX_PATH);
    wchar_t* slash = wcsrchr(g_exePath, L'\\');
    if (slash) *slash = 0;

    ParseArgs();

    // --dir 指向已有 TM 时 g_tmDir 已就位；否则先自动找；再找不到就留空，
    // 由 DoInstall 部署内置的 V1.86 x64（不再要求用户先自己装 TM）。
    if (!g_tmDir[0] && !g_targetDir[0]) AutoFindTm();

    // TrafficMonitor 的清单要求管理员权限（SHA2 校验/网卡统计），它拉起的 TMGraph 也会继承
    // 这个权限级；反过来，低权限进程没法结束它、也没法跨 UIPI 调整窗口层级。
    // 只有确实需要时才提权：要写 Program Files，或者目标目录不可写、正在运行的实例停不掉。
    if (!IsElevated())
    {
        bool needElev = false;
        if (!g_tmDir[0] && !g_targetDir[0]) needElev = true;      // 将部署到 Program Files
        else if (!DirWritable()) needElev = true;
        if (!needElev && RunningTmInDir(g_tmDir[0] ? g_tmDir : g_targetDir))
            needElev = !(CanTerminate(L"TrafficMonitor.exe") && CanTerminate(L"TMGraph.exe"));
        if (needElev)
        {
            RelaunchElevated();
            return 0;
        }
    }

    if (!g_quiet) CreateUi(hInst);                // --quiet：完全无窗口，仅写日志（离线验证用）
    UiLog(g_uninstall ? L"准备卸载 TMJitter…" : L"准备安装 TMJitter…");

    int rc = g_uninstall ? DoUninstall() : DoInstall();

    if (g_ui)
    {
        if (rc == 0) SetTimer(g_ui, 1, 3000, nullptr);
        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0)
        {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    if (g_font) DeleteObject(g_font);
    return rc;
}
