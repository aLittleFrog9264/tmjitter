# TMJitter

给 [TrafficMonitor](https://github.com/zhongyang219/TrafficMonitor) 增加**网络延迟柱状图**与**延迟 / 抖动 / 丢包**显示。
纯 Win32 API 实现，无 MFC / STL 依赖，单文件源码，可由 zig（或任意 MinGW-w64 工具链）编译为 x64 无控制台程序。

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
  插件接口头文件 `src/include/PluginInterface.h` 来自 TrafficMonitor 项目（GPL-3.0）。
  真正属于本项目的只有那块叠加层窗口的绘制与参数化。
- **以自用为主，不做质量承诺。** 参数默认值随版本可能变化，不保证向后兼容；
  作者觉得难看就改，改坏了自己也不知道的概率不为零。生产环境请自行评估。
- **代码风格是"能跑就行"。** 大量魔法数字、注释密度不均、部分逻辑只为修某个具体现象而加。
- **不含 TrafficMonitor 本体**，需先自行安装（V1.86 x64 便携版及以上）。

如果你在找一个成熟可靠的延迟显示方案，请优先看
[TrafficMonitor 官方仓库](https://github.com/zhongyang219/TrafficMonitor) 及其社区皮肤。
本项目适合"我就想要这么一块图、愿意自己调参数"的人。

---

![运行效果](docs/p_hover.png)

> 上图（v0.5.0 实机，150% 缩放）：左上是延迟柱状图，下方是皮肤原有的网速 / CPU / 内存，
> 右侧一列是「最大」26 与「延迟」24——两者都低于 `slow_show_ms`（默认 400），因此显示具体毫秒数；
> 越过阈值才饱和为 `400+`，详见第 5 节。
> 图中浮在上层的是 TrafficMonitor 自带的悬停信息窗；叠加层与皮肤的 z 序压在它之下，所以弹窗不会被遮挡。

---

## 0. 下载

本仓库**只提供组件**，不包含 TrafficMonitor 本体——请先装
[TrafficMonitor](https://github.com/zhongyang219/TrafficMonitor/releases)（V1.86 x64 便携版及以上）。

- 想直接用：到 [Releases](../../releases) 下载 `TMJitter_v*.zip`，解压后按包内 `安装说明.txt` 复制 7 个文件
  （`TMGraph.exe`、`TMGraph.ini`、`plugins\` 2 个、`skins\` 3 个）；
- 想自己编译：`pip install ziglang` 后运行 `build.ps1`，详见第 3 节；
- 想自己出包：`powershell -NoProfile -ExecutionPolicy Bypass -File scripts\make-release.ps1 -Version v0.6.0`，
  产物在 `dist\`（zip + sha256）。

包内 `scripts\` 下的两个 `.bat` / `.ps1` 按作者本机路径（`D:\TrafficMonitor_V1.86_x64\TrafficMonitor`）写死，
他人使用请按第 4 节手动复制，或先改脚本里的 `$dir`。

## 1. 组成

| 文件 | 作用 |
| --- | --- |
| `bin/TMJitter.dll` | TrafficMonitor 插件。向皮肤提供 `TMPING`（延迟）、`TMJITTER`（抖动）、`TMLOSS`（丢包率）三个可映射项目 |
| `bin/TMGraph.exe` | 叠加层窗口。ICMP 采样（名义 100 ms 一拍，实际节拍见第 2 节）+ 绘制柱状图 / 折线与数字，贴靠在皮肤左侧，鼠标穿透 |
| `skin/` | 双层皮肤 `皮肤11-抖动`：200×82 逻辑单位，上层留给折线图，下层保留网速 / CPU / 内存 |
| `bin/TMTest.exe` | 离线自检：加载 DLL、模拟主程序调用、打印各项目数值 |
| `scripts/` | 部署与重启脚本（需管理员权限） |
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
2. 采样写入共享内存 `Local\TMGraphPing`，插件 `TMJitter.dll` 读取同一份数据，
   对外提供延迟 / 抖动 / 丢包三个显示项目——**两个进程不会各自 ping 一份**；
3. `TMGraph.exe` 创建一个置顶、无激活、鼠标穿透的层窗口，按 `TrafficMonitor 窗口高度 / 41 逻辑单位`
   算出缩放，贴到皮肤左缘外侧并等高等宽绘制。

z 序要求：**TrafficMonitor 悬停弹窗 > 叠加层 > 皮肤窗口**。叠加层用
`SetWindowPos` 把自己插到「皮肤窗口的前一个兄弟窗口」下方；若 TM 弹窗已出现，则以其为锚点。
跨进程调序偶尔会被系统拒绝，此时退回到 `HWND_TOPMOST`（日志中出现 `z fallback: topmost` 属预期行为，
不影响显示，只影响极少数情况下与弹窗的遮挡关系）。

## 3. 编译

```powershell
# 依赖 zig：pip install ziglang
powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1
```

产物输出到 `bin\`。脚本会依次编译 `TMGraph.exe`、`TMJitter.dll`、`TMTest.exe`。
若已把 `zig.exe` 放进 PATH，也可直接手写命令：

```bat
zig c++ -target x86_64-windows-gnu -O2 -Wl,--subsystem,windows -o bin\TMGraph.exe src\TMGraph.cpp  -lws2_32 -luser32 -lgdi32
zig c++ -target x86_64-windows-gnu -shared -O2 -fno-exceptions -fno-rtti -o bin\TMJitter.dll src\TMJitter.cpp -lws2_32 -luser32
zig c++ -target x86_64-windows-gnu -O2 -municode -o bin\TMTest.exe src\TMTest.cpp -luser32
```

两个容易踩的坑，手写命令时留意（`build.ps1` 已处理）：

- `TMGraph.exe` 必须用 `-Wl,--subsystem,windows` 指定 GUI 子系统。写 `-mwindows` 时 zig 只给一条
  `argument unused` 警告、照常编译成功，但产物是**控制台子系统**——双击会带出一个黑框；
- `TMTest.cpp` 的入口是 `wmain`，必须加 `-municode`，否则 `lld-link` 报
  `undefined symbol: WinMain`。

自检：

```powershell
bin\TMTest.exe bin\TMJitter.dll config
```

## 4. 安装（以便携版 `D:\TrafficMonitor_V1.86_x64\TrafficMonitor` 为例）

```
TrafficMonitor\
├─ TMGraph.exe                  ← bin\TMGraph.exe
├─ TMGraph.ini                  ← config\TMGraph.ini
├─ plugins\TMJitter.dll         ← bin\TMJitter.dll
├─ plugins\TMJitter.ini         ← config\TMJitter.ini
└─ skins\皮肤11-抖动\            ← skin\ 下三个文件
```

1. 复制上述文件；
2. 双击 `scripts\应用抖动皮肤.bat`（会请求管理员权限）——切皮肤、写登录自启项、重启 TrafficMonitor 并拉起折线图；
3. 只更新折线图代码时，双击 `scripts\重启折线图.bat`（不动 TrafficMonitor，仅替换并重启 `TMGraph.exe`）。

> **必须与 TrafficMonitor 同权限运行。** ICMP 原始套接字需要管理员权限，且不同权限级进程之间的 z 序调整会被 UIPI 拦截。
> 本机 TrafficMonitor 由计划任务以最高权限启动，所以部署脚本会自行提权。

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
右侧「最大」不受纵轴影响：峰值低于 `slow_show_ms` 时给实测毫秒数，越过则饱和为「400+」；
无回包样本不参与峰值计算，不会被 `timeout_ms` 冒充成 1000。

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

「延迟」块只跟最新一拍走，四态显示：

| 状态 | 显示 | 含义 |
| --- | --- | --- |
| 尚未采到 | `--` | 无数据 |
| 低于阈值 | `350` | 实测毫秒数 |
| ≥ `slow_show_ms` | `400+` | 有回包，但慢到不必再问具体值 |
| 等满 `timeout_ms` 仍无回包 | `超时` | 真的没回来（丢包 / 断线） |

「最大」块看可见窗内的峰值，饱和规则相同，但**单点丢包不影响它**——只有整窗一个回包都没有时才显「超时」。
两块共用同一条饱和阈值：越过 `slow_show_ms` 之后，500 / 600 / 800 在显示上已无决策价值，
再给精度只会让数字更吵。

`config/TMJitter.ini` 只对插件自身的显示项目生效：`host`、`interval_ms`、`timeout_ms`。
插件同样读 `TMGraph.ini` 的共享内存数据，两者 host 保持一致即可。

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
- **DPI**：按 TrafficMonitor 窗口的实际高度换算，150% 缩放下不错位；
- **自适应**：TM 窗口消失 30 秒且进程确实退出后才自退，切换皮肤 / 重启 TM 不会误退。

未触发悬停时，叠加层与皮肤贴合后的完整外观（300×123 像素，150% 缩放）：

![未悬停状态](docs/p_panel.png)

> 左侧延迟柱状图本帧网络平稳，柱子都很矮（约 25 ms，全在绿色阈值内）；
> 右侧一列「最大」30 /「延迟」25，同样因为低于 `slow_show_ms` 而显示具体毫秒数。
> 最下面一行四个数字来自皮肤：网速（上传 / 下载）、CPU、内存。

## 7. 已知限制

- 仅 Windows x64，仅针对 TrafficMonitor 1.86 的插件接口与皮肤格式；
- 皮肤宽度改动后需同步调整 `width_units` 与 `skin/skin.xml` 的 `<jitter>` 布局；
- `z fallback: topmost` 时，极少数情形下（TM 弹窗已存在且系统拒绝跨进程调序）叠加层会盖住弹窗一瞬；
- 探针脚本 `tools/*.py` 依赖 `pywin32` / `Pillow`，仅供调试。

## 8. 开发记录

见 [`docs/HISTORY.md`](docs/HISTORY.md)，记录了从 41 px 单层皮肤到 82 px 双层皮肤、混合刻度、z 序与穿透问题的完整排查过程。

## 9. 许可

GPL-3.0。本项目包含 TrafficMonitor 的插件接口头文件 `src/include/PluginInterface.h`（Copyright © Zhong Yang，GPL-3.0），
故整体以 GPL-3.0 发布，详见 [`LICENSE`](LICENSE)。
