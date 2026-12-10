// TMJitter.cpp —— TrafficMonitor 网络抖动 / 延迟 / 丢包插件
// 纯 Win32 API 实现，不依赖 MFC / STL，可由 MinGW-w64 / zig 编译为 x64 DLL
// 编译：在仓库根目录运行 build.ps1；等价命令
//   zig c++ -target x86_64-windows-gnu -shared -O2 -fno-exceptions -fno-rtti -o bin/TMJitter.dll src/TMJitter.cpp -lws2_32 -luser32

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <ws2tcpip.h>
#include <string.h>
#include <wchar.h>
#include <stdlib.h>
#include "include/PluginInterface.h"
#include "TMPingShared.h"

#pragma comment(lib, "ws2_32.lib")

// ---------------------------------------------------------------------------
// ICMP 结构（与 iphlpapi.h 中定义一致，手工声明以避免头文件依赖）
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

static PFN_IcmpCreateFile  pIcmpCreateFile  = nullptr;
static PFN_IcmpSendEcho    pIcmpSendEcho    = nullptr;
static PFN_IcmpCloseHandle pIcmpCloseHandle = nullptr;

// ---------------------------------------------------------------------------
// 采样环形缓冲
// ---------------------------------------------------------------------------
#define MAX_SAMPLES     600         // 200ms 间隔 -> 120 秒
#define STAT_WINDOW_MS  10000       // 统计窗口：最近 10 秒

struct Sample
{
    ULONGLONG   tick;       // GetTickCount64
    int         rtt;        // 毫秒；-1 表示超时/失败
};

static CRITICAL_SECTION     g_cs;
static Sample               g_samples[MAX_SAMPLES];
static int                  g_sampleCount = 0;
static int                  g_sampleHead = 0;       // 下一个写入位置
static volatile LONG        g_started = 0;
static volatile LONG        g_stop = 0;
static HANDLE               g_hThread = nullptr;

static wchar_t              g_iniPath[MAX_PATH] = L"";
static wchar_t              g_host[128] = L"223.5.5.5";
static int                  g_intervalMs = 200;
static int                  g_timeoutMs = 1000;

// 展示用数值
static wchar_t              g_strJitter[32] = L"--";
static wchar_t              g_strPing[32]   = L"--";
static wchar_t              g_strLoss[32]   = L"--";
static wchar_t              g_strTooltip[160] = L"";

// ---------------------------------------------------------------------------
// 工具函数
// ---------------------------------------------------------------------------
static void GetModuleDir(wchar_t* buf, int cch)
{
    GetModuleFileNameW((HMODULE)&g_iniPath, buf, cch);
    wchar_t* p = wcsrchr(buf, L'\\');
    if (p) *p = L'\0';
}

