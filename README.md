# TMJitter

给 [TrafficMonitor](https://github.com/zhongyang219/TrafficMonitor) 增加**网络延迟柱状图**与**延迟 / 抖动 / 丢包**显示。
纯 Win32 API 实现，无 MFC / STL 依赖；叠加层、插件、安装器、自检各一个 `.cpp`（共 4 个，约 3600 行），
可由 zig（或任意 MinGW-w64 工具链）编译为 x64 无控制台程序。

> [!WARNING]
> **这是一个 AI 辅助写成的第三方小工具，不是官方作品，也不是从零手写的项目。** 详见下一节。

---

## 关于本项目（请先读）

### 它是什么

**TrafficMonitor 的第三方叠加组件**——不是 TrafficMonitor 本体，也不是官方仓库的一部分。
装好 TrafficMonitor 后，它在其皮肤左侧多画一块延迟图，并额外提供延迟 / 抖动 / 丢包三个可映射项目。

### 谁写的

| 项 | 说明 |
| --- | --- |
| 需求与验收 | 作者本人。观感、阈值、配色、参数默认值都是按自己的使用习惯定的 |
| 代码 | **AI 辅助生成**（对话式开发，逐轮修改），作者负责编译、截图比对、实机长时间运行验证 |
| 作者背景 | 不是 Win32 / C++ 专业开发者。本项目**不适合当作学习范本** |

### 诚实说明

- **不是原创算法。** ICMP 采样、皮肤布局的思路都建立在 TrafficMonitor 生态之上；
  插件接口头文件 `src/include/PluginInterface.h` 来自 TrafficMonitor 项目（Copyright © Zhong Yang，2021）。
  真正属于本项目的只有那块叠加层窗口的绘制与参数化。
- **以自用为主，不做质量承诺。** 参数默认值随版本可能变化，不保证向后兼容；
  作者觉得难看就改，改坏了自己也不知道的概率不为零。生产环境请自行评估。
- **代码风格是"能跑就行"。** 大量魔法数字、注释密度不均、部分逻辑只为修某个具体现象而加。
- **安装包内置 TrafficMonitor V1.86 x64 便携版**（自 v0.6.1 起），所以「装好即用」不需要预装；
  但**源码编译 / 手工安装**这两条路仍然只产出本组件文件，TrafficMonitor 本体得自备（V1.86 x64 便携版及以上）。

如果你在找一个成熟可靠的延迟显示方案，请优先看
[TrafficMonitor 官方仓库](https://github.com/zhongyang219/TrafficMonitor) 及其社区皮肤。
本项目适合"我就想要这么一块图、愿意自己调参数"的人。

---

![运行效果](docs/p_hover.png)

> 上图是 v0.5.0 实机（150% 缩放）——v0.6.x 只改安装流程与 z 序，图本身的画法没动，所以没重拍：
> 左上是延迟柱状图，下方是皮肤原有的网速 / CPU / 内存，
> 右侧一列是「最大」26 与「延迟」24——两者都低于 `slow_show_ms`（默认 400），因此显示具体毫秒数；
> 越过阈值才饱和为 `400+`，详见第 5 节。
> 图中浮在上层的是 TrafficMonitor 自带的悬停信息窗；叠加层与皮肤的 z 序压在它之下，所以弹窗不会被遮挡。
> **v0.7.0 起右侧两块上下对调**：右上「延迟」、右下「最大」（旧图未重拍，其余不变）。

---

## 0. 下载

**v0.6.1 起不需要先装 TrafficMonitor**：安装包里已经带了 V1.86 x64 便携版。

**v0.6.2 修掉了「柱状图与最大延迟整块消失」**，成因与自愈机制见
[第 7 节「留档：权限错配」](#留档权限错配v062-已修复)。

**v0.7.0** 两处变化：右侧「延迟」与「最大」上下对调（延迟在上、最大在下）；
修掉「开机长歪」——TrafficMonitor 若被设为「保存配置到 AppData 目录」，安装器以前只改程序目录的
`config.ini`，那边仍是出厂默认（皮肤11、关 CPU/内存），叠加层于是画在 90×41 的默认皮肤上。
现在安装器按 `global_cfg.ini` 判断 TM 实际读哪份配置并同步改写；叠加层也改为按 DPI 核对皮肤几何，
遇到不认识的皮肤就隐藏自己并写日志，不再画错位画面。详见
[第 7 节「留档：配置位置错配」](#留档配置位置错配v070-已修复)。

**v0.7.1** 修掉 v0.7.0 在 AppData 默认配置下暴露的两处观感回归：叠加层两层窗口的透明度
每拍与 TrafficMonitor 主窗（`LWA_ALPHA`）对齐，不再出现「上半截比下半截更实、发黑」；
安装器把 `speed_short_mode = true` 一并写进 `config.ini`，网速不再以长格式 `13.83 KB/s`
向左溢出盖住皮肤位图上的箭头图标。

- 想直接用：到 [Releases](../../releases) 下载 **`TMJitter_Setup_v*.exe`**，双击 → UAC 点「是」→ 等它自己关掉。
  安装程序会找 TrafficMonitor（找不到就用内置的解压一份）、写文件、切皮肤、改显示设置、登记自启、
  启动 TM 并确认延迟图挂上去。不需要解压、不需要手工复制、也不需要右键菜单切皮肤。
- 卸载：再运行一次同一个 exe，加参数 `--uninstall`。
- 想自己编译：`pip install ziglang` 后运行 `build.ps1`，详见第 3 节；
- 想自己出包：`scripts\make-release.ps1 -Version v<版本号>`，产物在 `dist\`
  （单文件 setup + zip，各配一份 `.sha256`）。

> 内置 TrafficMonitor 固定为 **V1.86 x64**，不随上游更新；它是 Zhong Yang 的作品，
> 许可证为 **Anti-996 License v1.0**（原文见 `assets/LICENSE-TrafficMonitor.txt`，安装时会写入 TM 目录）。
> 想用上游新版请自行下载覆盖，但本组件的皮肤/坐标只在这个版本上验证过。

> v0.6.0 起不再需要手工复制 7 个文件。v0.5.0 及更早的 zip 只含裸文件，
> 包内 `scripts\` 的两个 `.bat` / `.ps1` 还把作者本机路径
> （`D:\TrafficMonitor_V1.86_x64\TrafficMonitor`）写死——这就是「别人下载后不能一键用」的原因，现已删除。

## 1. 组成

| 文件 | 作用 |
| --- | --- |
| `bin/TMJitter.dll` | TrafficMonitor 插件。向皮肤提供 `TMPING`（延迟）、`TMJITTER`（抖动）、`TMLOSS`（丢包率）三个可映射项目 |
| `bin/TMGraph.exe` | 叠加层窗口。ICMP 采样（名义 100 ms 一拍，实际节拍见第 2 节）+ 绘制柱状图 / 折线与数字，贴靠在皮肤左侧，鼠标穿透 |
| `skin/` | 双层皮肤 `皮肤11-抖动`：200×82 逻辑单位，上层留给柱状图（含右上「延迟」块），右下角一格由叠加层接管为「最大」，下层保留网速 / CPU / 内存 |
| `bin/TMTest.exe` | 离线自检：加载 DLL、模拟主程序调用、打印各项目数值 |
| `bin/TMJitterSetup.exe` | 一键安装 / 卸载（`--uninstall`）。组件与内置 TrafficMonitor 全部编进 exe，`src/TMSetup.cpp` |
| `assets/TrafficMonitor_V1.86_x64.zip` | 内置的上游便携包（Anti-996 v1.0），由 `src/TMSetup.rc` 作为 RCDATA 编进安装器 |
| `assets/config-fresh.ini` | 全新安装时用的首份 `config.ini`（仅在原文件不存在时写入） |
| `scripts/gen-payload.py` | 把组件文件内嵌成 C++ 数组，供 setup 使用 |
| `tools/` | 调试期用的窗口 / 像素探针脚本（Python，可选） |
| `docs/` | 效果截图与开发过程记录 |

## 2. 原理

TrafficMonitor 的皮肤（`skin.xml`）只能按布局贴文本项，**不能画线、不能给数字单独着色**。因此折线图必须由独立窗口重绘：

1. `TMGraph.exe` 以 `interval_ms`（默认 100 ms）为间隔、**同步**向目标地址发 ICMP：
   必须等回包或等满 `timeout_ms` 才推下一拍，记录 RTT。
   因此**实际节拍 = `max(interval_ms, RTT)`**——RTT 高于间隔时采样率降到 `1000 / RTT` Hz
   （500 ms 延迟约 2 次/秒），图上表现为「停一下、整屏跳一格」。
   **这个「顿」是刻意保留的**：横向推进速度本身就是回包速率的可视化，不做平滑、不补帧、不并发发包。
   代价是可见窗的**时间跨度**并非固定，而是随 RTT 变化（见第 5 节的样本数说明）；
2. 采样写入共享内存 `Local\TMGraphPing`，插件 `TMJitter.dll` **优先**读同一份数据，
   对外提供延迟 / 抖动 / 丢包三个显示项目——正常路径下两个进程不会各自 ping 一份。
   只有共享内存打不开时才退化：插件自己按 `plugins\TMJitter.ini` 的 `interval_ms`（默认 200 ms）
   发 ICMP，所以这种情况下「延迟」块比图慢一拍、抖动仍按同一种算法算（见第 5 节）；
3. `TMGraph.exe` 创建一个置顶、无激活、鼠标穿透的层窗口，先用 `GetDpiForWindow(TM 窗口)` 与真实
   像素尺寸核对 TrafficMonitor 当前皮肤是不是 `200×82`（双层）或 `200×41`（旧单层）；
   对得上就按 200 布局单位定列（柱状图 + 右上「延迟」+ 右下「最大」），
   对不上说明 TM 显示的不是本组件皮肤，两层一律隐藏并写日志（`hide: unsupported skin WxH`）。

z 序要求：**TrafficMonitor 悬停弹窗 > 叠加层 > 皮肤窗口**。叠加层用
`SetWindowPos` 把自己插到「皮肤窗口的前一个兄弟窗口」下方；若 TM 弹窗已出现，则以其为锚点。
跨进程调序偶尔会被系统拒绝，此时退回到 `HWND_TOPMOST`（日志中出现 `z fallback: topmost` 属预期行为，
不影响显示，只影响极少数情况下与弹窗的遮挡关系）。

## 3. 编译

```powershell
# 依赖 zig（pip install ziglang）与 Python 3（scripts\gen-payload.py 用）
powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1
```

产物输出到 `bin\`，共 4 个目标：`TMGraph.exe`、`TMJitter.dll`、`TMTest.exe`，
最后 `TMJitterSetup.exe`——它先把组件与内置 TM 压缩包编成 C++ 数组（`build\payload.cpp`），
再用 `zig rc` 编 RC、链进安装器。若已把 `zig.exe` 放进 PATH，也可直接手写命令：

```bat
zig c++ -target x86_64-windows-gnu -O2 -Wl,--subsystem,windows -o bin\TMGraph.exe src\TMGraph.cpp  -lws2_32 -luser32 -lgdi32
zig c++ -target x86_64-windows-gnu -shared -O2 -fno-exceptions -fno-rtti -o bin\TMJitter.dll src\TMJitter.cpp -lws2_32 -luser32
zig c++ -target x86_64-windows-gnu -O2 -municode -o bin\TMTest.exe src\TMTest.cpp -luser32
```

> 上面三条只出前三个产物；`TMJitterSetup.exe` 依赖 `build\payload.cpp` 这个中间产物，走 `build.ps1` 更省事。

两个容易踩的坑，手写命令时留意（`build.ps1` 已处理）：

- `TMGraph.exe` 必须用 `-Wl,--subsystem,windows` 指定 GUI 子系统。写 `-mwindows` 时 zig 只给一条
  `argument unused` 警告、照常编译成功，但产物是**控制台子系统**——双击会带出一个黑框；
- `TMTest.cpp` 的入口是 `wmain`，必须加 `-municode`，否则 `lld-link` 报
  `undefined symbol: WinMain`。

自检：

```powershell
bin\TMTest.exe bin\TMJitter.dll config
```

## 4. 安装（一键，v0.6.1 起零依赖；v0.6.2 起自启改用计划任务）

双击 `TMJitter_Setup_v*.exe` → UAC 点「是」→ 等 15 秒左右，程序自己关掉就装好了。
**机器上完全没有 TrafficMonitor 也可以**，安装包自带 V1.86 x64 便携版（约 1.4 MB，压缩在 exe 里）。

它按顺序做这些事：

1. **定位 TrafficMonitor**：运行中的进程 → 安装包所在目录 → `ProgramFiles` / `LOCALAPPDATA` /
   `APPDATA` / `ProgramData` / 桌面 / 下载 → 扫描各固定盘根目录的 `TrafficMonitor*`；
   **都找不到就把内置包解压到 `C:\Program Files\TrafficMonitor`**
   （不可写则退到 `%LOCALAPPDATA%\Programs\TrafficMonitor`），并写入 `LICENSE-TrafficMonitor.txt`；
2. **结束旧实例**（仅当目标目录就是正在运行的那个实例，正常关闭优先，超时才强制）；
3. **写入 7 个组件文件**（全部编译在 exe 内部，见 `scripts/gen-payload.py`）：

```
TrafficMonitor\
├─ TMGraph.exe                  叠加层（ICMP 采样 + 绘图）
├─ TMGraph.ini                  首次安装写入；已存在则保留你调过的参数
├─ plugins\TMJitter.dll         插件
├─ plugins\TMJitter.ini         首次安装写入；已存在则保留
├─ skins\皮肤11-抖动\            200×82 双层皮肤（三个文件）
└─ config.ini                   仅在原本不存在时写入（内置模板，见 assets\config-fresh.ini）
```

4. **改 `config.ini`**：`skin_selected=皮肤11-抖动`、`show_cpu_memory=true`、
   `speed_short_mode=true`（网速栏按短格式 `3.2 K/s` 设计，长格式 `13.83 KB/s` 比格子还宽，
   会向左盖住皮肤位图上的箭头图标）、`skin_auto_adapt=false`；全新安装时把窗口放到工作区右下角，
   已有安装则只在越界时按 DPI 收回屏幕内。
   原文件备份为 `config.ini.tmjitter.bak`。只做字节级替换，保留 UTF-8 BOM，不碰其它键。
   若 `<TM>\global_cfg.ini` 的 `portable_mode = false`（TM 设置里选了「保存配置到 AppData 目录」），
   则 `%APPDATA%\TrafficMonitor\config.ini` 同步改写（不存在就先从改好的程序目录那份复制一份），
   否则 TM 仍读默认配置里的「皮肤11」，本组件的设置等于没生效（见第 7 节「配置位置错配」）；
5. **登记自启**：计划任务 **`TMJitter Overlay`**，登录时以**最高权限**启动 TrafficMonitor，
   叠加层再由插件拉起。同时删掉旧版的 `HKCU\...\Run\TMGraph` 与失效的旧计划任务 `TMGraph`；
   不用 Run 项的原因见第 7 节「权限错配」。
6. **启动（或重启）TrafficMonitor**（`CreateProcess`，沿用清单提权），等插件把 `TMGraph.exe` 拉起来；
   6 秒没起来就自己拉一次；最后确认 `TMGraphOverlay` 窗口真的可见才算成功。

失败不静默：窗口里逐条打印进度，出错会说明卡在哪一步；日志追加到 `<TM>\TMJitterSetup.log`。
内置包解压失败时（`tar` 与 PowerShell 都不成），会退回「手动选择已有 TM 目录」。

调试/移植用的参数：

| 参数 | 作用 |
| --- | --- |
| `--target <目录>` | 指定安装目录；目录里没有 TM 就把内置包解压到这里 |
| `--dir <目录>` | 只用已存在 TM 的目录（不触发内置包） |
| `--no-start` | 只写文件与配置，不启动/重启 TM（便于离线检查） |
| `--no-autostart` | 不改计划任务（配合 `--dir` 在临时目录离线验证安装器时用） |
| `--uninstall` | 卸载本组件，保留 TM 本体与其它皮肤 |

> **必须与 TrafficMonitor 同权限运行。** TrafficMonitor 的清单要求管理员权限，
> 它拉起的 `TMGraph.exe` 继承同一级别；不同权限级之间的 z 序调整会被 UIPI 拦截。
> 因此安装器要写 `Program Files` 时必然提权，全程只弹一次 UAC。

### 手动安装（仍然支持，排查用）

```
TrafficMonitor\
├─ TMGraph.exe                  ← bin\TMGraph.exe
├─ TMGraph.ini                  ← config\TMGraph.ini
├─ plugins\TMJitter.dll         ← bin\TMJitter.dll
├─ plugins\TMJitter.ini         ← config\TMJitter.ini
└─ skins\皮肤11-抖动\           ← skin\ 下三个文件
```

复制完在 TM 右键菜单切到 `皮肤11-抖动`（并确认「显示 CPU/内存」处于开启状态），再重启 TM。
**只复制文件不切皮肤**时，叠加层会贴在旧的 41 单位单层皮肤上：图跑到皮肤上方、
「最大」飘到面板外——这就是 issue 里那张「只看到一小块」的截图。

## 5. 配置

`config/TMGraph.ini`

| 键 | 默认 | 说明 |
| --- | --- | --- |
| `host` | `223.5.5.5` | 探测目标（建议用本地 DNS 或网关，避免跨运营商抖动） |
| `interval_ms` | `100` | 采样间隔（名义值）。实际节拍 = `max(该值, RTT)`，RTT 高时自动变慢，这是刻意的，见第 2 节 |
| `timeout_ms` | `1000` | ICMP 超时；等满该值仍无回包即判「超时」，同时决定能测到的最高延迟（上限 3000） |
| `width_units` | `200` | 叠加层宽度，单位为皮肤的布局单位 |
| `px_per_sample` | `4` | 每个采样占多少布局单位；决定柱宽、滚动速度与可见时间窗 |
| `chart` | `bar` | 图形类型：`bar` 柱状（默认）/ `line` 折线 |
| `bar_width` | `0` | 柱宽（布局单位）；`0` = 自动填满采样间距并留 1 像素缝 |
| `line_width` | `0` | 柱状图上叠加的纯白趋势线线宽；`0` = 不画 |
| `plot_max_ms` | `200` | 折线纵轴上限；超过该值的样本压到图顶、以红色绘制 |
| `slow_show_ms` | `400` | 数字饱和阈值：≥ 该值不再给毫秒数，改显「400+」；兼容旧键 `timeout_show_ms` |
| `th_low_ms` | `40` | 绿色阈值（≤ 该值为绿） |
| `th_high_ms` | `90` | 黄色阈值（> 该值为红） |
| `scale` | `hybrid` | 纵轴刻度：`linear` 线性 / `sqrt` 平方根 / `log` 对数 / `hybrid` 混合（默认） |

`hybrid` 刻度把 0–90 ms 映射到下方 40% 的高度（线性），90–200 ms 映射到上方 60%（对数）。
这样正常网络抖动（几十毫秒）不会被压成一条平线，而上百毫秒的尖峰又不会把图整体压扁。
超过 `plot_max_ms` 的样本（含无回包）一律落在顶线上：201 ms 与 1000 ms 在图上已无区别。
「延迟」（右上）与「最大」（右下）两个数字块不受纵轴影响：低于 `slow_show_ms` 时给实测毫秒数，
越过则饱和为「400+」；无回包样本不参与峰值计算，不会被 `timeout_ms` 冒充成 1000。

折线疏密由 `px_per_sample` 决定：图区宽度约 158 个布局单位，取 `4` 时每个采样占 4 单位，
100% 缩放下约 39 点、3.9 秒；取 `3` 约 52 点、5.2 秒（柱宽 2 像素）；取 `6` 约 26 点、2.6 秒
（柱宽 5 像素，最清爽但历史最短）。可见时长约为 `15.2 / px_per_sample` 秒。
上述秒数按每拍 100 ms 计算；**实际跨度 = 样本数 × `max(interval_ms, RTT)`**，
所以 218 ms 的目标在 `px_per_sample=4` 下这一窗覆盖的不是 3.9 秒而是约 8.5 秒。
横轴一格恒等于一次往返，图不会因为延迟高而"补帧"缩短跨度——「最大」统计的正是这一窗内的峰值。
折线模式（`chart=line`）下画笔宽度由 `line_width` 决定，但超过 2 像素时相邻采样段会互相覆盖。

柱状模式（默认）的规则：

- 一根柱子 = 一次 ICMP 往返，柱高 = 该次 RTT（纵轴映射与折线相同）；
- 柱色由**该点自身**判定：<40 ms 绿、40–90 ms 黄、>90 ms 红，超时 / 越界一律红；
  颜色不再像折线那样按「相邻两点取更严重者」混合，因此不存在「上升沿红、下降沿黄」的台阶；
- 柱宽默认自动填满间距并留 1 像素缝，柱子会一根一根从右向左滚动；
- `line_width` > 0 时叠加纯白趋势线，线宽可为 1–4 像素。白线整体上移半个线宽，
  「骑」在柱顶之上而不压住柱顶——低延迟柱只有 3–6 像素高，2 像素线压在柱顶会砍掉一半。
  默认关闭，因为白线在低延迟段会比柱子本身还抢眼。

「延迟」块（右上，v0.7.0 起）只跟最新一拍走，四态显示：

| 状态 | 显示 | 含义 |
| --- | --- | --- |
| 尚未采到 | `--` | 无数据 |
| 低于阈值 | `350` | 实测毫秒数 |
| ≥ `slow_show_ms` | `400+` | 有回包，但慢到不必再问具体值 |
| 等满 `timeout_ms` 仍无回包 | `超时` | 真的没回来（丢包 / 断线） |

「最大」块（右下，v0.7.0 起）看可见窗内的峰值，饱和规则相同，但**单点丢包不影响它**——只有整窗一个回包都没有时才显「超时」。
两块共用同一条饱和阈值：越过 `slow_show_ms` 之后，500 / 600 / 800 在显示上已无决策价值，
再给精度只会让数字更吵。

`config/TMJitter.ini` 只对插件自身生效：`host`、`interval_ms`（默认 **200**）、`timeout_ms`。
正常工作时它不发包，只读上图那份共享内存；只有读不到时才按这里的 `interval_ms` 自行采样，
所以它可以比 `TMGraph.ini` 的 100 ms 粗。两处 `host` 保持一致即可。

## 6. 表现细节

- **阈值着色**：延迟数字与柱子同一套阈值，<40 ms 绿、40–90 ms 黄、>90 ms 红；
- **柱状显示**：默认 `chart=bar`，一个采样一根柱，柱高即该次 RTT，柱色由该点自身判定；
- **纵轴封顶**：图的顶部固定为 `plot_max_ms`（默认 200 ms），越界样本压到顶线并涂红色，
  因此 201 ms 与 1000 ms 在图上无法区分；右侧数字不受其影响，只按 `slow_show_ms` 饱和；
- **饱和与超时**：≥ `slow_show_ms`（默认 400 ms）显示「400+」，等满 `timeout_ms` 仍无回包才显「超时」；
  「慢」与「丢」用两个词分开，否则看到「超时」时无法判断是拥塞还是断线，也会让丢包率失真；
- **刻度参考线**：40 / 90 ms 两条横向参考线，颜色对应阈值；
- **鼠标穿透**：`WS_EX_LAYERED | WS_EX_TRANSPARENT` + `SetLayeredWindowAttributes(h, 0, 255, LWA_ALPHA)`，
  缺一不可，否则会挡住皮肤上的悬停提示；
- **DPI**：用 `GetDpiForWindow(TM 窗口)` 得到缩放系数，按 `200×82 × dpi/96`（或旧单层 `200×41 × dpi/96`）
  核对窗口像素尺寸；对不上说明 TM 显示的不是本组件皮肤，两层直接隐藏并在 `TMGraph.log` 写
  `hide: unsupported skin WxH`，不会把柱状图画到别的皮肤上；
- **透明度**：两层窗口每拍用 `GetLayeredWindowAttributes(TM 主窗)` 读出 TM 当前的 `LWA_ALPHA`
  并同步过去（TM 设置里「透明度」100 → alpha 255，80 → 204）。TM 里改透明度，柱状图与数字块
  跟着一起变，不会出现上半截比下半截更黑；
- **自适应**：TM 窗口消失 30 秒且进程确实退出后才自退，切换皮肤 / 重启 TM 不会误退；
  从来没见过 TM 的孤儿实例（典型是被 Run 项抢跑）在 60 秒后自退，避免白占一个心跳线程。

未触发悬停时，叠加层与皮肤贴合后的完整外观（300×123 像素，150% 缩放）：

![未悬停状态](docs/p_panel.png)

> 左侧延迟柱状图本帧网络平稳，柱子都很矮（约 25 ms，全在绿色阈值内）；
> 右侧一列「最大」30 /「延迟」25，同样因为低于 `slow_show_ms` 而显示具体毫秒数。
> 最下面一行四个数字来自皮肤：网速（上传 / 下载）、CPU、内存。
> （截图摄于 v0.6.x；v0.7.0 起两块对调为上「延迟」25 / 下「最大」30，图未重拍。）

## 7. 已知限制

- 仅 Windows x64，仅针对 TrafficMonitor 1.86 的插件接口与皮肤格式；
- 皮肤宽度改动后需同步调整 `width_units` 与 `skin/skin.xml` 的 `<jitter>` 布局；
- `z fallback: topmost` 时，极少数情形下（TM 弹窗已存在且系统拒绝跨进程调序）叠加层会盖住弹窗一瞬；
  日志里若出现 `z blocked: uipi`，说明两个进程的权限级别仍不一致，按下面「权限错配」一节排查；
- 探针脚本 `tools/*.py` 依赖 `pywin32` / `Pillow`，仅供调试，不参与安装。

### 留档：权限错配（v0.6.2 已修复）

> 这一节记录的是 **v0.6.1 及更早版本**的故障成因与修法，不是当前版本的待办。
> 如果你仍在用旧包、或自己把自启改回了 `HKCU\...\Run`，症状会原样复现。

- **成因**：`TrafficMonitor.exe` 的清单要求管理员权限，**永远是 High 完整性**；
  而经 `HKCU\...\Run` 或普通双击启动的 `TMGraph.exe` 只有 **Medium**。
  Windows 的 UIPI 规定低完整性进程不得改变高完整性窗口的 z 序，于是
  「插到皮肤之上」与退路「置顶」都被**静默拒绝** —— 柱状图和「最大」整块被皮肤位图盖住，
  只剩另一个窗口的「延迟」侥幸可见（这是 v0.6.x 的布局：最大在上、延迟在下；v0.7.0 起已对调）。
  绘制代码本身没有问题（用 `PrintWindow` 导出面板自身内容可以证明）。
- **v0.6.2 的处理**：叠加层每 2 秒比对一次双方完整性级别，**自身更低就写日志退出**，
  由插件内的守护以 TM 的权限重新拉起（`CreateProcess` 继承令牌），2 秒内自动恢复；
  安装器的自启也从 Run 项换成最高权限计划任务，从源头不再产生错配。
- **自检**：在 TrafficMonitor 目录运行 `TMGraph.exe --ildiag`，会往 `TMGraph.log` 写一行
  `self` / `tm` 的完整性级别与结论（`ok` 或 `would-exit`）。

### 留档：配置位置错配（v0.7.0 已修复）

> 这一节记录的是 **v0.6.2 及更早版本**在「TM 把配置存到 AppData」时的故障，不是当前版本的待办。

- **症状**：开机后悬浮窗变成「柱状图盖住上半行网速，右侧的延迟/最大浮在面板外」，面板里只剩半截
  `2.31 KB` 与一个向下箭头；重启 TM 或重装组件也不一定复现（取决于 TM 正在读哪份 `config.ini`）。
- **成因**：TrafficMonitor 的配置有两个位置，由 `<TM>\global_cfg.ini` 的 `[config] portable_mode` 决定——
  `1`（默认）读 `<TM>\config.ini`，`0` 读 `%APPDATA%\TrafficMonitor\config.ini`（对应 TM 设置里的
  「配置文件保存位置」）。v0.6.2 及以前安装器只改程序目录那份；TM 一旦被切到 AppData 模式，那边仍是
  出厂默认：`skin_selected = 皮肤11`、`show_cpu_memory = false` → TM 以「皮肤11」的 `layout_s`
  （90×41 单层）启动。叠加层沿用旧判别式 `hTotal * 200 / w > 60`，算出 `41×200/90 = 91 > 60`，
  把 90×41 误判成"双层"：于是柱状图+数字块按 200 宽铺在窗口上半截，右列「最大/延迟」那块直接
  落到窗口之外；皮肤下半行只露出 `down` 一项（就是截图里那行 `2.31 KB`）。
- **v0.7.0 的处理**：
  1. `TMSetup.cpp` 读 `global_cfg.ini` 判断 TM 实际读哪份配置，`portable_mode = 0` 时同步改写
     `%APPDATA%\TrafficMonitor\config.ini`（不存在就先复制改好的程序目录那份，避免 TM 先用出厂
     默认把皮肤改回「皮肤11」）；卸载时两份一起恢复；
  2. `TMGraph.cpp` 不再用 `hTotal*200/w` 猜双层，改为按 `GetDpiForWindow(TM 窗口)` 的缩放核对真实
     像素尺寸：`200×82×dpi/96` 才算双层、`200×41×dpi/96` 才算旧单层，两者都不是就隐藏两层并写一行
     `hide: unsupported skin 90x41 (dpi=144); need 200x82 or 200x41, overlay hidden`；
  3. 以后即使 TM 又被切到别的配置/皮肤，屏幕上最多是没有图，不会出现错位的半截画面。
- **v0.7.1 补的两处**：①叠加层两层窗口固定 alpha 255，而 TM 在 AppData 默认配置下
  `transparency = 80`（alpha 204）→ 上半截比下半截更实、发黑；改为每拍读 TM 主窗的
  `LWA_ALPHA` 同步。②AppData 默认配置 `speed_short_mode = false`，网速变成 `13.83 KB/s`，
  超出 `up/down` 格子的 53 单位宽度，向左溢出盖住皮肤位图上的箭头；安装器改为强制
  `speed_short_mode = true`（模板 `config-fresh.ini` 本来就是 true，只有 TM 自建的默认配置是 false）。

## 8. 开发记录

见 [`docs/HISTORY.md`](docs/HISTORY.md)，记录了从 41 px 单层皮肤到 82 px 双层皮肤、混合刻度、z 序与穿透问题的完整排查过程。

## 9. 许可

本项目（叠加层、插件、安装器）以 **GPL-3.0** 发布，详见 [`LICENSE`](LICENSE)。

注意这里有两层：

| 对象 | 许可证 |
| --- | --- |
| 本项目代码 | GPL-3.0 |
| 内置的 TrafficMonitor V1.86 x64（`assets/TrafficMonitor_V1.86_x64.zip`） | **Anti-996 License v1.0**（Copyright © Zhong Yang），原文见 [`assets/LICENSE-TrafficMonitor.txt`](assets/LICENSE-TrafficMonitor.txt) |
| `src/include/PluginInterface.h` | 文件头仅写 `Copyright (C) by Zhong Yang 2021`，来自 TrafficMonitor 项目 |

Anti-996 v1.0 允许再分发，第 1 条要求「在每个再分发副本上显著、未经修改地展示该许可证与声明」，
因此安装器解压内置包后会把 `LICENSE-TrafficMonitor.txt` 写入 TrafficMonitor 目录，发布 zip 里也带一份。
