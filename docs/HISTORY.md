# 开发记录

按需求轮次记录关键结论与踩过的坑，便于后续维护时快速定位。

## 第 1 轮：让皮肤显示「抖动」

**结论**：TrafficMonitor 皮肤（`skin.xml` / `config.ini`）只渲染主程序内置项目或插件声明的项目，抖动不是内置项，
必须写插件，再用 `skin.xml` 的 `<plugin_map>` 把插件项目映射进布局。

- `TMJitter.cpp` 纯 Win32，ICMP 走 `iphlpapi` 动态加载；不链接 libstdc++ / libgcc，只依赖系统 DLL；
- 抖动算法与 NetPingHud 一致：按 1 秒聚合，取相邻秒均值之差的中位数；
- 部署：`plugins\TMJitter.dll`，皮肤 `皮肤11-抖动`（原皮肤右侧加一块 42 逻辑单位的抖动区）。

## 第 2 轮：折线图不能塞进皮肤

**结论**：皮肤机制只能渲染文本项，无法画线，也无法给单个数字着色 → 折线图必须是独立贴边置顶窗口
（`TMGraph.exe`），两个进程通过共享内存 `Local\TMGraphPing` 交换采样，避免双份 ping。

- 皮肤总宽 216 → 200 逻辑单位（暗块 90 → 74，右侧三块各 42）；
- 1 逻辑单位 = 背景图 2 像素；TM 按 DPI 缩放显示位图（150% 时 0.75 倍）；
- `plugin_map` 中标签名维持 `<jitter>`，值改为 `TMPING`（已验证可解析）；
- `TMGraph.exe` 以 `WS_POPUP + TOPMOST + NOACTIVATE` 创建，每 100 ms 按 `TM 窗口高 / 41` 重算缩放并贴到左缘。

## 第 3 轮：折线图莫名消失

两个真因：

1. `UpdatePosition()` 找不到 TM 窗口超过 40 次（4 秒）就 `PostQuitMessage` —— 换皮肤 / 重启 TM 的空档正好跨过 4 秒。
   改为 300 次（30 秒），且必须曾经锁定过 TM 进程（`g_tmPid != 0`）才允许退出；
2. 从 PowerShell / CMD 里 `Start-Process` 起的进程属于该终端的作业对象，关窗口连带被杀。
   改为由插件在 TM 进程内每 10 秒守护拉起，父进程不挂在任何控制台下。

## 第 4 轮：位图边缘、拖动静止时闪黄

- 上下两排显示项的列坐标差 1 px（238 vs 237）→ 统一按布局单位取列；
- 顶边多出一条亮线 → 去掉顶边绘制；
- 拖动时偶发橙色背景 → 旧位图未重载，皮肤位图需与 `skin.xml` 一起替换后重启 TM。

## 第 5 轮：折线看起来居中

纯对数刻度下 25 ms 落在半腰（0.47），视觉上像居中。
改为 **hybrid**：0–90 ms 线性占底部 40%，90–1000 ms 对数占上部 60%；40 / 90 ms 处画阈值参考线。

## 第 6 轮：叠加层压住了 TM 的信息弹窗

第一版用「被遮挡就隐藏」规避，误伤了 TM 悬停弹窗，体验很差。
改为真正的 **z 序插层**：`SetWindowPos(h, anchor, ...)` 把叠加层插到皮肤窗口之前；
`anchor` 优先取「当前压在我们之上的 TM 弹窗」，否则取皮肤窗口的前一个兄弟窗口（`GW_HWNDPREV`）。

## 第 7 轮：鼠标穿透失败

只设 `WS_EX_TRANSPARENT` 或只处理 `WM_NCHITTEST → HTTRANSPARENT` 都不行 —— 层窗口必须是
`WS_EX_LAYERED | WS_EX_TRANSPARENT` 同时具备，且调用
`SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA)` 把整体 alpha 置为不透明后，穿透才真正生效。

## 第 8 轮：双层皮肤

折线画在皮肤矩形外，鼠标悬停时 TM 不会弹信息框（弹窗触发条件是「鼠标位于皮肤窗口矩形内」）。
把皮肤从 200×41 改成 200×82：上层整块留给折线图层，下层保留原有网速 / CPU / 内存，
`skin.xml` 内所有 item 的 `y += 41`，`<jitter>` 移到右列（`x=158, y=61`）。

## 第 9 轮：不悬停时内容全消失

