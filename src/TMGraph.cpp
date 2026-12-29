// TMGraph.cpp —— TrafficMonitor 延迟图叠加窗
// 纯 Win32 API 实现，可被 zig c++ / MinGW-w64 编译为 x64 无控制台程序
// 编译：在仓库根目录运行 build.ps1；等价命令
//   zig c++ -target x86_64-windows-gnu -O2 -Wl,--subsystem,windows -o bin/TMGraph.exe src/TMGraph.cpp -lws2_32 -luser32 -lgdi32
//
// 行为：
//   1. 以 100ms 为间隔向目标地址发 ICMP，同步等待回包后记录 RTT。
//      因此实际采样节拍 = max(interval_ms, RTT)：延迟越高图推进越慢，
//      这个"顿"是刻意保留的——横向推进速度本身就是回包速率的可视化。
//   2. 在 TrafficMonitor 皮肤窗口左侧贴边显示延迟图，默认 chart=bar（柱状）：
//      每根柱子 = 一次往返，柱高 = 该次 RTT，柱色由该点自身判定
//      < 40ms 绿、40~90ms 黄、> 90ms 红；柱宽与滚动速度由 px_per_sample / bar_width 调整。
//      纵轴上限由 plot_max_ms 决定（默认 200），超过上限的样本一律压到图顶、以红色呈现；
//      chart=bar 时可选叠一条纯白趋势线（line_width，默认 2px，0=不画）。
//      **纵轴上限只管图，不管数字**：右上「延迟」与右下「最大」都饱和显示——
//      无数据「--」/ 低于 slow_show_ms（默认 400）给具体毫秒 / 越过则饱和为「400+」。
//      两块的区别只在「超时」的触发条件：「延迟」看最新一拍，无回包即「超时」；
//      「最大」只看峰值，单点丢包不影响它，只有整窗零回包才「超时」。
//      把"慢"与"丢"分成两个词是刻意的：都用「超时」会让丢包和拥塞互相掩盖。
//      （v0.7.0 起两块上下对调：延迟在上、最大在下；此前是最大在上、延迟在下。）
//   3. 把采样写入共享内存 Local\TMGraphPing，供 TMJitter.dll 复用同一份数据。
//   4. （v0.6.2）每 2 秒比对一次自身与 TrafficMonitor 的完整性级别：自身更低就主动退出，
//      交给插件以 TM 的权限重新拉起。原因见 IntegrityOk() 上方的注释 ——
//      UIPI 会静默拒绝低权限进程对高权限窗口的 z 序调整，表现为柱子整块消失。
//      自检手电筒：TMGraph.exe --ildiag 会把比对结果写进 TMGraph.log。
//   5. （v0.7.1）两层窗口的 alpha 每拍与 TM 主窗的 LWA_ALPHA 对齐，TM 的「透明度」
//      设置对柱状图 / 数字块同样生效，不会出现上半截比下半截更黑。

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <ws2tcpip.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <math.h>
#include "TMPingShared.h"

// ---------------------------------------------------------------------------
// ICMP 结构（手工声明，避免 iphlpapi.h 依赖）
// ---------------------------------------------------------------------------
typedef struct tagIP_OPTION_INFORMATION_T
{
    unsigned char Ttl;
    unsigned char Tos;
    unsigned char Flags;
    unsigned char OptionsSize;
    unsigned char* OptionsData;
} IP_OPTION_INFORMATION_T;

typedef struct tagICMP_ECHO_REPLY_T
{
    unsigned long Address;
    unsigned long Status;
    unsigned long RoundTripTime;
    unsigned short DataSize;
    unsigned short Reserved;
    void* Data;
    IP_OPTION_INFORMATION_T Options;
} ICMP_ECHO_REPLY_T;

typedef HANDLE(WINAPI* PFN_IcmpCreateFile)(void);
typedef DWORD(WINAPI* PFN_IcmpSendEcho)(HANDLE, unsigned long, void*, WORD, IP_OPTION_INFORMATION_T*, void*, DWORD, DWORD);
typedef BOOL(WINAPI* PFN_IcmpCloseHandle)(HANDLE);

static PFN_IcmpCreateFile  pIcmpCreateFile = nullptr;
static PFN_IcmpSendEcho    pIcmpSendEcho = nullptr;
static PFN_IcmpCloseHandle pIcmpCloseHandle = nullptr;

// ---------------------------------------------------------------------------
// 全局状态
// ---------------------------------------------------------------------------
#define SKIN_LAYOUT_HEIGHT  41      // 皮肤 layout_l 的高度（布局单位）

static CRITICAL_SECTION    g_cs;
static TMPingSample        g_ring[TMPING_MAX_SAMPLES];
static volatile LONG       g_head = 0;
static volatile LONG       g_total = 0;

static TMPingShared*       g_shm = nullptr;
static HANDLE              g_hMap = nullptr;

static wchar_t             g_iniPath[MAX_PATH] = L"";
static wchar_t             g_logPath[MAX_PATH] = L"";
static wchar_t             g_host[128] = L"223.5.5.5";
static int                 g_intervalMs = 100;
static int                 g_timeoutMs = 1000;
static int                 g_widthUnits = 200;      // 折线区宽度（布局单位）
static int                 g_pxPerSample = 4;       // 每采样占多少布局单位（决定可见时间窗与滚动速度）
static int                 g_chart = 1;             // 0=折线（三色）1=柱状（默认）
static int                 g_barWidth = 0;          // 柱宽（布局单位）；0 = 自动填满采样间距
static int                 g_lineWidth = 0;         // 白色趋势折线线宽；0 = 不画
static int                 g_plotMaxMs = 200;       // 折线纵轴上限；超出者压到图顶、画红色（只管图，不管右边的数字）
static int                 g_slowShowMs = 400;     // 数字饱和阈值：>= 此值只显示「400+」，低于才显示具体毫秒
static int                 g_thLow = 40;
static int                 g_thHigh = 90;
static int                 g_scale = 3;            // 0=线性 1=平方根 2=对数 3=混合（默认；0 在左下角，低延迟贴底）

static HWND                g_hwnd = nullptr;      // 上层：柱状图 + 右上「延迟」
static HWND                g_hwndCell = nullptr;  // 下层：接管的右下「最大」块
static HDC                 g_memDC = nullptr;
static HBITMAP             g_memBmp = nullptr;
static int                 g_bufW = 0, g_bufH = 0;
static HDC                 g_memDC2 = nullptr;
static HBITMAP             g_memBmp2 = nullptr;
static int                 g_buf2W = 0, g_buf2H = 0;
static volatile LONG       g_stop = 0;

static HWND                g_tmWnd = nullptr;
static DWORD               g_tmPid = 0;
static int                 g_missCount = 0;
static int                 g_neverDockCount = 0;   // 连续多少拍没找到 TM（用来收拾开机孤儿实例）
static ULONGLONG           g_lastIlCheck = 0;       // 上次做完整性级别比对的时间
static bool                g_loggedDock = false;
static int                 g_viewMax = -1;          // 折线可见窗内的最大实测延迟；-1 = 窗内没有有效回包

// ---------------------------------------------------------------------------
// 配置
// ---------------------------------------------------------------------------
static void GetExeDir(wchar_t* buf, int cch)
{
    GetModuleFileNameW(nullptr, buf, cch);
    wchar_t* p = wcsrchr(buf, L'\\');
    if (p) *p = L'\0';
}