static void LoadConfig()
{
    if (g_iniPath[0] == L'\0')
    {
        wchar_t dir[MAX_PATH];
        GetModuleDir(dir, MAX_PATH);
        wsprintfW(g_iniPath, L"%s\\TMJitter.ini", dir);
    }
    GetPrivateProfileStringW(L"config", L"host", L"223.5.5.5", g_host, 128, g_iniPath);
    int iv = (int)GetPrivateProfileIntW(L"config", L"interval_ms", 200, g_iniPath);
    int to = (int)GetPrivateProfileIntW(L"config", L"timeout_ms", 1000, g_iniPath);
    if (iv < 100) iv = 100;
    if (iv > 5000) iv = 5000;
    if (to < 100) to = 100;
    if (to > 5000) to = 5000;
    g_intervalMs = iv;
    g_timeoutMs = to;

    // 首次运行时写出默认配置，方便用户改目标 / 频率
    wchar_t exist[8];
    GetPrivateProfileStringW(L"config", L"host", L"", exist, 8, g_iniPath);
    if (exist[0] == L'\0')
    {
        WritePrivateProfileStringW(L"config", L"host", g_host, g_iniPath);
        wchar_t tmp[16];
        wsprintfW(tmp, L"%d", g_intervalMs);
        WritePrivateProfileStringW(L"config", L"interval_ms", tmp, g_iniPath);
        wsprintfW(tmp, L"%d", g_timeoutMs);
        WritePrivateProfileStringW(L"config", L"timeout_ms", tmp, g_iniPath);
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

static void PushSample(int rtt)
{
    EnterCriticalSection(&g_cs);
    g_samples[g_sampleHead].tick = GetTickCount64();
    g_samples[g_sampleHead].rtt = rtt;
    g_sampleHead = (g_sampleHead + 1) % MAX_SAMPLES;
    if (g_sampleCount < MAX_SAMPLES) g_sampleCount++;
    LeaveCriticalSection(&g_cs);
}

static int CmpInt(const void* a, const void* b)
{
    int x = *(const int*)a, y = *(const int*)b;
    return (x > y) - (x < y);
}

// 统计：抖动 = 相邻两秒平均延迟之差的中位数（与 NetPingHud 的算法一致），
// 因此结果与采样频率无关。
static void ComputeStats(const Sample* local, int count)
{
    if (count == 0)
    {
        return;
    }

    ULONGLONG now = GetTickCount64();
    ULONGLONG windowStart = (now > STAT_WINDOW_MS) ? (now - STAT_WINDOW_MS) : 0;

    // 按秒分桶
    int     bucketSum[STAT_WINDOW_MS / 1000 + 1] = {0};
    int     bucketCnt[STAT_WINDOW_MS / 1000 + 1] = {0};
    const int buckets = STAT_WINDOW_MS / 1000 + 1;
    int     totalOk = 0, totalFail = 0;
    int     lastRtt = -2;       // -2 无数据；-1 最近一次超时

    for (int i = 0; i < count; i++)
    {
        if (local[i].tick < windowStart) continue;
        int b = (int)((local[i].tick - windowStart) / 1000);
        if (b < 0 || b >= buckets) b = buckets - 1;
        if (local[i].rtt >= 0)
        {
            bucketSum[b] += local[i].rtt;
            bucketCnt[b]++;
            totalOk++;
        }
        else
        {
            totalFail++;
        }
        lastRtt = local[i].rtt;
    }

    // 每秒均值序列（按时间顺序）
    int means[STAT_WINDOW_MS / 1000 + 1];
    int meanCnt = 0;
    for (int b = 0; b < buckets; b++)
    {
        if (bucketCnt[b] > 0)
            means[meanCnt++] = bucketSum[b] / bucketCnt[b];
    }

    // 抖动
    int jitter = 0;
    if (meanCnt >= 2)
    {
        int diffs[STAT_WINDOW_MS / 1000];
        int dn = 0;
        for (int i = 1; i < meanCnt; i++)
        {
            int d = means[i] - means[i - 1];
            diffs[dn++] = (d >= 0) ? d : -d;
        }
        qsort(diffs, dn, sizeof(int), CmpInt);
        jitter = (dn % 2) ? diffs[dn / 2] : (diffs[dn / 2 - 1] + diffs[dn / 2] + 1) / 2;
    }

    int total = totalOk + totalFail;
    int loss = (total > 0) ? (int)((long long)totalFail * 100 / total + 0.5) : 0;

    if (meanCnt > 0 || totalOk > 0)
        wsprintfW(g_strJitter, L"%d", jitter);
    else
        wsprintfW(g_strJitter, L"--");

    // 延迟一律显示具体毫秒数：超时按超时阈值计（默认 1000），不显示“超时”字样
    if (lastRtt >= 0)
        wsprintfW(g_strPing, L"%d", lastRtt);
    else if (lastRtt == -1)
        wsprintfW(g_strPing, L"%d", g_timeoutMs > 1000 ? 1000 : g_timeoutMs);
    else
        wsprintfW(g_strPing, L"--");

    wsprintfW(g_strLoss, L"%d%%", loss);
    wsprintfW(g_strTooltip, L"延迟 %s ms | 抖动 %s | 丢包 %s", g_strPing, g_strJitter, g_strLoss);
}

// 本地采样快照（插件自己发包时的路径）
static void ComputeStatsOwn()
{
    static Sample local[MAX_SAMPLES];
    int count = 0;

    EnterCriticalSection(&g_cs);
    count = g_sampleCount;
    int idx = (g_sampleHead - g_sampleCount + MAX_SAMPLES) % MAX_SAMPLES;
    for (int i = 0; i < count; i++)
    {
        local[i] = g_samples[idx];
        idx = (idx + 1) % MAX_SAMPLES;
    }
    LeaveCriticalSection(&g_cs);

    ComputeStats(local, count);
}

// 读取 TMGraph 写入的共享采样；数据缺失或过期返回 false
static HANDLE              g_hShmMap = nullptr;
static const TMPingShared* g_pShm = nullptr;

static bool ReadSharedSamples(TMPingSample* out, int* outCount)
{
    if (!g_pShm)
    {
        g_hShmMap = OpenFileMappingW(FILE_MAP_READ, FALSE, TMPING_SHM_NAME);
        if (!g_hShmMap) return false;
        g_pShm = (const TMPingShared*)MapViewOfFile(g_hShmMap, FILE_MAP_READ, 0, 0, 0);
        if (!g_pShm)
        {
            CloseHandle(g_hShmMap);
            g_hShmMap = nullptr;
            return false;
        }
    }

    if (!g_pShm->alive) return false;

    int total = (int)g_pShm->total;
    if (total <= 0) return false;
    int n = (total < TMPING_MAX_SAMPLES) ? total : TMPING_MAX_SAMPLES;
    int head = (int)g_pShm->head;
    int start = ((head - n) + TMPING_MAX_SAMPLES * 2) % TMPING_MAX_SAMPLES;
    for (int i = 0; i < n; i++) out[i] = g_pShm->s[(start + i) % TMPING_MAX_SAMPLES];

    // 最新样本必须是 3 秒内的，否则视为折线图已退出
    if (GetTickCount64() - out[n - 1].tick > 3000) return false;

    *outCount = n;
    return true;
}

// ---------------------------------------------------------------------------
// 折线图守护：TMGraph.exe 不在时自动拉起它。
// 由 TrafficMonitor 进程创建，而 TM 是 GUI 进程、没有控制台，因此拉起的子进程
// 不挂在任何控制台/终端作业下 —— 关闭 CMD / PowerShell 窗口不会把它带走。
//
// **这里是叠加层唯一正确的启动者**：子进程继承 TM 的令牌，完整性级别和 TM 一致；
// 而经过 HKCU\...\Run 启动的实例是 Medium，会被 UIPI 挡住插层（柱子整块消失）。
// 所以 TMGraph 自己发现权限偏低时会主动退出，由这里重新拉起（见 TMGraph.cpp 的
// IntegrityOk）。间隔 2 秒：退出到重建之间的空窗足够短，用户几乎看不出来。
// 双实例由 TMGraph 自己的互斥体挡掉，重复拉起无副作用。
// ---------------------------------------------------------------------------
static ULONGLONG g_lastGuardTick = 0;

static bool GraphRunning()
{
    // 只认窗口：共享内存段会因插件自己持有的映射句柄而残留，不能作为存活依据
    return FindWindowW(L"TMGraphOverlay", nullptr) != nullptr;
}

static void GuardLog(const wchar_t* path, const wchar_t* msg, DWORD err)
{
#ifdef TM_GUARD_DEBUG
    wchar_t file[MAX_PATH];
    lstrcpynW(file, path, MAX_PATH);
    wchar_t* s = wcsrchr(file, L'\\');
    if (!s) return;
    lstrcpynW(s + 1, L"TMGuard.log", (int)(MAX_PATH - (s + 1 - file)));
    HANDLE f = CreateFileW(file, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    wchar_t line[512];
    wsprintfW(line, L"%u  %s  err=%u\r\n", (unsigned)GetTickCount64(), msg, err);
    DWORD wr = 0;
    WriteFile(f, line, (DWORD)(wcslen(line) * sizeof(wchar_t)), &wr, nullptr);
    CloseHandle(f);
#else
    (void)path; (void)msg; (void)err;
#endif
}

static void EnsureGraph()
{
    ULONGLONG now = GetTickCount64();
    if (now - g_lastGuardTick < 2000) return;
    g_lastGuardTick = now;
    if (GraphRunning()) return;

    wchar_t path[MAX_PATH];
    DWORD len = GetModuleFileNameW(GetModuleHandleW(nullptr), path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return;
    wchar_t* slash = wcsrchr(path, L'\\');
    if (!slash) return;
    int room = MAX_PATH - (int)(slash + 1 - path);
    if (room < 16) return;
    lstrcpynW(slash + 1, L"TMGraph.exe", room);

    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) { GuardLog(path, L"missing exe", GetLastError()); return; }

    STARTUPINFOW si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));
    if (CreateProcessW(path, nullptr, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
    {
        GuardLog(path, L"spawned", pi.dwProcessId);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    else
    {
        GuardLog(path, L"spawn failed", GetLastError());
    }
}

static DWORD WINAPI PingThreadProc(LPVOID)
{
    char sendData[16] = {0};
    ULONGLONG lastResolve = 0;
    unsigned long ip = INADDR_NONE;

    for (;;)
    {
        if (InterlockedCompareExchange(&g_stop, 0, 0)) break;

        ULONGLONG now = GetTickCount64();
        if (ip == INADDR_NONE || now - lastResolve > 30000)
        {
            ip = ResolveHost(g_host);
            lastResolve = now;
        }

        int rtt = -1;
        if (ip != INADDR_NONE && pIcmpSendEcho && pIcmpCreateFile)
        {
            HANDLE hIcmp = pIcmpCreateFile();
            if (hIcmp && hIcmp != INVALID_HANDLE_VALUE)
            {
                BYTE replyBuf[sizeof(ICMP_ECHO_REPLY_T) + 64];
                DWORD n = pIcmpSendEcho(hIcmp, ip, sendData, sizeof(sendData), nullptr,
                                       replyBuf, sizeof(replyBuf), (DWORD)g_timeoutMs);
                if (n > 0)
                {
                    ICMP_ECHO_REPLY_T* pReply = (ICMP_ECHO_REPLY_T*)replyBuf;
                    if (pReply->Status == 0)
                        rtt = (int)pReply->RoundTripTime;
                }
                if (pIcmpCloseHandle) pIcmpCloseHandle(hIcmp);
            }
        }

        PushSample(rtt);
        Sleep((DWORD)g_intervalMs);
    }
    return 0;
}

// ---------------------------------------------------------------------------
// 显示项目
// ---------------------------------------------------------------------------
class CItemBase : public IPluginItem
{
public:
    const wchar_t* GetItemName() const override { return m_name; }
    const wchar_t* GetItemId() const override { return m_id; }
    const wchar_t* GetItemLableText() const override { return m_label; }
    const wchar_t* GetItemValueText() const override { return m_buf; }
    const wchar_t* GetItemValueSampleText() const override { return m_sample; }
protected:
    const wchar_t* m_name;
    const wchar_t* m_id;
    const wchar_t* m_label;
    wchar_t* m_buf;
    const wchar_t* m_sample;
};

class CItemJitter : public CItemBase
{
public:
    CItemJitter() { m_name = L"抖动"; m_id = L"TMJITTER"; m_label = L"抖动 "; m_buf = g_strJitter; m_sample = L"88"; }
};

class CItemPing : public CItemBase
{
public:
    CItemPing() { m_name = L"网络延迟"; m_id = L"TMPING"; m_label = L"延迟 "; m_buf = g_strPing; m_sample = L"888"; }
};

class CItemLoss : public CItemBase
{
public:
    CItemLoss() { m_name = L"丢包率"; m_id = L"TMLOSS"; m_label = L"丢包 "; m_buf = g_strLoss; m_sample = L"100%"; }
};

// ---------------------------------------------------------------------------
// 插件主体
// ---------------------------------------------------------------------------
class CNetJitterPlugin : public ITMPlugin
{
public:
    static CNetJitterPlugin& Instance()
    {
        static CNetJitterPlugin inst;
        return inst;
    }

    IPluginItem* GetItem(int index) override
    {
        switch (index)
        {
        case 0: return &m_itemJitter;
        case 1: return &m_itemPing;
        case 2: return &m_itemLoss;
        default: return nullptr;
        }
    }

    void DataRequired() override
    {
        if (!InterlockedCompareExchange(&g_started, 1, 0))
        {
            LoadConfig();
            ComputeStatsOwn();      // 初始化展示文本
        }

        EnsureGraph();              // 折线图随 TM 一起存活，被关掉会在 10 秒内自动回来

        // 优先复用 TMGraph 的 10Hz 共享采样；不可用时才自己发包
        static TMPingSample shared[TMPING_MAX_SAMPLES];
        int n = 0;
        if (ReadSharedSamples(shared, &n))
        {
            Sample view[TMPING_MAX_SAMPLES];
            for (int i = 0; i < n; i++)
            {
                view[i].tick = shared[i].tick;
                view[i].rtt = shared[i].rtt;
            }
            ComputeStats(view, n);
            return;
        }

        if (!g_hThread)
        {
            g_hThread = CreateThread(nullptr, 0, PingThreadProc, nullptr, 0, nullptr);
            if (g_hThread) SetThreadPriority(g_hThread, THREAD_PRIORITY_BELOW_NORMAL);
        }
        ComputeStatsOwn();
    }

    const wchar_t* GetInfo(PluginInfoIndex index) override
    {
        switch (index)
        {
        case TMI_NAME:        return L"网络抖动";
        case TMI_DESCRIPTION: return L"显示 Ping 抖动、延迟与丢包率";
        case TMI_AUTHOR:      return L"WorkBuddy";
        case TMI_COPYRIGHT:   return L"MIT";
        case TMI_VERSION:     return L"1.00";
        case TMI_URL:         return L"";
        default:              return L"";
        }
    }

    const wchar_t* GetTooltipInfo() override { return g_strTooltip; }

    void OnExtenedInfo(ExtendedInfoIndex index, const wchar_t* data) override
    {
        if (index == EI_CONFIG_DIR && data && data[0])
        {
            wsprintfW(g_iniPath, L"%s\\TMJitter.ini", data);
        }
    }

private:
    CNetJitterPlugin() {}
    CItemJitter m_itemJitter;
    CItemPing   m_itemPing;
    CItemLoss   m_itemLoss;
};

// ---------------------------------------------------------------------------
// DLL 初始化
// ---------------------------------------------------------------------------
static void EnsureInit()
{
    static bool inited = false;
    if (inited) return;
    inited = true;

    InitializeCriticalSection(&g_cs);

    HMODULE hIp = LoadLibraryW(L"iphlpapi.dll");
    if (hIp)
    {
        pIcmpCreateFile  = (PFN_IcmpCreateFile)GetProcAddress(hIp, "IcmpCreateFile");
        pIcmpSendEcho    = (PFN_IcmpSendEcho)GetProcAddress(hIp, "IcmpSendEcho");
        pIcmpCloseHandle = (PFN_IcmpCloseHandle)GetProcAddress(hIp, "IcmpCloseHandle");
    }

    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
}

extern "C" __declspec(dllexport) ITMPlugin* TMPluginGetInstance();

extern "C" __declspec(dllexport) ITMPlugin* TMPluginGetInstance()
{
    EnsureInit();
    return &CNetJitterPlugin::Instance();
}

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        EnsureInit();
    }
    return TRUE;
}