`SetWindowPos` 的 `hWndInsertAfter` 语义是「排在该窗口**下方**」，锚点取成了皮肤窗口本身，
等于把自己压到皮肤之下。改为取皮肤窗口的 `GW_HWNDPREV` 作为锚点，并在插入后校验
`IsAboveSkin()`；校验失败时退回 `HWND_TOPMOST`（日志记 `z fallback: topmost`）。

## 第 10 轮：重启后仍异常

重启后 z 序依然不对：叠加层压在弹窗之上且无法感知。补两处校验：

- `FindTmPopupOverSkin()`：在同进程优先级内找出「TM 进程、可见、与皮肤矩形相交且高度 ≥ 8 px」的弹窗作为锚点；
- `IsAboveSkin()`：从 `GetTopWindow` 向下遍历，先遇到自己则判定在上，否则重排。

跨进程 `SetWindowPos` 排 z 序被系统拒绝时返回 `err=183 (ERROR_ALREADY_EXISTS)`，属正常现象，此时走 TOPMOST 退路。

## 第 11 轮：系统卡死 —— GDI 句柄泄漏

现象：机器运行一段时间后整体卡死（鼠标与画面都不响应），强制关机重启。

排查：`GetGuiResources` 采样到 `TMGraph.exe` 的 GDI 对象以约 9 个/秒的速度线性增长
（1871 → 2057，20 秒），与 10 Hz 的重绘频率吻合。

根因：`DrawSpark()` 每帧 `CreatePen` 三支画笔，循环里 `SelectObject` 选入 DC 后，
**DeleteObject 对仍处于选中状态的画笔会失败**，每帧泄漏 1 个 GDI 对象。
十分钟级就能堆到数千，逼近每进程 10000 个 GDI 句柄的配额上限，
之后全系统的 GDI 分配开始失败，桌面刷新停止 —— 表现为整机卡死。

修复：三支画笔改成静态常驻（首次创建、此后复用），画完先 `SelectObject` 换回原画笔再退出；
「最新点」画刷也改为按颜色缓存。重绘路径上不再产生任何 GDI 对象。

## 第 12 轮：折线纵轴收到 400 ms

需求：401 ms 与 1000 ms 在折线上已无区分意义，纵轴到 400 就够；但右侧「最大」仍要保留到 1000 的量程。

做法：把原先单一的 `max_ms`（同时充当纵轴上限与「最大」口径）拆成两个参数：

- `plot_max_ms`（默认 `400`）：`ValueToY()` 的归一化与 clamp、hybrid 对数段上界、`th_high` 裁剪边界全部改用它；
- `max_ms`（默认 `1000`）：只用于给「最大」数字封顶，不再参与任何坐标换算。

越界样本压到顶线而不是被截成一段平顶：`ValueToY()` 先把 `v` 压到 `g_plotMaxMs`，此时 `t = 1`，返回 `top`；
颜色由 `SevOf()` 判定，新增 `rtt > plot_max_ms → 2`（红）；超时样本按 `timeout_ms`（1000）取值，同样必然压顶。
旧配置文件缺少 `plot_max_ms` 时，启动会补写一行，避免可调项隐形、用户只能猜默认值来源。

**坑**：本次改动必须落在第 11 轮 GDI 修复之后的版本上。若拿更早的副本（00:43 基线）改代码再编译，
会把 `s_pen` / `s_dotBrush` 的静态复用一并丢掉，重新引入约 9 个/秒的 GDI 泄漏。
核对办法：`DrawSpark()` 内不应再出现「每帧 `CreatePen` 后 `DeleteObject`」的写法。

## 第 13 轮：纵轴再收到 300 ms，并修掉「重启脚本静默不生效」

需求：400 ms 仍偏高，301 ms 以上在折线上已无区分意义。

改动：`plot_max_ms` 默认 400 → 300，`config/TMGraph.ini` 同步；`max_ms` 仍为 1000。
hybrid 对数段上界随之变为 90–300 ms；0–90 ms 的低延迟段仍占底部 40%，观感不变。

**坑**：`scripts/重启折线图.bat` 原先在 `taskkill` 之后只等 `timeout /t 1` 就
`copy /Y ... >nul`。被终止进程的映像句柄未必已经释放，`copy` 失败，而 `>nul` 把错误吞掉，
脚本照旧 `start` 旧文件 —— 现象是「重启成功、版本没变」。15:44 那次即为实例：
进程 PID 从 15584 变成 7628，但 `TMGraph.exe` 的 MD5 仍是上一版 `c6d6d4cb…`。