static void LoadConfig()
{
    wchar_t dir[MAX_PATH];
    GetExeDir(dir, MAX_PATH);
    wsprintfW(g_iniPath, L"%s\\TMGraph.ini", dir);

    GetPrivateProfileStringW(L"config", L"host", L"223.5.5.5", g_host, 128, g_iniPath);
    g_intervalMs  = (int)GetPrivateProfileIntW(L"config", L"interval_ms",    100, g_iniPath);
    g_timeoutMs   = (int)GetPrivateProfileIntW(L"config", L"timeout_ms",    1000, g_iniPath);
    g_widthUnits  = (int)GetPrivateProfileIntW(L"config", L"width_units",    200, g_iniPath);
    g_pxPerSample = (int)GetPrivateProfileIntW(L"config", L"px_per_sample",    4, g_iniPath);
    g_barWidth    = (int)GetPrivateProfileIntW(L"config", L"bar_width",        0, g_iniPath);
    g_lineWidth   = (int)GetPrivateProfileIntW(L"config", L"line_width",       0, g_iniPath);
    g_plotMaxMs   = (int)GetPrivateProfileIntW(L"config", L"plot_max_ms",    200, g_iniPath);
    // 数字饱和阈值：≥ 此值不再显示具体毫秒，改为「<阈值>+」
    // 兼容上一版的 timeout_show_ms 键名，避免旧配置失效
    g_slowShowMs  = (int)GetPrivateProfileIntW(L"config", L"slow_show_ms",
                     (int)GetPrivateProfileIntW(L"config", L"timeout_show_ms", 400, g_iniPath), g_iniPath);
    g_thLow       = (int)GetPrivateProfileIntW(L"config", L"th_low_ms",       40, g_iniPath);
    g_thHigh      = (int)GetPrivateProfileIntW(L"config", L"th_high_ms",      90, g_iniPath);

    wchar_t scaleStr[16] = L"hybrid";
    GetPrivateProfileStringW(L"config", L"scale", L"hybrid", scaleStr, 16, g_iniPath);
    if (lstrcmpiW(scaleStr, L"linear") == 0)      g_scale = 0;
    else if (lstrcmpiW(scaleStr, L"sqrt") == 0)   g_scale = 1;
    else if (lstrcmpiW(scaleStr, L"log") == 0)    g_scale = 2;
    else                                          g_scale = 3;   // hybrid（默认）

    wchar_t chartStr[16] = L"bar";
    GetPrivateProfileStringW(L"config", L"chart", L"bar", chartStr, 16, g_iniPath);
    if (lstrcmpiW(chartStr, L"line") == 0)        g_chart = 0;
    else                                          g_chart = 1;    // bar（默认）

    if (g_intervalMs < 100)  g_intervalMs = 100;      // 最快 10 次/秒
    if (g_intervalMs > 2000) g_intervalMs = 2000;
    if (g_timeoutMs < 200)   g_timeoutMs = 200;
    if (g_timeoutMs > 3000)  g_timeoutMs = 3000;
    // 采样超时决定"能测到多高的延迟"：RTT 打满 timeout_ms 仍无回包就判超时。
    // 想让 1 秒以上的尖峰也显示成具体数值，就把 timeout_ms 调大（最大 3000）。
    if (g_timeoutMs < g_intervalMs) g_timeoutMs = g_intervalMs;
    if (g_widthUnits < 60)   g_widthUnits = 60;
    if (g_widthUnits > 600)  g_widthUnits = 600;
    if (g_pxPerSample < 1)   g_pxPerSample = 1;
    if (g_pxPerSample > 16)  g_pxPerSample = 16;
    if (g_barWidth < 0)      g_barWidth = 0;
    if (g_barWidth > 32)     g_barWidth = 32;
    if (g_lineWidth < 0)     g_lineWidth = 0;
    if (g_lineWidth > 4)     g_lineWidth = 4;
    // 折线纵轴上限：限定在 40..3000 之间（与 timeout_ms 的合法区间一致）
    if (g_plotMaxMs < 40)         g_plotMaxMs = 40;
    if (g_plotMaxMs > 3000)       g_plotMaxMs = 3000;
    if (g_thHigh >= g_plotMaxMs)  g_thHigh = g_plotMaxMs - 10;
    if (g_thHigh <= g_thLow)      g_thHigh = g_thLow + 10;
    // 饱和阈值：不能低于 40，也不能超过 timeout_ms（超过没有意义——那种情况本来就判无回包）
    if (g_slowShowMs < 40)              g_slowShowMs = 40;
    if (g_slowShowMs > g_timeoutMs)     g_slowShowMs = g_timeoutMs;

    wchar_t exist[8];
    GetPrivateProfileStringW(L"config", L"host", L"", exist, 8, g_iniPath);
    if (exist[0] == L'\0')
    {
        WritePrivateProfileStringW(L"config", L"host", g_host, g_iniPath);
        wchar_t tmp[16];
        wsprintfW(tmp, L"%d", g_intervalMs);  WritePrivateProfileStringW(L"config", L"interval_ms",  tmp, g_iniPath);
        wsprintfW(tmp, L"%d", g_timeoutMs);   WritePrivateProfileStringW(L"config", L"timeout_ms",   tmp, g_iniPath);
        wsprintfW(tmp, L"%d", g_widthUnits);  WritePrivateProfileStringW(L"config", L"width_units",  tmp, g_iniPath);
        wsprintfW(tmp, L"%d", g_pxPerSample); WritePrivateProfileStringW(L"config", L"px_per_sample", tmp, g_iniPath);
        wsprintfW(tmp, L"%d", g_thLow);       WritePrivateProfileStringW(L"config", L"th_low_ms",    tmp, g_iniPath);
        wsprintfW(tmp, L"%d", g_thHigh);      WritePrivateProfileStringW(L"config", L"th_high_ms",   tmp, g_iniPath);
        wsprintfW(tmp, L"%d", g_plotMaxMs);   WritePrivateProfileStringW(L"config", L"plot_max_ms",  tmp, g_iniPath);
        wsprintfW(tmp, L"%d", g_slowShowMs);  WritePrivateProfileStringW(L"config", L"slow_show_ms", tmp, g_iniPath);
        wsprintfW(tmp, L"%d", g_barWidth);    WritePrivateProfileStringW(L"config", L"bar_width",   tmp, g_iniPath);
        wsprintfW(tmp, L"%d", g_lineWidth);   WritePrivateProfileStringW(L"config", L"line_width",  tmp, g_iniPath);
        WritePrivateProfileStringW(L"config", L"chart", L"bar", g_iniPath);
        WritePrivateProfileStringW(L"config", L"scale", L"hybrid", g_iniPath);
    }
    else
    {
        // 老配置文件（上一版）没有 plot_max_ms：补写一行，
        // 否则用户看不到「折线纵轴上限」这个可调项，只能猜默认值从哪来。
        wchar_t tmp2[8] = L"";
        GetPrivateProfileStringW(L"config", L"plot_max_ms", L"", tmp2, 8, g_iniPath);
        if (tmp2[0] == L'\0')
        {
            wchar_t tmp[16];
            wsprintfW(tmp, L"%d", g_plotMaxMs);
            WritePrivateProfileStringW(L"config", L"plot_max_ms", tmp, g_iniPath);
        }

        // 老配置没有 slow_show_ms（或上一版的 timeout_show_ms）：补写默认值，
        // 让"几百毫秒以上就只显示 400+"这个阈值成为看得见、可调的一项
        wchar_t tmpS[8] = L"";
        GetPrivateProfileStringW(L"config", L"slow_show_ms", L"", tmpS, 8, g_iniPath);
        if (tmpS[0] == L'\0')
        {
            wchar_t tmp[16];
            wsprintfW(tmp, L"%d", g_slowShowMs);
            WritePrivateProfileStringW(L"config", L"slow_show_ms", tmp, g_iniPath);
        }

        // 老配置没有 chart / bar_width / line_width：补写，让用户看得见可调项
        wchar_t tmp3[16] = L"";
        GetPrivateProfileStringW(L"config", L"chart", L"", tmp3, 16, g_iniPath);
        if (tmp3[0] == L'\0')
        {
            wchar_t cw[8] = L"bar";
            wchar_t wi[16];
            WritePrivateProfileStringW(L"config", L"chart", cw, g_iniPath);
            wsprintfW(wi, L"%d", g_barWidth);
            WritePrivateProfileStringW(L"config", L"bar_width", wi, g_iniPath);
            wsprintfW(wi, L"%d", g_lineWidth);
            WritePrivateProfileStringW(L"config", L"line_width", wi, g_iniPath);
        }
    }
}

// ---------------------------------------------------------------------------
// 运行日志（只在关键事件写一行，便于事后定位“为什么退了”）
// ---------------------------------------------------------------------------
static void LogEvent(const char* tag)
{
    if (g_logPath[0] == L'\0')
    {
        wchar_t dir[MAX_PATH];
        GetExeDir(dir, MAX_PATH);
        wsprintfW(g_logPath, L"%s\\TMGraph.log", dir);
    }
    HANDLE f = CreateFileW(g_logPath, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    // 超过 256KB 就清零重来，避免长期运行把日志撑大
    LARGE_INTEGER sz;
    if (GetFileSizeEx(f, &sz) && sz.QuadPart > 256 * 1024)
    {
        SetFilePointer(f, 0, nullptr, FILE_BEGIN);
        SetEndOfFile(f);
    }
    SYSTEMTIME st;
    GetLocalTime(&st);
    char line[256];
    wsprintfA(line, "%04d-%02d-%02d %02d:%02d:%02d  %s\r\n",
              st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, tag);
    DWORD wr = 0;
    SetFilePointer(f, 0, nullptr, FILE_END);
    WriteFile(f, line, (DWORD)strlen(line), &wr, nullptr);
    CloseHandle(f);
}

static void LogEventF(const char* tag, int value)
{
    char buf[128];
    wsprintfA(buf, "%s=%d", tag, value);
    LogEvent(buf);
}

// ---------------------------------------------------------------------------
// 共享内存
// ---------------------------------------------------------------------------
static void CreateShared()
{
    g_hMap = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                sizeof(TMPingShared), TMPING_SHM_NAME);
    if (g_hMap)
    {
        g_shm = (TMPingShared*)MapViewOfFile(g_hMap, FILE_MAP_ALL_ACCESS, 0, 0, 0);
        if (g_shm)
        {
            g_shm->total = 0;
            g_shm->head = 0;
            g_shm->alive = 1;
        }
    }
}

static void DestroyShared()
{
    if (g_shm) { g_shm->alive = 0; UnmapViewOfFile(g_shm); g_shm = nullptr; }
    if (g_hMap) { CloseHandle(g_hMap); g_hMap = nullptr; }
}

// ---------------------------------------------------------------------------
// 采样
// ---------------------------------------------------------------------------
static void PushSample(unsigned long long tick, int rtt)
{
    EnterCriticalSection(&g_cs);
    LONG h = g_head;
    g_ring[h].tick = tick;
    g_ring[h].rtt = rtt;
    g_head = (h + 1) % TMPING_MAX_SAMPLES;
    g_total = g_total + 1;
    if (g_total > 0x40000000)                    // 防溢出：整体回绕
    {
        g_total = TMPING_MAX_SAMPLES;
    }
    LeaveCriticalSection(&g_cs);

    if (g_shm)
    {
        LONG sh = g_shm->head;
        g_shm->s[sh].tick = tick;
        g_shm->s[sh].rtt = rtt;
        MemoryBarrier();
        g_shm->head = (sh + 1) % TMPING_MAX_SAMPLES;
        g_shm->total = g_shm->total + 1;
        if (g_shm->total > 0x40000000) g_shm->total = TMPING_MAX_SAMPLES;
    }
}

static unsigned long ResolveHost(const wchar_t* host)
{
    char narrow[128] = {0};
    WideCharToMultiByte(CP_ACP, 0, host, -1, narrow, sizeof(narrow) - 1, nullptr, nullptr);
    unsigned long ip = inet_addr(narrow);
    if (ip != INADDR_NONE) return ip;
    struct hostent* he = gethostbyname(narrow);
    if (he && he->h_addr_list && he->h_addr_list[0])
    {
        unsigned long out = 0;
        memcpy(&out, he->h_addr_list[0], 4);
        return out;
    }
    return INADDR_NONE;
}

