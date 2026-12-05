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