修法：用 `tasklist` 轮询等进程真正退出（上限 10 秒）→ `copy` 最多重试 5 次 →
再用 `fc /b` 校验源与目标一致才算成功；校验不过直接报错退出，绝不启动旧程序。

## 第 14 轮：去掉「最大」的 1000 上限

需求：右侧「最大」要按实测延迟显示，不再被 1000 ms 卡住。

改动：删除 `max_ms` 参数（读取、clamp、写 ini 全部移除），`g_viewMax` 直接取窗口内实测最大值。
旧 ini 里残留的 `max_ms=1000` 会被忽略，不影响运行。

超时样本没有实测 RTT，仍按当前 `timeout_ms` 计入——所以断网时「最大」停在超时阈值上（默认 1000）。
这是「无数据」的表示法，不是硬编码上限：把 `timeout_ms` 调成 1500，「最大」也会到 1500。

**为什么不建议把超时阈值提到 2000 ms**：`PingThreadProc` 是同步 `IcmpSendEcho`，单次调用最多阻塞
`timeout_ms`，而采样节拍只有 100 ms。阈值 2000 ms 时每丢一个包就卡 2 秒，实际采样率从 10 Hz
掉到约 0.5 Hz，512 点窗口的时间跨度由 51 秒变成约 17 分钟——折线的时间轴失真，期间的抖动被抹平。
要真正支持 2 秒超时，必须把 ping 改成异步（多线程或重叠 I/O），不在本轮范围。

## 第 15 轮：纵轴上限 300 → 200，延迟超 400 ms 改显「超时」

需求：
1. 折线纵轴上限再压低到 200 ms（300 仍然偏高）；
2. 右下角「延迟」在延迟超过 400 ms 时显示「超时」，不再显示毫秒数；
3. 「最大」不做此替换，仍显示具体数值。

改动：
- `plot_max_ms` 默认 300 → 200，`config/TMGraph.ini` 同步。
- 新增 `timeout_show_ms`（默认 400）：`DrawLatencyCell()` 在「无回包」或「RTT 超过该值」时
  画「超时」二字（红色），否则画毫秒数。
- `LatestLatency()` 改为返回原始 RTT（-1 = 无回包），由调用方用 `g_total` 区分
  「无数据」与「超时」——原先它在内部就把 -1 换成 `timeout_ms`，无法区分这两种状态。
- clamp：`timeout_show_ms` 限定 40..`timeout_ms`；`plot_max_ms` 仍为 40..3000。
- 快照自检模式额外输出 `<name>-cell.bmp`（「延迟」块 63×61），用于核对「超时」二字是否被裁切。
- 「最大」块逻辑未变：窗口内实测最大值，无回包样本按 `timeout_ms` 计入。

为什么 200 可以接受：hybrid 的膝点仍是 `th_high` = 90 ms 且固定占底部 40%，
所以 0–90 ms 正常抖动的观感与旧版完全一致；90–200 ms 这一段被拉到上方 60% 的高度，
高延迟段的分辨率反而比 300 时更高，异常更早显形。代价是 200–400 ms 的样本在折线上
与真超时无法区分（都压顶红色）——由「延迟」块的具体数值 / 「超时」字样补足。

## 第 16 轮：修「px_per_sample 从未生效」导致折线糊成色带

现象：实际运行截图里折线不是一条线，而是一串粗色块 / 柱状物；绿色基线成了有厚度的实心带，
黄色与红色的交界处出现锯齿状小方块，整体不像折线图。

根因（两个叠加）：

1. `DrawSpark()` 的采样间距写死成 `step = (w - 7) / (TMPING_MAX_SAMPLES - 1)`，
   而 `px_per_sample` 这个配置项只在读取/写回 ini 时出现，**从未参与绘制**。
   512 点铺在 158 单位（100% 缩放）上时 step 被 clamp 到 1 像素，相邻采样只隔 1 像素。
2. 折线画笔是 2 像素。间距 1 像素 + 线宽 2 像素 ⇒ 每一段都被后一段覆盖一半，
   相邻样本的升降沿融成一条 2~3 像素的实心带；放大后就是"柱状块"。

修法：
- `step = px_per_sample × (w / (width_units - 42))`，让配置项真正生效。
  右侧 42 单位是数字块，故折线区单位数是 `width_units - 42`。