// ---------------------------------------------------------------------------
// 采样：同步发包，一次探测一个样本
//
// 注意这是刻意的设计，不是缺陷：实际节拍 = max(interval_ms, RTT)。
// RTT 超过 interval 时图会推进得慢、甚至停一下再整屏跳一格 —— 这个"顿"
// 本身就是"回包有多慢"的可视化，不做平滑、不做补帧，横轴一格永远等于一次往返。
// ---------------------------------------------------------------------------
static DWORD WINAPI PingThreadProc(LPVOID)
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    char sendData[16] = {0};
    unsigned long long lastResolve = 0;
    unsigned long ip = INADDR_NONE;

    for (;;)
    {
        if (InterlockedCompareExchange(&g_stop, 0, 0)) break;

        unsigned long long now = GetTickCount64();
        if (ip == INADDR_NONE || now - lastResolve > 30000)
        {
            ip = ResolveHost(g_host);
            lastResolve = now;
        }

        int rtt = -1;
        HANDLE hIcmp = pIcmpCreateFile ? pIcmpCreateFile() : nullptr;
        if (ip != INADDR_NONE && pIcmpSendEcho && hIcmp && hIcmp != INVALID_HANDLE_VALUE)
        {
            BYTE replyBuf[sizeof(ICMP_ECHO_REPLY_T) + 64];
            DWORD n = pIcmpSendEcho(hIcmp, ip, sendData, sizeof(sendData), nullptr,
                                    replyBuf, sizeof(replyBuf), (DWORD)g_timeoutMs);
            if (n > 0)
            {
                ICMP_ECHO_REPLY_T* pReply = (ICMP_ECHO_REPLY_T*)replyBuf;
                if (pReply->Status == 0) rtt = (int)pReply->RoundTripTime;
            }
        }
        if (hIcmp && hIcmp != INVALID_HANDLE_VALUE && pIcmpCloseHandle) pIcmpCloseHandle(hIcmp);

        PushSample(GetTickCount64(), rtt);

        // 保持稳定节拍（回包慢时这一拍会被吃掉，节拍随之变慢）
        unsigned long long spent = GetTickCount64() - now;
        int wait = g_intervalMs - (int)spent;
        if (wait > 5) Sleep((DWORD)wait);
        else Sleep(5);
    }
    return 0;
}

// ---------------------------------------------------------------------------
// 绘制
// ---------------------------------------------------------------------------
#define COL_BG        RGB(43, 62, 81)
#define COL_EDGE_L    RGB(57, 75, 93)
#define COL_EDGE_R    RGB(33, 47, 61)
#define COL_GRID      RGB(58, 79, 99)
#define COL_GREEN     RGB(76, 200, 92)
#define COL_AMBER     RGB(245, 191, 64)
#define COL_RED       RGB(232, 72, 60)

// 纵轴映射（上限 = g_plotMaxMs，默认 200ms）。
// 0 = linear、1 = sqrt、2 = log、3 = hybrid（默认）
// hybrid：0 .. th_high 走线性，占底部 40%；th_high .. plot_max_ms 走对数，占上面 60%。
//   这样 0ms 就落在左下角原点，正常 20~40ms 贴着底边小幅跳动（看得清抖动），
//   上百毫秒的尖峰仍然明显抬起；超过 plot_max_ms 的一律压到图顶。
//   纯 log 的毛病：log(26)/log(1001)≈0.47，25ms 会画在半腰，看着像"居中"。
#define HYBRID_KNEE_CAP 0.40

static int ValueToY(int v, int top, int bottom)
{
    if (v < 0) v = 0;
    // 超出纵轴上限：先压到上限，越界样本因此落在图顶（颜色由 SevOf 判红）
    if (v > g_plotMaxMs) v = g_plotMaxMs;
    double t;
    if (g_scale == 1)      t = sqrt((double)v / (double)g_plotMaxMs);
    else if (g_scale == 2) t = log(1.0 + (double)v) / log(1.0 + (double)g_plotMaxMs);
    else if (g_scale == 3)
    {
        double knee = (double)g_thHigh;
        if (knee < 30.0)               knee = 30.0;
        if (knee > g_plotMaxMs * 0.7)  knee = g_plotMaxMs * 0.7;
        if ((double)v <= knee)
        {
            t = HYBRID_KNEE_CAP * (double)v / knee;
        }
        else
        {
            double span = log((double)g_plotMaxMs / knee);
            t = HYBRID_KNEE_CAP + (1.0 - HYBRID_KNEE_CAP) *
                (span > 0 ? log((double)v / knee) / span : 1.0);
        }
    }
    else                   t = (double)v / (double)g_plotMaxMs;
    if (t > 1.0) t = 1.0;
    return bottom - (int)(t * (bottom - top) + 0.5);
}

// 无回包样本按 timeout_ms 取值：既在右端显示具体毫秒数，也画到图顶
// （timeout_ms 默认 1000 > plot_max_ms 200，因此必然压在顶线）
static int LatToY(int rtt, int top, int bottom)
{
    return ValueToY(rtt < 0 ? g_timeoutMs : rtt, top, bottom);
}

static int SevOf(int rtt)
{
    if (rtt < 0)                return 2;      // 超时：红
    if (rtt > g_plotMaxMs)      return 2;      // 越过纵轴上限：压顶 + 红
    if (rtt >= g_thHigh)        return 2;
    if (rtt >= g_thLow)         return 1;
    return 0;
}

// 颜色索引：0=绿 1=黄 2=红 3=白（趋势线）
enum { CI_GREEN = 0, CI_AMBER = 1, CI_RED = 2, CI_WHITE = 3 };
static const COLORREF kChartColor[4] = { COL_GREEN, COL_AMBER, COL_RED, RGB(255, 255, 255) };

// 按「颜色 + 线宽」缓存画笔与画刷：整帧复用、进程生命周期内不删除。
// 旧版每帧 CreatePen + DeleteObject，而最后选入 DC 的那支在删除时仍处于选中状态，
// 删除失败 → 每帧泄漏 1 个 GDI 对象（10 Hz 约 9 个/秒），四十分钟可耗尽 10000 配额，
// 导致整个桌面停止刷新。这里改为按需创建一次后长期持有，数量恒定（≤ 4 组）。
static HPEN GetCachedPen(int ci, int width)
{
    static HPEN s_pen[4][5] = {};
    if (ci < 0) ci = 0;
    if (ci > 3) ci = 3;
    if (width < 1) width = 1;
    if (width > 4) width = 4;
    HPEN& p = s_pen[ci][width];
    if (!p) p = CreatePen(PS_SOLID, width, kChartColor[ci]);
    return p;
}

static HBRUSH GetCachedBrush(int ci)
{
    static HBRUSH s_br[3] = {};
    if (ci < 0) ci = 0;
    if (ci > 2) ci = 2;
    if (!s_br[ci]) s_br[ci] = CreateSolidBrush(kChartColor[ci]);
    return s_br[ci];
}

