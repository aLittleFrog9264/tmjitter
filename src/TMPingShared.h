// TMPingShared.h —— TMGraph.exe 与 TMJitter.dll 之间的共享采样环形缓冲
#pragma once

#define TMPING_SHM_NAME     L"Local\\TMGraphPing"
#define TMPING_MAX_SAMPLES  512

struct TMPingSample
{
    unsigned long long tick;    // GetTickCount64
    int                rtt;     // 毫秒；-1 = 超时
};

// 单写者（TMGraph）、多读者（插件）模型：写完样本后更新 head / total
struct TMPingShared
{
    volatile long total;        // 累计写入样本数（单调递增）
    volatile long head;         // 下一个写入位置
    volatile long alive;        // 1 = 写者存活
    TMPingSample  s[TMPING_MAX_SAMPLES];
};
