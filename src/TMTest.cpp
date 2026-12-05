// TMTest.cpp —— 离线自检：加载插件 DLL，模拟主程序调用，打印显示项目数值
// 编译：在仓库根目录运行 build.ps1；等价命令
//   zig c++ -target x86_64-windows-gnu -O2 -o bin/TMTest.exe src/TMTest.cpp -luser32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include "include/PluginInterface.h"

typedef ITMPlugin* (*PFN_GetInstance)(void);

int wmain(int argc, wchar_t** argv)
{
    const wchar_t* dllPath = (argc > 1) ? argv[1] : L"TMJitter.dll";
    const wchar_t* cfgDir  = (argc > 2) ? argv[2] : L".";

    HMODULE h = LoadLibraryW(dllPath);
    if (!h)
    {
        wprintf(L"[FAIL] LoadLibrary %s error=%lu\n", dllPath, GetLastError());
        return 1;
    }
    PFN_GetInstance getInst = (PFN_GetInstance)GetProcAddress(h, "TMPluginGetInstance");
    if (!getInst)
    {
        wprintf(L"[FAIL] 找不到导出函数 TMPluginGetInstance\n");
        return 2;
    }
    ITMPlugin* p = getInst();
    if (!p)
    {
        wprintf(L"[FAIL] TMPluginGetInstance 返回空指针\n");
        return 3;
    }
    wprintf(L"[OK] 插件已加载, APIVersion=%d\n", p->GetAPIVersion());
    wprintf(L"     Name=%s Version=%s\n", p->GetInfo(ITMPlugin::TMI_NAME), p->GetInfo(ITMPlugin::TMI_VERSION));

    p->OnExtenedInfo(ITMPlugin::EI_CONFIG_DIR, cfgDir);

    for (int round = 0; round < 8; round++)
    {
        p->DataRequired();
        wprintf(L"t+%2ds  ", round * 2);
        for (int i = 0; i < 6; i++)
        {
            IPluginItem* it = p->GetItem(i);
            if (!it) break;
            wprintf(L"[%s id=%s = %s] ", it->GetItemName(), it->GetItemId(), it->GetItemValueText());
        }
        wprintf(L"\n");
        wprintf(L"     tooltip: %s\n", p->GetTooltipInfo());
        Sleep(2000);
    }
    wprintf(L"[DONE]\n");
    return 0;
}