static void DrawSpark(HDC dc, int w, int h)
{
    int top = 4, bottom = h - 4;
    if (bottom - top < 8) { top = 1; bottom = h - 2; }

    // 阈值参考线（画笔常驻复用，避免每帧 Create/Delete）
    static HPEN s_gridPen = nullptr;
    if (!s_gridPen) s_gridPen = CreatePen(PS_SOLID, 1, COL_GRID);
    HGDIOBJ oldPen = s_gridPen ? SelectObject(dc, s_gridPen) : nullptr;
    int gy[2] = {LatToY(g_thLow, top, bottom), LatToY(g_thHigh, top, bottom)};
    for (int i = 0; i < 2; i++)
    {
        MoveToEx(dc, 3, gy[i], nullptr);
        LineTo(dc, w - 4, gy[i]);
    }
    if (oldPen) SelectObject(dc, oldPen);

    // 采样快照
    g_viewMax = -1;
    int n = (int)g_total;
    if (n > TMPING_MAX_SAMPLES) n = TMPING_MAX_SAMPLES;
    static TMPingSample buf[TMPING_MAX_SAMPLES];
    if (n > 0)
    {
        EnterCriticalSection(&g_cs);
        int start = ((int)g_head - n + TMPING_MAX_SAMPLES * 2) % TMPING_MAX_SAMPLES;
        for (int i = 0; i < n; i++) buf[i] = g_ring[(start + i) % TMPING_MAX_SAMPLES];
        LeaveCriticalSection(&g_cs);

        // 采样间距：px_per_sample 是「每个样本占多少布局单位」。
        // 折线区宽度 w 对应 (g_widthUnits - 42) 个布局单位（右侧 42 单位是数字块）。
        // 旧写法直接用 (w-7)/511，512 点挤在 237px 里、每点不足 1px 后被 clamp 到 1px，
        // 相邻样本的升降沿只隔 1 像素、又叠着 2px 画笔，整条折线糊成块状色带。
        double unitPx = (g_widthUnits > 42) ? (double)w / (double)(g_widthUnits - 42) : 1.0;
        double step = (double)g_pxPerSample * unitPx;
        if (step < 1.0) step = 1.0;
        int vis = (int)((w - 7) / step) + 1;
        if (vis < 2) vis = 2;
        if (vis > n) vis = n;
        int first = n - vis;

        // 「最大」= 当前折线可见窗内的最大**实测**延迟，**不判定丢包**。
        // 单点无回包（哪怕窗内出现好几次）都不影响这一块：丢包由「延迟」块
        // （最新一拍）和插件里的「丢包率」项负责，这里重复播报只会让峰值长期不可见
        // ——窗内约 39 个样本，2% 丢包率下就有约 55% 的时间看不到数字。
        // 只有整窗一个有效回包都没有时才没有"最大"可言，由面板显示「超时」。
        int vmax = -1;
        for (int i = 0; i < vis; i++)
        {
            int v = buf[first + i].rtt;
            if (v >= 0 && v > vmax) vmax = v;
        }
        g_viewMax = vmax;

        // ---- 柱宽与布局 ----
        // 每根柱子中心的水平间距 = px_per_sample（布局单位）× 该窗口的像素/单位。
        // 调大 px_per_sample：柱子更宽、同样宽度内点数更少 → 每点滚动位移更大（看着更快）。
        int bw = 1;
        if (g_chart == 1)
        {
            if (g_barWidth > 0) bw = (int)((double)g_barWidth * unitPx + 0.5);
            else                bw = (int)(step - 1.0);       // 自动：填满间距、留 1px 缝
            if (bw < 1)         bw = 1;
            int maxBw = (int)(step + 0.5);                    // 不允许柱子互相压盖
            if (maxBw < 1)      maxBw = 1;
            if (bw > maxBw)     bw = maxBw;
        }

        // ---- 柱状图：一个采样一根柱，从底边向上，颜色按该采样自身的延迟等级 ----
        // 柱子的高度 = 该次往返延迟（纵轴映射同折线）；颜色由单点决定，
        // 因此不再出现折线那种「上升沿红、下降沿有时黄」的混色台阶。
        if (g_chart == 1)
        {
            for (int i = 0; i < vis; i++)
            {
                const TMPingSample& s = buf[first + i];
                int x  = w - 4 - (int)((vis - 1 - i) * step + 0.5);
                int y  = LatToY(s.rtt, top, bottom);
                if (y >= bottom) y = bottom - 1;    // 0ms 也留 1px，柱子不会整根消失
                int x0 = x - bw / 2;
                RECT r = { x0, y, x0 + bw, bottom };
                HBRUSH br = GetCachedBrush(SevOf(s.rtt));
                if (br) FillRect(dc, &r, br);
            }
        }

        // ---- 趋势折线 ----
        // 柱状模式下统一纯白：线段颜色不再按「两端取更严重者」混合。
        // 旧逻辑 segSev = max(前点, 后点) 正是你看到的「蹦上去整段红、降下来有时黄」的原因：
        // 红→绿的过渡段被判为红，而 红→黄→绿 的中间一段被判为黄。
        //
        // 白线整体上移 ceil(线宽/2)：让线「骑」在柱顶之上而不是糊住柱顶。
        // 低延迟柱只有 3~6px 高，2px 线若压在柱顶，柱子就被砍掉一半、看着像加了白色帽檐。
        if (g_lineWidth > 0 && vis > 1)
        {
            int lineOff = (g_chart == 1) ? ((g_lineWidth + 1) / 2) : 0;
            int  startCi = (g_chart == 1) ? CI_WHITE : CI_GREEN;
            HPEN startPen = GetCachedPen(startCi, g_lineWidth);
            HGDIOBJ oldLinePen = startPen ? SelectObject(dc, startPen) : nullptr;
            int curCi = startCi;

            int px = 0, py = 0, psev = 0;
            for (int i = 0; i < vis; i++)
            {
                const TMPingSample& s = buf[first + i];
                int x = w - 4 - (int)((vis - 1 - i) * step + 0.5);
                int y = LatToY(s.rtt, top, bottom);
                int ly = y - lineOff;
                if (ly < top) ly = top;
                int sev = SevOf(s.rtt);
                if (i == 0) { px = x; py = ly; psev = sev; continue; }

                int useCi = (g_chart == 1) ? CI_WHITE : ((sev > psev) ? sev : psev);
                if (useCi != curCi)
                {
                    HPEN np = GetCachedPen(useCi, g_lineWidth);
                    if (np) { SelectObject(dc, np); curCi = useCi; }
                }
                MoveToEx(dc, px, py, nullptr);
                LineTo(dc, x, ly);
                px = x; py = ly; psev = sev;
            }
            if (oldLinePen) SelectObject(dc, oldLinePen);
        }

        // 折线模式下的最新点标记（柱状模式由柱本身表示，无需额外方块）
        if (g_chart == 0 && vis > 0)
        {
            int px = w - 4, py = LatToY(buf[first + vis - 1].rtt, top, bottom);
            HBRUSH dot = GetCachedBrush(SevOf(buf[first + vis - 1].rtt));
            if (dot)
            {
                RECT lr = { px - 2, py - 2, px + 2, py + 3 };
                FillRect(dc, &lr, dot);
            }
        }
    }
}

// ---------------------------------------------------------------------------
// 上层面板：左侧柱状图 + 右上「延迟」块（与皮肤右下「最大」块同尺寸）
//   位置说明（v0.7.0 起）：右上「延迟」，右下「最大」。此前相反，已按使用习惯对调：
//   最新一拍的延迟是更常被扫一眼的数字，放在上面；峰值在下。
// ---------------------------------------------------------------------------
#define COL_BORDER    RGB(70, 87, 104)
// 「延迟」「最大」两块：淡蓝底 + 深色标签 + 按阈值着色的数字
#define COL_CELL_BG   RGB(220, 233, 249)
#define COL_LABEL     RGB(26, 40, 55)
#define COL_V_GREEN   RGB(30, 158, 74)
#define COL_V_AMBER   RGB(198, 140, 0)
#define COL_V_RED     RGB(214, 56, 46)

static COLORREF SevColor(int sev)
{
    return (sev >= 2) ? COL_V_RED : ((sev == 1) ? COL_V_AMBER : COL_V_GREEN);
}

static HFONT g_fontLabel = nullptr;
static HFONT g_fontValue = nullptr;
static int   g_fontH = 0;