- 折线画笔 2 → 1 像素（`s_pen[]` 三支），不再互相覆盖。
- 快照自检改成铺满 512 点、带小幅抖动的数据，才能复现真实密度下的观感。

副作用：可见时间窗从「按 512 点硬铺」变成「按 px_per_sample 决定」。
100% 缩放下 `px_per_sample=2` ⇒ 76 点 ≈ 7.6 秒（旧版实测约 99 点 ≈ 10 秒）。
想要更长时间把该值改小（1 ⇒ 15 秒），代价是折角更密。


## 第 15 轮：默认改为柱状图，修掉折线的「升降不同色」

用户反馈两点：

1. 折线太细，看久了眼睛不舒服；
2. 折线「蹦上去」时整段是红色，「降下来」时有时红、有时黄，像是画错了。

第 2 点不是错觉，是旧代码的着色规则：
`segSev = max(前点等级, 后点等级)`，线段颜色取两端中**更严重**的一档。于是

- 红 → 绿 的过渡段被判为红（整段红）；
- 红 → 黄 → 绿 的中间那段被判为黄（所以下降时出现黄段）。

这个规则本意是"宁可高估"，但视觉上会让人以为数据在跳变。柱状图天然没有这个问题，
因为柱色只由该点自身的值决定。

改动：

- 新增 `chart`（`bar` 默认 / `line`）、`bar_width`、`line_width` 三个配置项，旧 ini 缺键时自动补写；
- `chart=bar` 时一个采样一根柱，从底边向上画，柱色按该点 `SevOf` 决定；
  柱宽自动 = 采样间距 − 1 像素，可用 `bar_width` 覆盖（上限为采样间距，不允许互相压盖）；
- 柱高沿用 `ValueToY` 的 hybrid 映射；`y >= bottom` 时抬到 `bottom - 1`，0 ms 也留 1 像素；
- 折线颜色改为统一纯白（`line_width` 1–4 像素），且整体上移 `ceil(线宽/2)`，
  让线骑在柱顶之上，避免 2 像素线把 3–6 像素高的低延迟柱砍掉一半；
- 画笔/画刷改为按「颜色 + 线宽」长期缓存（`GetCachedPen` / `GetCachedBrush`），
  数量恒定、进程生命周期内不删除，继续保持第 11 轮的无泄漏约定；
- `px_per_sample` 默认 2 → 4，合法区间放宽到 1..16，可见时长 ≈ 15.2 / `px_per_sample` 秒。

取舍：白线默认关闭（`line_width=0`）。低延迟段的柱子只有 3~6 像素高，
2 像素白线即便上移也会比柱子本身更抢眼；需要趋势线时打开即可。

## 第 17 轮：数字饱和为「400+」，与「超时」彻底分开

**结论**：RTT 越过某个阈值之后，具体是 450 还是 800 已经没有决策价值——本机网络一旦进入那个区间，
该做的判断（要不要换个节点、要不要排查）早就做完了。所以数字应当**饱和**，而不是继续报精度。

但**不能直接套用「超时」这个词**。此前「延迟」块在 RTT > 400 时就显「超时」，
等于把两件不同的事压成一个字：

- 无回包：等满 `timeout_ms` 一个字节都没回来 → 丢包 / 断线；
- 有回包但慢：返回了 450 ms → 拥塞。

两者都叫「超时」的话，看到「超时」无法判断是丢还是慢，而且插件里那个「丢包率」
（= `totalFail / total`，统计的正是 `rtt < 0` 的样本）会与视觉效果对不上号。

改动：

- 新增 `slow_show_ms`（默认 400），取代 `timeout_show_ms`；仍兼容旧键，老 ini 缺键时自动补写，
  改阈值不必再改代码；
- 显示改为四态：`--`（无数据）/ 具体毫秒（< `slow_show_ms`）/ `400+`（≥ 阈值，红）/ `超时`（无回包，红）；
- 「最大」块**不再判定丢包**——单点无回包不影响它，只有整窗一个回包都没有时才显「超时」；
- `plot_max_ms=200`（纵轴）一行未动，继续只管图、不管数字。

取舍：「最大」不判丢包是刻意放宽的。可见窗约 39 个样本，若"窗内出现一个无回包即整块显「超时」"，
则 1% 丢包率下约 32%、2% 下约 55%、5% 下约 87% 的时间看不到峰值——一个数字长期不可见，
比它偶尔偏高更糟。丢包这件事交给「延迟」块（逐拍）与「丢包率」（比例），三者职责不重叠。