static void EnsureFonts(int h)
{
    if (g_fontLabel && g_fontH == h) return;
    if (g_fontLabel) { DeleteObject(g_fontLabel); g_fontLabel = nullptr; }
    if (g_fontValue) { DeleteObject(g_fontValue); g_fontValue = nullptr; }

    HDC sdc = GetDC(nullptr);
    int dpi = GetDeviceCaps(sdc, LOGPIXELSY);
    ReleaseDC(nullptr, sdc);

    double unit = (double)h / 41.0;                  // 1 布局单位 = ? 物理像素
    int labelPx = (int)(25.0 * unit / 2.0);          // 皮肤位图（2 倍图）里标签字高 25px
    if (labelPx < 8) labelPx = 8;

    g_fontLabel = CreateFontW(-labelPx, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei");
    g_fontValue = CreateFontW(-MulDiv(10, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI Semibold");
    g_fontH = h;
}

// 画一个「标签 + 数值」块（淡蓝底、深色标签、数值按阈值着色）
static void DrawCellText(HDC dc, int x0, int x1, int h,
                         const wchar_t* label, const wchar_t* value, COLORREF valueColor, int padTop)
{
    EnsureFonts(h);
    int split = (int)(h * 0.49 + 0.5);

    SetBkMode(dc, TRANSPARENT);

    RECT r1 = {x0, padTop, x1, split + padTop};
    SetTextColor(dc, COL_LABEL);
    HGDIOBJ old = SelectObject(dc, g_fontLabel);
    DrawTextW(dc, label, -1, &r1, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    RECT r2 = {x0, split, x1, h};
    SetTextColor(dc, valueColor);
    SelectObject(dc, g_fontValue);
    DrawTextW(dc, value, -1, &r2, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    SelectObject(dc, old);
}

// 最新一个采样的 RTT 原值：-1 表示该次 ping 无回包（真超时）。
// 注意「无数据」与「超时」都是 -1，调用方需用 g_total 区分。
static int LatestLatency()
{
    if (g_total <= 0) return -1;
    EnterCriticalSection(&g_cs);
    int idx = ((int)g_head - 1 + TMPING_MAX_SAMPLES) % TMPING_MAX_SAMPLES;
    int rtt = g_ring[idx].rtt;
    LeaveCriticalSection(&g_cs);
    return rtt;
}

// 「延迟」块文案：跟最新一拍走，四态（-- / 具体毫秒 / 400+ / 超时）。
// 「超时」只表示"等满 timeout_ms 一个字节都没回来"，与"慢"（有回包但 >= slow_show_ms）
// 是两件不同的事：前者是丢包，后者是拥塞，分开显示才不会被互相掩盖。
static void FormatLatencyText(wchar_t* buf, COLORREF* col)
{
    int lat = LatestLatency();
    if (g_total <= 0)
    {
        lstrcpyW(buf, L"--");                       // 还没采到任何数据
        *col = SevColor(0);
    }
    else if (lat < 0)
    {
        lstrcpyW(buf, L"超时");
        *col = COL_V_RED;
    }
    else if (lat >= g_slowShowMs)
    {
        wsprintfW(buf, L"%d+", g_slowShowMs);       // 慢到越过阈值：饱和显示，不再区分 500/600/800
        *col = COL_V_RED;
    }
    else
    {
        wsprintfW(buf, L"%d", lat);                 // 阈值以内给具体毫秒
        *col = SevColor(SevOf(lat));
    }
}

// 「最大」块文案：可见窗内的最大**实测**延迟，**不判定丢包**。
// 单点无回包（哪怕窗内出现好几次）都不影响这一块：丢包由「延迟」块（最新一拍）
// 与插件里的「丢包率」项负责，这里重复播报只会让峰值长期不可见。
// 只有整窗一个有效回包都没有时才没有"最大"可言，显示「超时」。
static void FormatMaxText(wchar_t* buf, COLORREF* col)
{
    if (g_total <= 0)
    {
        lstrcpyW(buf, L"--");
        *col = SevColor(0);
    }
    else if (g_viewMax < 0)
    {
        lstrcpyW(buf, L"超时");
        *col = COL_V_RED;
    }
    else if (g_viewMax >= g_slowShowMs)
    {
        wsprintfW(buf, L"%d+", g_slowShowMs);
        *col = COL_V_RED;
    }
    else
    {
        wsprintfW(buf, L"%d", g_viewMax);
        *col = SevColor(SevOf(g_viewMax));
    }
}

static void DrawPanel(HDC dc, int w, int h)
{
    RECT all = {0, 0, w, h};
    HBRUSH bg = CreateSolidBrush(COL_BG);
    FillRect(dc, &all, bg);
    DeleteObject(bg);

    // 右上「延迟」块：直接按皮肤布局单位取列（158..200），
    // 与下层「最大」块（同样按 158*sc 定位）逐像素对齐，
    // 不能再按 h*42/41 反算 —— 那会在 150% 缩放下差 1px，接缝处出现台阶。
    double sc = (double)w / 200.0;
    int cellX = (int)(158.0 * sc + 0.5);
    if (cellX < 8)     cellX = 8;
    if (cellX > w - 8) cellX = w - 8;

    if (cellX > 6) DrawSpark(dc, cellX, h);

    if (w - cellX > 6)
    {
        RECT cr = {cellX, 0, w, h};
        HBRUSH ob = CreateSolidBrush(COL_CELL_BG);
        FillRect(dc, &cr, ob);
        DeleteObject(ob);

        wchar_t buf[24];
        COLORREF vcol;
        FormatLatencyText(buf, &vcol);

        // 与皮肤下半层「最大」块的标签位置对齐（比视觉居中低约 2px）
        int pad = (int)(h * 0.045 + 0.5);
        DrawCellText(dc, cellX, w, h, L"延迟", buf, vcol, pad);
    }

    // 外框：只补一条左缘，颜色取皮肤左缘的 rgb(57,75,93)。
    // 顶端不画线 —— 皮肤位图的顶边本来就没有整条边框（只有左角一小段极淡高光），
    // 之前画的整幅顶边线会压出一条浅灰杠，在蓝色块上方和转角处格外显眼。
    HPEN pLeft = CreatePen(PS_SOLID, 1, COL_EDGE_L);
    HGDIOBJ old = SelectObject(dc, pLeft);
    MoveToEx(dc, 0, 0, nullptr); LineTo(dc, 0, h);
    DeleteObject(SelectObject(dc, old));
}

// ---------------------------------------------------------------------------
// 右下「最大」块：TrafficMonitor 皮肤里的文字颜色是静态的（skin.xml 里写死），
// 无法按数值变色。所以由本进程在该块位置叠一个同尺寸窗口，整块重绘：
// 淡蓝底 + 深色「最大」 + 按阈值着色的毫秒数。皮肤里该块只当备用画面。
// ---------------------------------------------------------------------------
static void DrawMaxCell(HDC dc, int w, int h)
{
    RECT all = {0, 0, w, h};
    HBRUSH bg = CreateSolidBrush(COL_CELL_BG);
    FillRect(dc, &all, bg);
    DeleteObject(bg);

    wchar_t buf[24];
    COLORREF col;
    FormatMaxText(buf, &col);

    int pad = (int)(h * 0.045 + 0.5);
    DrawCellText(dc, 0, w, h, L"最大", buf, col, pad);
}

// ---------------------------------------------------------------------------
// 双缓冲
// ---------------------------------------------------------------------------
static void EnsureBackbuffer(HDC dc, HBITMAP* bmp, HDC* mdc, int* bw, int* bh, int w, int h)
{
    if (*mdc && w == *bw && h == *bh) return;
    if (*bmp) { DeleteObject(*bmp); *bmp = nullptr; }
    if (*mdc) { DeleteDC(*mdc); *mdc = nullptr; }

    *mdc = CreateCompatibleDC(dc);
    *bmp = CreateCompatibleBitmap(dc, w, h);
    SelectObject(*mdc, *bmp);
    *bw = w; *bh = h;
}

static void EnsureBackbuffer(int w, int h)
{
    HDC screen = GetDC(nullptr);
    EnsureBackbuffer(screen, &g_memBmp, &g_memDC, &g_bufW, &g_bufH, w, h);
    ReleaseDC(nullptr, screen);
}

static void EnsureBackbufferCell(int w, int h)
{
    HDC screen = GetDC(nullptr);
    EnsureBackbuffer(screen, &g_memBmp2, &g_memDC2, &g_buf2W, &g_buf2H, w, h);
    ReleaseDC(nullptr, screen);
}

// ---------------------------------------------------------------------------
// 贴边定位
// ---------------------------------------------------------------------------
static BOOL CALLBACK EnumTmProc(HWND h, LPARAM lp)
{
    wchar_t cls[128] = L"";
    GetClassNameW(h, cls, 128);
    if (wcsncmp(cls, L"TrafficMonitor", 14) != 0) return TRUE;
    if (!IsWindowVisible(h)) return TRUE;
    RECT r;
    if (!GetWindowRect(h, &r)) return TRUE;
    if (r.right - r.left < 40 || r.bottom - r.top < 20) return TRUE;
    *(HWND*)lp = h;
    return FALSE;
}

static HWND FindTmWindow()
{
    HWND found = nullptr;
    EnumWindows(EnumTmProc, (LPARAM)&found);
    return found;
}

static bool ProcessAlive(DWORD pid)
{
    if (pid == 0) return false;
    HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    DWORD code = 0;
    bool alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
    CloseHandle(h);
    return alive;
}

// ---------------------------------------------------------------------------
// 完整性级别自检（v0.6.2）
//
// 症状：延迟柱状图和右上「最大」整块消失，右下「延迟」还在。
// 真因：TrafficMonitor.exe 的清单要求管理员权限，出生即 High；
//       叠加层若是被 HKCU\...\Run 拉起的，出生只有 Medium。
//       Windows 的 UIPI 规定低完整性进程不得改变高完整性窗口的 z 序，
//       于是 PlaceAboveSkin() 里的插层和退路 HWND_TOPMOST 全被静默拒绝，
//       两个窗口一起被皮肤位图盖住，只剩另一个窗口的「延迟」侥幸可见。
//
// 本进程没法自我提权：CreateProcessWithTokenW 要 SeImpersonatePrivilege（Medium 没有），
// ShellExecute "runas" 会每次开机弹 UAC。所以正确做法是「让位重来」——
// 发现自身 IL 低于 TM 就退出，由 TM 进程内的 TMJitter.EnsureGraph() 用 CreateProcess
// 重新拉起；子进程继承 TM 的令牌，完整性级别自然对齐。
// ---------------------------------------------------------------------------
static DWORD RidFromToken(HANDLE tok)
{
    DWORD len = 0;
    GetTokenInformation(tok, TokenIntegrityLevel, nullptr, 0, &len);
    if (len == 0) return 0;
    BYTE* buf = (BYTE*)HeapAlloc(GetProcessHeap(), 0, len);
    if (!buf) return 0;
    DWORD rid = 0;
    if (GetTokenInformation(tok, TokenIntegrityLevel, buf, len, &len))
    {
        TOKEN_MANDATORY_LABEL* tml = (TOKEN_MANDATORY_LABEL*)buf;
        if (tml->Label.Sid)
        {
            DWORD cnt = (DWORD)*GetSidSubAuthorityCount(tml->Label.Sid);
            if (cnt > 0)
            {
                DWORD* sub = GetSidSubAuthority(tml->Label.Sid, cnt - 1);
                if (sub) rid = *sub;
            }
        }
    }
    HeapFree(GetProcessHeap(), 0, buf);
    return rid;
}

static DWORD IntegrityLevelSelf()
{
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return 0;
    DWORD rid = RidFromToken(tok);
    CloseHandle(tok);
    return rid;
}

// 读别人进程的 IL 只需要「读」权限：PROCESS_QUERY_LIMITED_INFORMATION（Vista 起的
// 受限查询）允许低 IL 进程打开高 IL 进程，令牌的 TOKEN_QUERY 也不受 NO_WRITE_UP 约束。
static DWORD IntegrityLevelOf(DWORD pid)
{
    if (!pid) return 0;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return 0;
    HANDLE tok = nullptr;
    DWORD rid = 0;
    if (OpenProcessToken(p, TOKEN_QUERY, &tok))
    {
        rid = RidFromToken(tok);
        CloseHandle(tok);
    }
    CloseHandle(p);
    return rid;
}

static void HideBoth()
{
    if (g_hwnd && IsWindowVisible(g_hwnd)) ShowWindow(g_hwnd, SW_HIDE);
    if (g_hwndCell && IsWindowVisible(g_hwndCell)) ShowWindow(g_hwndCell, SW_HIDE);
}

// 自身权限低于 TM 时返回 false，并已请求退出（让位给 TM 以相同权限重新拉起）。
// 反过来（自身 High、TM 偏低）不需要处理：UIPI 只拦"向上改"，高改低是允许的。
static bool IntegrityOk()
{
    if (!g_tmPid) return true;
    DWORD self = IntegrityLevelSelf();
    DWORD tm   = IntegrityLevelOf(g_tmPid);
    if (!self || !tm) return true;              // 读不到就不做判断，别误杀
    if (self >= tm) return true;

    char buf[96];
    wsprintfA(buf, "exit: integrity mismatch self=0x%x tm=0x%x", (unsigned)self, (unsigned)tm);
    LogEvent(buf);
    HideBoth();
    PostQuitMessage(0);
    return false;
}

// 下层「延迟」块的位置：皮肤第 158..200 布局单位那一列，整层高。
// 缩放用皮肤宽度反算（200 布局单位），高度会因取整差 1px，用宽度更准。
static void PlaceAboveSkin(HWND h, int x, int y, int w, int hgt, UINT extraFlags);

static void PositionCell(const RECT& r, int w, int h, int cellY, int hCell)
{
    double ideal = 200.0 * (double)h / 41.0;         // 宽版应有的宽度（h 是单排高度）
    if (ideal > 1.0)
    {
        double ratio = (double)w / ideal;
        if (ratio < 0.9 || ratio > 1.1)              // 不是宽版：窄版皮肤没有这一列
        {
            if (IsWindowVisible(g_hwndCell)) ShowWindow(g_hwndCell, SW_HIDE);
            return;
        }
    }
    double sc = (double)w / 200.0;
    int cw = (int)(42.0 * sc + 0.5);
    int cx = r.left + (int)(158.0 * sc + 0.5);
    int cy = cellY;

    // TrafficMonitor 每次刷新会把自己重新提上来，所以每个 tick（100ms）都要重新插一次，
    // 否则这块会被皮肤盖住、露出皮肤里的备用画面
    PlaceAboveSkin(g_hwndCell, cx, cy, cw, hCell, SWP_SHOWWINDOW);
}

// 把窗口插到"皮肤紧上方"这一格，而不是 HWND_TOPMOST（置顶带最上面）。
//
// 这一条是整个方案的关键：皮肤上面盖了什么（TM 自己的提示框、设置对话框、
// PixPin 贴图、前置全屏程序），我们的两层就应该跟着一起被盖住 —— 因为我们是
// 皮肤的一部分，不是浮在桌面最上层的一块贴纸。用 HWND_TOPMOST 抬到最顶，
// 就会出现"提示框都弹出来了，折线图和延迟块还浮在人家白框上面"。
//
// 皮肤自己若是 TOPMOST，我们也要保持 TOPMOST 才能插得进同一层；
// 皮肤若被设成普通窗口，我们得跟着降级，否则会永远压在所有窗口上面。
// 本窗口是否排在皮肤之上（z 序更靠前）。用来校验插层结果，不靠假设。
static bool IsAboveSkin(HWND h)
{
    if (!h || !g_tmWnd || !IsWindow(g_tmWnd)) return false;
    for (HWND w = GetTopWindow(nullptr); w; w = GetWindow(w, GW_HWNDNEXT))
    {
        if (w == h) return true;            // 先遇到自己 => 自己在皮肤上面
        if (w == g_tmWnd) return false;     // 先遇到皮肤 => 自己在下面
    }
    return false;
}

// TM 自己的、可见的、且与皮肤矩形相交的弹窗（信息提示框 / 右键菜单 / 设置框）。
// 我们要排在它**下面**：它是 TM 弹出来的，理应在最上面，盖住我们才是正常观感。
static HWND FindTmPopupOverSkin()
{
    RECT s;
    if (!g_tmWnd || !GetWindowRect(g_tmWnd, &s)) return nullptr;

    for (HWND w = GetTopWindow(nullptr); w; w = GetWindow(w, GW_HWNDNEXT))
    {
        if (w == g_tmWnd) break;
        if (w == g_hwnd || w == g_hwndCell) continue;
        if (!IsWindowVisible(w)) continue;

        DWORD pid = 0;
        GetWindowThreadProcessId(w, &pid);
        if (pid != g_tmPid) continue;

        RECT o;
        if (!GetWindowRect(w, &o)) continue;
        if (o.right - o.left < 8 || o.bottom - o.top < 8) continue;
        if (o.right <= s.left || o.left >= s.right ||
            o.bottom <= s.top || o.top >= s.bottom) continue;   // 不相交
        return w;
    }
    return nullptr;
}

static void PlaceAboveSkin(HWND h, int x, int y, int w, int hgt, UINT extraFlags)
{
    if (!h) return;
    if (!g_tmWnd || !IsWindow(g_tmWnd)) return;

    LONG skinEx = GetWindowLongW(g_tmWnd, GWL_EXSTYLE);
    LONG mineEx = GetWindowLongW(h, GWL_EXSTYLE);
    bool skinTop = (skinEx & WS_EX_TOPMOST) != 0;

    if (!skinTop && (mineEx & WS_EX_TOPMOST))
        SetWindowPos(h, HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);

    // 第一步：位置 + 显隐，不带 z 序。这一步几乎不会失败。
    SetWindowPos(h, nullptr, x, y, w, hgt,
                 SWP_NOZORDER | SWP_NOACTIVATE | extraFlags);

    // 第二步：调 z 序。
    // SetWindowPos 的 hWndInsertAfter 语义是"把本窗口排在锚点**之后（下方）**"（已用受控窗口验证）。
    // 锚点选择：
    //   ① TM 有弹窗压在皮肤上 → 锚点取该弹窗，我们排在它下面（弹窗在上、我们在下、皮肤在最下）
    //   ② 没有弹窗 → 锚点取"皮肤正上方那个窗口"，我们排在它下面，即紧贴皮肤上沿
    // 注意绝不能直接传皮肤句柄：那是把自己压到皮肤**下面**，整块会被皮肤位图盖住。
    HWND anchor = FindTmPopupOverSkin();
    if (!anchor) anchor = GetWindow(g_tmWnd, GW_HWNDPREV);
    while (anchor && (anchor == g_hwnd || anchor == g_hwndCell || anchor == h))
        anchor = GetWindow(anchor, GW_HWNDPREV);

    SetWindowPos(h, anchor ? anchor : HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);

    // 校验：插完必须真的在皮肤之上。不在（跨进程 z 序被拒、锚点被销毁等）就退到置顶，
    // 宁可压在弹窗上面，也不能整块消失。
    if (!IsAboveSkin(h))
    {
        SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        static int fb = 0;
        if (++fb % 50 == 1)
        {
            // 置顶也没成功，说明不是"锚点选错"，而是权限不够（UIPI 连置顶一起拒）。
            // 这一行是排查"柱子整块不见了"的唯一线索，别把它当正常现象。
            LogEvent(IsAboveSkin(h) ? "z fallback: topmost"
                                    : "z blocked: uipi (integrity mismatch, see --ildiag)");
        }
    }
}



// 取窗口所在显示器的 DPI（Win10 1607+ 的 GetDpiForWindow）。
// 取不到（老系统）返回 0，调用方退回「按宽 200 单位反算」的旧估算。
typedef UINT(WINAPI* PFN_GetDpiForWindowT)(HWND);
static int WindowDpi(HWND h)
{
    static PFN_GetDpiForWindowT s_fn = nullptr;
    static bool s_inited = false;
    if (!s_inited)
    {
        s_inited = true;
        HMODULE u = GetModuleHandleW(L"user32.dll");
        if (u) s_fn = (PFN_GetDpiForWindowT)(void*)GetProcAddress(u, "GetDpiForWindow");
    }
    if (!s_fn || !h) return 0;
    return (int)s_fn(h);
}

// 让两层叠加窗跟 TrafficMonitor 主窗同样透明（v0.7.1）。
// TM 主窗是 WS_EX_LAYERED + LWA_ALPHA（设置里的「透明度」：100 → 255，80 → 204）。
// 我们若固定 255，叠在上面的柱状图面板和「延迟/最大」块就比下面的皮肤更实、发黑 ——
// v0.7.0 之前 TM 的配置在程序目录（模板里 transparency = 100）所以看不出来；
// TM 改读 AppData 默认配置（transparency = 80）后，上半截明显比下半截深。
// 直接读 TM 主窗当前 alpha 同步过来：TM 里改透明度，叠加层跟着变，永远一致。
static void ApplySameAlpha()
{
    static int s_last = -1;
    int alpha = 255;
    if (g_tmWnd && IsWindow(g_tmWnd))
    {
        BYTE a = 0;
        DWORD key = 0, flags = 0;
        if (GetLayeredWindowAttributes(g_tmWnd, &key, &a, &flags) && (flags & LWA_ALPHA) && a > 0)
            alpha = (int)a;
    }
    if (alpha == s_last) return;
    s_last = alpha;
    if (g_hwnd)     SetLayeredWindowAttributes(g_hwnd, 0, (BYTE)alpha, LWA_ALPHA);
    if (g_hwndCell) SetLayeredWindowAttributes(g_hwndCell, 0, (BYTE)alpha, LWA_ALPHA);
}

static void UpdatePosition()
{
    if (g_tmWnd && !IsWindow(g_tmWnd)) g_tmWnd = nullptr;

    if (!g_tmWnd)
    {
        g_tmWnd = FindTmWindow();
        if (g_tmWnd) GetWindowThreadProcessId(g_tmWnd, &g_tmPid);
    }

    if (!g_tmWnd)
    {
        if (IsWindowVisible(g_hwnd)) ShowWindow(g_hwnd, SW_HIDE);
        if (g_hwndCell && IsWindowVisible(g_hwndCell)) ShowWindow(g_hwndCell, SW_HIDE);
        // 皮肤窗口暂时消失（换皮肤、重启 TM、隐藏）时只隐藏自己；
        // 只有等够 30 秒、且曾经锁定过 TM、且该进程确实退了，才认为用户不要折线图了
        if (++g_missCount > 300 && g_tmPid != 0 && !ProcessAlive(g_tmPid))
        {
            LogEvent("exit: TrafficMonitor process gone");
            PostQuitMessage(0);
        }
        // 从来没见过 TM（典型：开机时被 HKCU\...\Run 抢先拉起，而 TM 还没起来）：
        // 这种孤儿实例没有任何意义，白占一个 TCP/IP 心跳线程；TM 起来后由插件的
        // 守护以相同权限重新拉起，比在这里硬等更干净。
        if (g_tmPid == 0 && ++g_neverDockCount > 600)
        {
            LogEvent("exit: no TrafficMonitor for 60s (orphan autostart)");
            PostQuitMessage(0);
        }
        return;
    }

    g_missCount = 0;
    g_neverDockCount = 0;

    // 权限错配自检：每 2 秒查一次（读令牌，开销小），发现低于 TM 立刻让位退出。
    // 放在这里而不是只在启动时查一次 —— 开机顺序决定谁先起来，错配可能在任意时刻才成立。
    {
        ULONGLONG now = GetTickCount64();
        if (now - g_lastIlCheck > 2000)
        {
            g_lastIlCheck = now;
            if (!IntegrityOk()) return;      // 已请求退出，本轮不再画
        }
    }

    if (!g_loggedDock)
    {
        g_loggedDock = true;
        char buf[80];
        wsprintfA(buf, "docked tm_pid=%d il_self=0x%x il_tm=0x%x",
                  (int)g_tmPid, (unsigned)IntegrityLevelSelf(), (unsigned)IntegrityLevelOf(g_tmPid));
        LogEvent(buf);
    }

    RECT r;
    if (!GetWindowRect(g_tmWnd, &r)) return;

    // 皮肤自己被 TM 藏了（"隐藏悬浮窗"/热键）时，这两层也必须跟着消失
    if (!IsWindowVisible(g_tmWnd))
    {
        if (IsWindowVisible(g_hwnd)) ShowWindow(g_hwnd, SW_HIDE);
        if (g_hwndCell && IsWindowVisible(g_hwndCell)) ShowWindow(g_hwndCell, SW_HIDE);
        return;
    }

    // 皮肤是 200x82 的双层：上半层由本窗口整块重绘（柱状图 + 右上「延迟」），
    // 下半层是皮肤自己的网速 / CPU / 内存那一排，右下角那一格由 g_hwndCell 接管成「最大」。
    // 两层都在皮肤窗口的矩形"里面"，所以鼠标压上去时能穿透到底下的皮肤 ——
    // TM 的信息弹窗是靠"鼠标在皮肤窗口内"触发的，压在窗口外面就永远不会弹。
    int w      = r.right - r.left;
    int hTotal = r.bottom - r.top;
    if (w < 8 || hTotal < 8) return;

    // 皮肤形态识别（v0.7.0）：
    // 旧写法用 unitsH = hTotal * 200 / w > 60 判断"是否双层"，前提是皮肤宽度恒为 200 单位。
    // 一旦 TrafficMonitor 实际显示的不是本组件的 200×82 皮肤，这个式子就会说谎：
    //   典型：TM 把配置存到了 %APPDATA%\TrafficMonitor\config.ini，那份默认配置是
    //   「皮肤11」90×41 单层且关掉了 CPU/内存显示 —— unitsH = 41*200/90 = 91 > 60，
    //   叠加层于是把上半排糊到 41 高的皮肤上、把数字块贴到面板右侧，屏幕上是
    //   「柱状图盖住半行网速、延迟/最大浮在面板外」。
    // 改为按真实像素核对：DPI 缩放 sc 下，200×82 必为 200sc × 82sc，旧单层 200×41 必为
    // 200sc × 41sc；两者都不是就隐藏两层并写一次日志 —— 宁可没有图，也不画错位的东西。
    int dpi = WindowDpi(g_tmWnd);
    double sc = (dpi > 0) ? (double)dpi / 96.0 : (double)w / 200.0;   // 1 布局单位 = 多少物理像素
    int tol = (int)(3.0 * sc + 0.5);
    if (tol < 2) tol = 2;
    int expW   = (int)(200.0 * sc + 0.5);
    int expH82 = (int)(82.0 * sc + 0.5);
    int expH41 = (int)(41.0 * sc + 0.5);
    bool wOk    = (w >= expW - tol && w <= expW + tol);
    bool dual   = wOk && (hTotal >= expH82 - tol && hTotal <= expH82 + tol);
    bool single = wOk && !dual && (hTotal >= expH41 - tol && hTotal <= expH41 + tol);

    if (!dual && !single)
    {
        if (IsWindowVisible(g_hwnd)) ShowWindow(g_hwnd, SW_HIDE);
        if (g_hwndCell && IsWindowVisible(g_hwndCell)) ShowWindow(g_hwndCell, SW_HIDE);
        static int s_lastW = 0, s_lastH = 0;
        if (w != s_lastW || hTotal != s_lastH)
        {
            s_lastW = w; s_lastH = hTotal;
            char buf[160];
            wsprintfA(buf, "hide: unsupported skin %dx%d (dpi=%d); need 200x82 or 200x41, overlay hidden",
                      w, hTotal, dpi);
            LogEvent(buf);
        }
        return;
    }

    int hRow, y;
    int cellY, cellH;
    if (dual)
    {
        hRow  = hTotal / 2;
        y     = r.top;
        cellY = r.top + hRow;
        cellH = hTotal - hRow;
    }
    else
    {
        hRow  = hTotal;
        y     = r.top - hTotal;
        if (y < 0) y = r.bottom;     // 皮肤贴到屏幕顶部时改放下方，避免被裁掉
        cellY = r.top;
        cellH = hTotal;
    }

    // 每拍都重新插一次（位置+z 序）：位置是为了拖动跟手，z 序是为了
    // 始终紧贴在皮肤正上方 —— 皮肤上面跳出提示框/设置框时，它们也在我们上面。
    ApplySameAlpha();                       // 透明度对齐 TM 主窗（TM 设置里改透明度也能跟上）
    PlaceAboveSkin(g_hwnd, r.left, y, w, hRow, SWP_SHOWWINDOW);
    if (g_hwndCell) PositionCell(r, w, hRow, cellY, cellH);
}

// ---------------------------------------------------------------------------
// 实时跟随：皮肤窗口移动/缩放时系统会发 EVENT_OBJECT_LOCATIONCHANGE，
// 用 WINEVENT_OUTOFCONTEXT 挂在本进程消息循环里，拖动时按帧同步位置，
// 否则 100ms 轮询会让上下两层"错开一截"，就是用户看到的割裂。
// ---------------------------------------------------------------------------
static HWINEVENTHOOK g_hookLoc = nullptr;
static HWINEVENTHOOK g_hookMove = nullptr;

static void CALLBACK WinEventProc(HWINEVENTHOOK, DWORD ev, HWND hwnd,
                                  LONG idObject, LONG idChild, DWORD, DWORD)
{
    if (ev == EVENT_OBJECT_LOCATIONCHANGE)
    {
        if (hwnd && hwnd == g_tmWnd && idObject == OBJID_WINDOW && idChild == 0)
            UpdatePosition();
        return;
    }
    if (ev == EVENT_SYSTEM_MOVESIZESTART)
    {
        if (g_tmWnd && hwnd == g_tmWnd) SetTimer(g_hwnd, 2, 16, nullptr);
        return;
    }
    if (ev == EVENT_SYSTEM_MOVESIZEEND)
    {
        KillTimer(g_hwnd, 2);
        UpdatePosition();
    }
}

static void InstallTracking()
{
    g_hookLoc = SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE,
                                nullptr, WinEventProc, 0, 0,
                                WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    g_hookMove = SetWinEventHook(EVENT_SYSTEM_MOVESIZESTART, EVENT_SYSTEM_MOVESIZEEND,
                                 nullptr, WinEventProc, 0, 0,
                                 WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    LogEventF("win event hook loc", g_hookLoc ? 1 : 0);
    LogEventF("win event hook move", g_hookMove ? 1 : 0);
}

// ---------------------------------------------------------------------------
// 窗口过程
// ---------------------------------------------------------------------------
static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_ERASEBKGND:
        return 1;

    case WM_NCHITTEST:
        if (hwnd == g_hwndCell) return HTTRANSPARENT;
        break;

    case WM_PAINT:
    {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        int w = rc.right - rc.left, h = rc.bottom - rc.top;
        if (w > 0 && h > 0)
        {
            if (hwnd == g_hwndCell)
            {
                EnsureBackbufferCell(w, h);
                DrawMaxCell(g_memDC2, w, h);
                BitBlt(dc, 0, 0, w, h, g_memDC2, 0, 0, SRCCOPY);
            }
            else
            {
                EnsureBackbuffer(w, h);
                DrawPanel(g_memDC, w, h);
                BitBlt(dc, 0, 0, w, h, g_memDC, 0, 0, SRCCOPY);
            }
        }
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_TIMER:
        UpdatePosition();
        InvalidateRect(g_hwnd, nullptr, FALSE);
        if (g_hwndCell) InvalidateRect(g_hwndCell, nullptr, FALSE);
        return 0;

    case WM_ENDSESSION:
        if (wp) LogEvent("exit: windows session ends");
        return 0;

    case WM_DESTROY:
        if (hwnd == g_hwnd) PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---------------------------------------------------------------------------
// 截图自检模式：TMGraph.exe --snapshot out.bmp
// ---------------------------------------------------------------------------
// 把一块自绘内容存成 32 位 BMP：fn 负责往 dc 上画
typedef void (*RenderFn)(HDC, int, int);

static void SaveSurface(const wchar_t* path, int w, int h, RenderFn fn)
{
    BITMAPINFO bi;
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    HDC screen = GetDC(nullptr);
    HDC dc = CreateCompatibleDC(screen);
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(dc, bmp);
    fn(dc, w, h);
    SelectObject(dc, old);

    BITMAPFILEHEADER bf;
    memset(&bf, 0, sizeof(bf));
    bf.bfType = 0x4D42;
    bf.bfOffBits = sizeof(bf) + sizeof(BITMAPINFOHEADER);
    bf.bfSize = bf.bfOffBits + w * h * 4;

    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f != INVALID_HANDLE_VALUE)
    {
        DWORD wr = 0;
        WriteFile(f, &bf, sizeof(bf), &wr, nullptr);
        WriteFile(f, &bi.bmiHeader, sizeof(BITMAPINFOHEADER), &wr, nullptr);
        WriteFile(f, bits, w * h * 4, &wr, nullptr);
        CloseHandle(f);
    }
    DeleteObject(bmp);
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
}

static void SnapOut(wchar_t* out, const wchar_t* path, const wchar_t* suffix)
{
    lstrcpyW(out, path);
    wchar_t* dot = wcsrchr(out, L'.');
    const wchar_t* bs = wcsrchr(out, L'\\');
    if (dot && (!bs || dot > bs)) lstrcpyW(dot, suffix);
    else                          lstrcatW(out, suffix);
}

static void SnapshotMode(const wchar_t* path)
{
    ULONGLONG t = GetTickCount64();
    // 铺满整个环形缓冲（512 点 ≈ 51 秒），按真实运行时的密度渲染，
    // 才能看出「1 像素/样本」下的实际观感。
    for (int i = 0; i < TMPING_MAX_SAMPLES; i++)
    {
        int rtt = 22 + (int)(3.0 * sin(i * 0.7)) + (i % 3);   // 基线 21~27ms 小幅抖动
        if (i >= 300 && i < 309)  rtt = 220 + (i % 6);        // 压顶但仍有回包
        if (i >= 340 && i < 347)  rtt = 700;
        if (i == 360)             rtt = -1;                   // 无回包
        if (i >= 420 && i < 433)  rtt = 95 + (i % 70);        // 黄 / 红 过渡
        if (i >= 460 && i < 467)  rtt = 48 + (i % 25);        // 黄
        if (i >= 490 && i < 501)  rtt = 260 + (i % 200);
        if (i == TMPING_MAX_SAMPLES - 1) rtt = 430;           // 越过 400 → 「延迟」显示「400+」
        PushSample(t + i * 100, rtt);
    }

    // 上层面板（200×41 布局单位 @150% = 300×61）：柱状图 + 右上「延迟」
    SaveSurface(path, 300, 61, DrawPanel);

    // 右下「最大」块（42×41 布局单位 @150% = 63×61），
    // 用于核对「超时」二字在该宽度下是否被裁切；此时可见窗峰值 430 → 「400+」
    wchar_t cp[MAX_PATH];
    SnapOut(cp, path, L"-max.bmp");
    SaveSurface(cp, 63, 61, DrawMaxCell);

    // 阈值以内：最新一拍 350ms → 右上「延迟」必须是具体数字「350」，不能被饱和掉
    PushSample(t + (unsigned long long)(TMPING_MAX_SAMPLES - 1) * 100 + 50, 350);
    wchar_t cpm[MAX_PATH];
    SnapOut(cpm, path, L"-lat-350.bmp");
    SaveSurface(cpm, 300, 61, DrawPanel);          // 该帧同时刷新 g_viewMax = 350
    wchar_t cpm2[MAX_PATH];
    SnapOut(cpm2, path, L"-max-350.bmp");
    SaveSurface(cpm2, 63, 61, DrawMaxCell);

    // 最新样本无回包 → 右上「延迟」必须显示「超时」（右下「最大」不受单点丢包影响）
    PushSample(t + (unsigned long long)TMPING_MAX_SAMPLES * 100 + 1, -1);
    wchar_t cpt[MAX_PATH];
    SnapOut(cpt, path, L"-lat-timeout.bmp");
    SaveSurface(cpt, 300, 61, DrawPanel);

    // 关键回归：窗内**有**丢包但峰值只有 350 → 「最大」必须显示「350」，不能变成「超时」。
    // 老规则是"窗内出现一个无回包就整块「超时」"，会在 2% 丢包时遮蔽一半以上时间的峰值。
    for (int i = 0; i < 60; i++)
    {
        int rtt = (i == 55) ? -1 : 350;                        // 倒数第 6 个样本丢包
        PushSample(t + (unsigned long long)(TMPING_MAX_SAMPLES + 200 + i) * 100, rtt);
    }
    // 先画一次面板：g_viewMax 在 DrawSpark 里按可见窗重算，DrawMaxCell 只读它。
    // 实机里两块由同一个 WM_TIMER 成对失效，顺序天然成立；快照模式需手动补这一拍。
    wchar_t cpd0[MAX_PATH];
    SnapOut(cpd0, path, L"-drop.bmp");
    SaveSurface(cpd0, 300, 61, DrawPanel);
    wchar_t cpd[MAX_PATH];
    SnapOut(cpd, path, L"-max-drop.bmp");
    SaveSurface(cpd, 63, 61, DrawMaxCell);

    // 整窗无回包 → 「延迟」与「最大」都必须是「超时」，不能出现被 timeout_ms 填出来的数字
    for (int i = 0; i < 80; i++)
        PushSample(t + (unsigned long long)(TMPING_MAX_SAMPLES + 10 + i) * 100, -1);
    wchar_t cp3[MAX_PATH];
    SnapOut(cp3, path, L"-blackout.bmp");
    SaveSurface(cp3, 300, 61, DrawPanel);
    wchar_t cp4[MAX_PATH];
    SnapOut(cp4, path, L"-max-timeout.bmp");
    SaveSurface(cp4, 63, 61, DrawMaxCell);
}

// ---------------------------------------------------------------------------
// 入口
// ---------------------------------------------------------------------------
// MinGW 头文件可能缺少 DPI 感知声明，手动取地址
typedef BOOL(WINAPI* PFN_SetProcessDpiAwarenessContext)(HANDLE);

static void MakeDpiAware()
{
    HMODULE u = GetModuleHandleW(L"user32.dll");
    PFN_SetProcessDpiAwarenessContext p =
        (PFN_SetProcessDpiAwarenessContext)GetProcAddress(u, "SetProcessDpiAwarenessContext");
    if (p && p((HANDLE)-4)) return;                 // PER_MONITOR_AWARE_V2
    p = (PFN_SetProcessDpiAwarenessContext)GetProcAddress(u, "SetProcessDpiAwarenessContext");
    if (p && p((HANDLE)-3)) return;                 // PER_MONITOR_AWARE
    // 兜底：系统级 DPI 感知
    typedef BOOL(WINAPI* PFN_SetProcessDPIAware)(void);
    PFN_SetProcessDPIAware q = (PFN_SetProcessDPIAware)GetProcAddress(u, "SetProcessDPIAware");
    if (q) q();
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR, int)
{
    MakeDpiAware();

    InitializeCriticalSection(&g_cs);
    LoadConfig();

    const wchar_t* cmd = GetCommandLineW();

    // --ildiag：只做一次权限比对，往 TMGraph.log 写一行就退出。
    // 给"柱子整块不见了"这类问题一个可自证的手电筒（不需要再装调试器）。
    if (wcsstr(cmd, L"--ildiag"))
    {
        HWND tm = FindTmWindow();
        DWORD tmPid = 0;
        if (tm) GetWindowThreadProcessId(tm, &tmPid);
        DWORD self  = IntegrityLevelSelf();
        DWORD other = tmPid ? IntegrityLevelOf(tmPid) : 0;
        char buf[192];
        wsprintfA(buf, "ildiag: self=0x%x tm=0x%x tm_pid=%d verdict=%s",
                  (unsigned)self, (unsigned)other, (int)tmPid,
                  (!self || !other) ? "unknown"
                                    : (self >= other ? "ok"
                                                     : "would-exit (TM will respawn at its level)"));
        LogEvent(buf);
        return 0;
    }

    if (wcsstr(cmd, L"--snapshot"))
    {
        const wchar_t* p = wcsstr(cmd, L"--snapshot");
        p += 10;
        while (*p == L' ' || *p == L'\t') p++;
        wchar_t path[MAX_PATH] = L"snapshot.bmp";
        if (*p == L'"')
        {
            p++;
            int i = 0;
            while (*p && *p != L'"' && i < MAX_PATH - 1) path[i++] = *p++;
            path[i] = L'\0';
        }
        else
        {
            int i = 0;
            while (*p && *p != L' ' && i < MAX_PATH - 1) path[i++] = *p++;
            path[i] = L'\0';
        }
        SnapshotMode(path);
        return 0;
    }

    // 单实例
    HANDLE hMutex = CreateMutexW(nullptr, TRUE, L"Local\\TMGraphSingleton");
    if (hMutex && GetLastError() == ERROR_ALREADY_EXISTS)
    {
        CloseHandle(hMutex);
        return 0;                       // 已在运行：计划任务每分钟的重复唤醒会走到这里
    }

    LogEventF("start width_units", g_widthUnits);

    HMODULE hIp = LoadLibraryW(L"iphlpapi.dll");
    if (hIp)
    {
        pIcmpCreateFile  = (PFN_IcmpCreateFile)GetProcAddress(hIp, "IcmpCreateFile");
        pIcmpSendEcho    = (PFN_IcmpSendEcho)GetProcAddress(hIp, "IcmpSendEcho");
        pIcmpCloseHandle = (PFN_IcmpCloseHandle)GetProcAddress(hIp, "IcmpCloseHandle");
    }
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);

    CreateShared();

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"TMGraphOverlay";
    wc.hCursor = nullptr;
    wc.style = 0;
    if (!RegisterClassExW(&wc)) return 1;

    // 两层都必须是"鼠标穿透"的：皮肤窗口在它们下面，
    // 光标压在我们画的东西上时，鼠标消息要照常落到皮肤上 —— TM 的信息弹窗
    // 是靠"鼠标在皮肤窗口内"触发的，挡住就等于把弹窗关掉了。
    // 顶层窗口要真正做到穿透，必须 LAYERED + TRANSPARENT 两个样式一起给，
    // 光有 WS_EX_TRANSPARENT（或 WM_NCHITTEST 返回 HTTRANSPARENT）是不够的。
    g_hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE |
                             WS_EX_LAYERED | WS_EX_TRANSPARENT,
                             L"TMGraphOverlay", L"TMGraph", WS_POPUP,
                             0, 0, 10, 10, nullptr, nullptr, hInst, nullptr);
    if (!g_hwnd) return 1;
    SetLayeredWindowAttributes(g_hwnd, 0, 255, LWA_ALPHA);

    // 下层「延迟」块：同样穿透，绝不挡住用户拖动皮肤
    g_hwndCell = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE |
                                 WS_EX_LAYERED | WS_EX_TRANSPARENT,
                                 L"TMGraphOverlay", L"TMGraphCell", WS_POPUP,
                                 0, 0, 10, 10, nullptr, nullptr, hInst, nullptr);
    if (g_hwndCell) SetLayeredWindowAttributes(g_hwndCell, 0, 255, LWA_ALPHA);

    HANDLE hThread = CreateThread(nullptr, 0, PingThreadProc, nullptr, 0, nullptr);

    InstallTracking();
    SetTimer(g_hwnd, 1, 100, nullptr);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    InterlockedExchange(&g_stop, 1);
    if (hThread) { WaitForSingleObject(hThread, 2000); CloseHandle(hThread); }

    LogEvent("exit: message loop end");

    DestroyShared();
    if (g_hwndCell) DestroyWindow(g_hwndCell);
    if (g_hwnd) DestroyWindow(g_hwnd);
    if (g_memBmp) DeleteObject(g_memBmp);
    if (g_memDC) DeleteDC(g_memDC);
    if (g_memBmp2) DeleteObject(g_memBmp2);
    if (g_memDC2) DeleteDC(g_memDC2);
    WSACleanup();
    return 0;
}