**被否决的方案（记录以免重犯）**：一度把采样改成 `IcmpSendEcho2` 异步 + 多槽位在途，
让发包节拍固定 10 Hz、与 RTT 解耦。实测有效——218 ms 目标下旧同步实现只有 3 Hz（`gap_avg` 344 ms），
异步版稳定在 9.8 Hz。但用户否决：横向推进速度本身就是回包速率的可视化，
"顿一下再整屏跳一格"是真实信息的呈现，抹平它是化妆而非改进。
若将来仍要做，正确路径是把**横轴改成时间轴并露出缺口**，而不是改采样时钟。
（异步实现已另存为工作副本中的 `TMGraph.async.cpp`，**未纳入本仓库**。）

回归手段：`TMGraph.exe --snapshot out.bmp` 现输出 6 张用例（主图 / 延迟块 ×3 / 丢包但峰值 350 / 整窗断流），
覆盖全部显示分支；其中「丢包但峰值 350」专门锁住本轮这条规则。

## v0.6.0 —— 为什么「别人下载后不能一键用」

### 现象

外部用户下载旧包（v0.5.0 及更早）后，实际外观是：延迟图贴在悬浮窗**上方**、
右侧只剩一个飘在面板外的「最大」，CPU / 内存两格消失。
也就是「只看到一小块」的那张截图。

### 根因（三条，叠加）

1. **发布包只装裸文件。** zip 里是 `TMGraph.exe` + `plugins\` + `skins\`，
   安装说明要求人手复制 7 个文件、再右键菜单切皮肤、最后手动重启。
   绝大多数人只会双击 `TMGraph.exe`——于是叠加层贴在**旧的 41 单位单层皮肤**上：
   `UpdatePosition()` 判定 `unitsH <= 60` 走单层分支，把上图放到 `r.top - hTotal`，
   右列数字画在皮肤之外，看起来就是「图跑到上面、最大飘出去」。
2. **部署脚本写死作者本机路径。** `apply-jitter-skin.ps1` 里 `$dir` 是
   `D:/TrafficMonitor_V1.86_x64/TrafficMonitor`，`restart-tmgraph.ps1` 指向
   `TMJitter-src`。别人双击 `.bat` 只会改到不存在的目录，或复制到不存在的位置。
3. **两份清单都要求管理员权限。** `TrafficMonitor.exe` 自身是 `requireAdministrator`，
   它拉起的 `TMGraph.exe` 也必须同级，否则 UIPI 会拦掉跨进程 z 序。旧包没有任何
   提权逻辑，用户以普通权限双击 `TMGraph.exe` 时，要么被 UAC 挡掉，要么层级不对被皮肤盖住。

另外 `skin.xml` 的 `layout_s` 是 90×82：一旦用户关掉「显示 CPU/内存」，
TrafficMonitor 会切到窄版，叠加层仍按 200 单位算坐标，右列必然错位。

### 修法

- 新增 `src/TMSetup.cpp`：单文件安装器，7 个文件由 `scripts/gen-payload.py` 内嵌进 exe，
  清单声明 `requireAdministrator`（系统弹一次 UAC），自动定位 TM 目录、写文件、
  改 `config.ini`（切皮肤 / 开 CPU 内存 / 关皮肤自动适配 / 收回越界位置，保留 UTF-8 BOM）、
  写 `HKCU\...\Run\TMGraph`、重启 TM、等插件拉起叠加层并校验 `TMGraphOverlay` 可见。
  失败会逐条说明卡在哪一步，日志写 `<TM>\TMJitterSetup.log`。
- `layout_s` 由 90×82 改成 200×82，窄版也不再有错位。
- 删除写死路径的四个部署脚本；`make-release.ps1` 改为产出 `TMJitter_Setup_<ver>.exe`。

## v0.6.1 —— 把上游便携包也装进去，做到真正零依赖

### 动机

v0.6.0 解决了「一键」，但仍要求机器上先有 TrafficMonitor。用户拿到的是一个
「先装 A，再装 B」的两步流程，而 A 的下载页对普通用户并不显然。v0.6.1 把 A 也一起带走。

### 做法

- `assets/TrafficMonitor_V1.86_x64.zip`（1,471,133 B，sha256 `948ddc12…`，与上游 release 的 digest 一致）
  以 `RCDATA` 资源编进安装器，exe 从 949,760 B 涨到 2,430,976 B；
- 安装流程改为：找 TM（进程 → 同级 → 常见位置 → 扫盘）→ **找不到就解压内置包**
  到 `C:\Program Files\TrafficMonitor`（不可写退 `%LOCALAPPDATA%\Programs\TrafficMonitor`）；
- 解压用系统自带 `tar.exe`（bsdtar，Win10 1803+），失败退回 `Expand-Archive`；
  两者都失败才提示手动选目录。zip 内层是单个 `TrafficMonitor\`，解压后摊平复制；
- 全新安装没有 `config.ini`，因此附带 `assets/config-fresh.ini` 模板
  （`keep_if_exists=1`：已有配置的用户完全不受影响），并把窗口放到工作区右下角；
- 模板关掉 `check_update_when_start`：内置版是冻结版本，不该被提示去升级到未经本组件验证的 TM；
- 许可证合规：Anti-996 v1.0 第 1 条要求随副本附带许可证原文，故解压后写
  `LICENSE-TrafficMonitor.txt`，发布 zip 里也放一份；
- 新增 `--target <目录>`（指定/新建安装目录）、`--no-start`（只写文件，便于离线验证）；
- 提权判断细化：要写 Program Files、或目标目录不可写、或停不掉正在运行的实例时才提权；
  目标目录与运行实例不同时不再结束进程，避免影响用户正在用的那份。

### 顺带修正

`README` 原先把上游 TrafficMonitor 写成 GPL-3.0，实际是 **Anti-996 License v1.0**
（GitHub API 标为 `NOASSERTION`）。`PluginInterface.h` 文件头只有版权行，没有 GPL 字样。
本项目自身仍是 GPL-3.0，但两者需要分别声明。

### 验证

在空目录 `--target` + `--no-start` 实跑：解压出 `TrafficMonitor.exe`（1,934,336 B，与 zip 内 sha256 一致）、
11 个语言文件、13 套皮肤、两个硬件监控 DLL；7 个组件文件到位；
`config.ini` 为 `skin_selected=皮肤11-抖动 / show_cpu_memory=true / skin_auto_adapt=false`、
位置 `(2236, 1381)`（工作区右下角）；`TMTest.exe` 在新目录上读出 `TMPING 31~409 ms`、`TMJITTER 36~67`、`TMLOSS 0%`。

## v0.6.2 —— 柱状图与「最大」整块消失：UIPI 与完整性级别

### 症状

悬浮窗只剩右下的「延迟」，上排柱状图与右上「最大」都变成一块纯深蓝；
`TMGraph.log` 每 5 秒一行 `z fallback: topmost`，偶尔改成 `z blocked: uipi`。

### 排查（先证伪再定位）

1. 用 `PrintWindow` 把叠加窗**自身**的绘制结果导成图片：柱子完整、`最大 29` 正常
   → 绘制代码没问题，问题在合成/层叠；
2. 同一时刻屏幕实拍：上半部分纯深蓝 → 确认被皮肤位图盖住；
3. 枚举两个进程的窗口 z 序：面板 `26`、延迟块 `25`、皮肤 `27` → 面板在皮肤之下；
4. 读进程令牌：`TrafficMonitor = 0x3000 (High)`、`TMGraph = 0x2000 (Medium)`；
5. 用受控窗口验证 `SetWindowPos` 的 `hWndInsertAfter` 语义，确认代码方向没错
   （锚点确实"排在锚点之后"，不是压到皮肤下面）。

### 真因

`TrafficMonitor.exe` 的清单是 `requireAdministrator`，它永远是 High；而 `TMGraph.exe`
没有清单，权限跟随启动者。安装器把自启写进 `HKCU\...\Run\TMGraph`，开机时由资源管理器
拉起 → **Medium**。UIPI 规定低完整性进程不得改变高完整性窗口的 z 序，于是
`SetWindowPos(面板, 锚点)` 与退路的 `HWND_TOPMOST` **都被静默拒绝** ——
叠加层永远到不了皮肤之上。柱状图与「最大」画在同一块面板窗上，所以一起消失；
「延迟」是另一个窗口，恰好排在皮肤之上，因此还能显示。

同一个 exe 由插件 `EnsureGraph()` 用 `CreateProcess` 拉起时是 High（继承 TM 令牌），
这就是"有时正常、有时全没"的原因。

### 修法（让程序自己扛住，而不是靠用户记住不要重复触发）

- `TMGraph.cpp` 新增 `IntegrityOk()`：每 2 秒读一次自身与 TM 的令牌完整性级别，
  **自身更低就写日志、隐藏两层、`PostQuitMessage` 退出**；
- 不能自我提权：`CreateProcessWithTokenW` 需要 `SeImpersonatePrivilege`（Medium 没有），
  `ShellExecute "runas"` 会每次开机弹 UAC。所以选择"让位"——退出后由 TM 进程内的
  插件守护重新拉起，子进程继承 TM 令牌，级别自然对齐；
- `TMJitter.cpp` 守护间隔 10 s → **2 s**，退出到重建的空窗几乎不可见；
- 新增 `TMGraph.exe --ildiag`：只做一次比对，往 `TMGraph.log` 写
  `self` / `tm` / `verdict`，给这类问题一个不需要调试器的手电筒；
- `PlaceAboveSkin()` 的退路日志区分两种情况：`z fallback: topmost`（置顶成功）
  与 `z blocked: uipi`（连置顶都被拒 = 权限错配），停止把后者当正常现象；
- 孤儿实例：从来没见过 TM 的进程 60 秒后自退（旧自启项会造出这种什么都没干的进程）；
- `TMSetup.cpp` 自启改为**计划任务 `TMJitter Overlay`**（`ONLOGON` + `RL HIGHEST`）
  启动 TrafficMonitor，并清理旧 `Run\TMGraph` 与失效任务 `TMGraph`；
  这样从源头不再产生权限错配，也让"开机就能看到"真正成立（此前 Run 项只起了一个
  没有 TM 可贴的孤儿叠加层）。

### 验证

- `--ildiag` 在 Medium 会话中对 High 的 TM：`self=0x2000 tm=0x3000 verdict=would-exit`；
- 用仅改互斥体名的测试构建（避免与在跑的实例抢单例）实跑：日志依次为
  `start` → `exit: integrity mismatch self=0x2000 tm=0x3000` → `exit: message loop end`，
  进程确实消失，说明"检测→退出"这条链是通的；
- 修复前的现场：面板在皮肤之下、柱子不可见；修复后（High 实例）：面板 `26` /
  延迟块 `25` / 皮肤 `27`，柱状图与 `最大` 都回来了；
- `schtasks` 命令行用同构探针程序验证参数拆分：`/TR` 收到的是单个参数
  `"D:\Program Files\TrafficMonitor\TrafficMonitor.exe"`（含引号），与 schtasks 文档要求一致。

## v0.7.0 —— 开机后长歪：TM 改读 AppData 配置；「延迟 / 最大」上下对调

### 症状（开机自启必现）

悬浮窗只剩一半：柱状图盖在皮肤上半截，右列「最大 / 延迟」浮在面板外，下面只露出半行 `2.31 KB`。

### 排查

1. 实时枚举窗口：`TrafficMonitor` 皮肤窗 `90×41`（虚拟坐标；150% 下物理 `134×61`），
   `TMGraph` 面板 `90×20`、延迟块 `19×21`——面板宽度与 TM 窗一致、高度只有一半；
2. `TMGraph` 的贴边公式 `unitsH = hTotal*200/w > 60` 在 90×41 上算出 `91`，**把单层误判成双层**；
3. 进程路径是 `D:/Program Files\TrafficMonitor\TrafficMonitor.exe`，该目录下 `skins\皮肤11-抖动\skin.xml`
   确实是 200×82 的新版——但 TM 窗口分明是 90×41，说明它读的不是这份皮肤配置；
4. 原因在 `global_cfg.ini`：`[config] portable_mode = false` → TM 改读 `%APPDATA%\TrafficMonitor\config.ini`
   （12-29 01:30 新建的出厂默认：`skin_selected = 皮肤11`、`show_cpu_memory = false`），
   而安装器 v0.6.2 只改程序目录的 `config.ini`，改的那份自 01:28 之后再没被 TM 读过；
5. 混合证据：`%APPDATA%\TrafficMonitor\config.ini` 里 `position_x = 2307` 与当前窗口一致，
   `show_cpu_memory = false` 与 90×41 的 `layout_s` 一致。

### 修法

- **安装器**：`TmConfigInAppData()` 读 `<TM>\global_cfg.ini` 的 `portable_mode`，为 0 时
  `PatchConfigFile()` 同样处理 `%APPDATA%\TrafficMonitor\config.ini`（不存在就用刚改好的程序目录那份复制垫底），
  卸载的 `ResetSkinSelection()` 两份一并恢复；
- **叠加层**：删掉 `hTotal*200/w` 判别式，改用 `GetDpiForWindow(TM 窗口)` 的缩放核对真实像素：
  `200×82×sc` 双层、`200×41×sc` 旧单层，两者都不是就隐藏两层并写 `hide: unsupported skin WxH`，
  不再把上半截糊到别的皮肤上（150% 下 90×41 = 134×61，旧公式必误判）；
- **对调「延迟 / 最大」**：右上改为「延迟」（最新一拍），右下改为「最大」（可见窗峰值）。
  两块仍分属两个窗口：上格随 `DrawPanel` 画（`FormatLatencyText`），下格由 `DrawMaxCell` 画
  （`FormatMaxText`，读 `DrawSpark` 每拍重算的 `g_viewMax`）；
- **快照自检**改为：`out.bmp`（面板：柱状图 + 右上延迟）、`out-max.bmp`（右下最大）、
  `out-lat-350.bmp` / `out-lat-timeout.bmp`（延迟 350 / 超时）、`out-drop.bmp` + `out-max-drop.bmp`
  （窗内有丢包但峰值 350 → 最大仍为 350）、`out-blackout.bmp` + `out-max-timeout.bmp`。
  快照模式里 `DrawMaxCell` 不刷新 `g_viewMax`，所以每个「最大」用例前先画一次面板（实机里两块同一个
  `WM_TIMER` 成对失效，顺序天然成立）。

### 验证

- `--snapshot` 的 8 张图逐张核对（延迟 400+ / 350 / 超时；最大 400+ / 350 / 超时；丢包不遮蔽峰值）；
- 本机实跑：修复 AppData 配置并重启 TM 后，窗口恢复 300×123，右上「延迟」、右下「最大」；
  把 TM 切回「皮肤11」时叠加层隐藏且日志出现 `hide: unsupported skin ...`。

## v0.7.1 —— v0.7.0 在 AppData 默认配置下暴露的两处观感回归

### 1. 上半截比下半截更实、发黑（透明度）

- **现象**：右上「延迟/最大」两块和柱状图明显比下面的网速/CPU/内存行更“实”，像贴了块不透明黑布。
- **原因**：TM 主窗是 `WS_EX_LAYERED` + `LWA_ALPHA`，alpha 由设置里的「透明度」决定
  （AppData 默认 `transparency = 80` → alpha 204，实测 `GetLayeredWindowAttributes` 得 204）。
  叠加层两层窗口创建时固定 `SetLayeredWindowAttributes(..., 255, LWA_ALPHA)`；
  v0.6.x 的 exe 目录配置是模板里的 `transparency = 100`（alpha 255）所以看不出来，
  切到 AppData 默认配置后上下两半的 alpha 不一致。
- **修法**：`ApplySameAlpha()` 每拍读 `GetLayeredWindowAttributes(g_tmWnd)`，把 `bAlpha` 同步给
  `g_hwnd` / `g_hwndCell`（值不变不重复调用）；TM 里改透明度，叠加层跟着变。

### 2. 网速数字盖住箭头图标

- **现象**：`↑13.83 KB/s` 首位数字压在皮肤位图的箭头图标上（`↑` 与文字重叠）。
- **原因**：AppData 默认配置 `speed_short_mode = false` → 网速显示成 `13.83 KB/s`；
  `skin.xml` 的 `up/down` 格子只有 53 布局单位宽（`x=15..68`，右对齐），
  长格式文本比格子宽出约 10 单位，向左溢出到 `x≈4` 的箭头图标上。
  模板 `assets/config-fresh.ini` 本来就是 `speed_short_mode = true`（`3.2 K/s` 放得下）。
- **修法**：`TMSetup.cpp` 的 `PatchConfigFile` 增加 `speed_short_mode = true`（键存在则改写，
  缺则补写），与 `skin_selected` / `show_cpu_memory` 同级处理；两份 config 都生效。

### 验证

- `--snapshot` 8 张图不回归（绘制逻辑未动）；
- 安装器离线 4 用例复跑：`speed_short_mode` 在已存在/缺失两种 AppData 配置下都被置为 `true`，
  其余键、CRLF、BOM 保持不变；
- 实机：TM 处于 AppData 模式（`transparency = 80`）时，叠加窗 alpha 由 255 变为 204，与主窗一致；
  网速栏回到 `K/s` 短格式，箭头不再被压。
