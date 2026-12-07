# make-release.ps1 —— 生成可上传到 Gitee/GitHub Release 的组件包
# 用法：powershell -NoProfile -ExecutionPolicy Bypass -File scripts\make-release.ps1 -Version v0.4.0
#       加 -SkipBuild 可跳过编译，直接用 bin\ 现有产物打包
#
# 产物：dist\TMJitter_<版本>.zip   +  同目录下 .sha256 校验文件
#
# 包内布局与 README 第 4 节「安装」一致，解压后按 安装说明.txt 复制到 TrafficMonitor 目录即可。
param(
    [string]$Version = '',
    [switch]$SkipBuild
)

$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$bin  = Join-Path $root 'bin'
$dist = Join-Path $root 'dist'

if (-not $Version) { $Version = 'v0.4.0' }

if (-not $SkipBuild) {
    Write-Host "[1/4] build" -ForegroundColor Cyan
    & (Join-Path $root 'build.ps1')
    if ($LASTEXITCODE -ne 0) { throw 'build failed' }
} else {
    Write-Host '[1/4] build skipped' -ForegroundColor DarkGray
}

$need = @('TMGraph.exe', 'TMJitter.dll')
foreach ($f in $need) {
    $p = Join-Path $bin $f
    if (-not (Test-Path $p)) { throw "缺少产物：$p（先运行 build.ps1）" }
}

Write-Host '[2/4] stage' -ForegroundColor Cyan
$stage = Join-Path $dist "TMJitter_$Version"
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
New-Item -ItemType Directory -Force -Path $stage          | Out-Null
New-Item -ItemType Directory -Force -Path "$stage\plugins" | Out-Null
New-Item -ItemType Directory -Force -Path "$stage\skins\皮肤11-抖动" | Out-Null
New-Item -ItemType Directory -Force -Path "$stage\scripts" | Out-Null
New-Item -ItemType Directory -Force -Path "$stage\docs"    | Out-Null

# 二进制
Copy-Item (Join-Path $bin 'TMGraph.exe')  "$stage\TMGraph.exe"        -Force
Copy-Item (Join-Path $bin 'TMJitter.dll') "$stage\plugins\TMJitter.dll" -Force

# 配置（首次安装用；已有配置文件时不要覆盖，见安装说明）
Copy-Item (Join-Path $root 'config\TMGraph.ini')  "$stage\TMGraph.ini"          -Force
Copy-Item (Join-Path $root 'config\TMJitter.ini') "$stage\plugins\TMJitter.ini"  -Force

# 皮肤
Copy-Item (Join-Path $root 'skin\*.bmp')    "$stage\skins\皮肤11-抖动\" -Force
Copy-Item (Join-Path $root 'skin\skin.xml') "$stage\skins\皮肤11-抖动\" -Force

# 脚本
foreach ($s in @('应用抖动皮肤.bat', '重启折线图.bat', 'apply-jitter-skin.ps1', 'restart-tmgraph.ps1')) {
    $p = Join-Path $root "scripts\$s"
    if (Test-Path $p) { Copy-Item $p "$stage\scripts\$s" -Force }
}

# 文档与许可证
Copy-Item (Join-Path $root 'README.md') "$stage\README.md" -Force
Copy-Item (Join-Path $root 'LICENSE')   "$stage\LICENSE"   -Force
foreach ($png in @('now_full.png', 'p_hover.png')) {
    $p = Join-Path $root "docs\$png"
    if (Test-Path $p) { Copy-Item $p "$stage\docs\$png" -Force }
}

# 安装说明
$readme = @"
TMJitter $Version —— TrafficMonitor 延迟柱状图叠加组件
==========================================================

本包只含「叠加组件」，不含 TrafficMonitor 本体。
请先安装 TrafficMonitor（V1.86 x64 便携版及以上），再把下列文件复制进去。

一、组件包内容
  TMGraph.exe                       叠加层窗口（ICMP 采样 + 绘图）
  TMGraph.ini                       它的配置
  plugins\TMJitter.dll              TrafficMonitor 插件
  plugins\TMJitter.ini              插件配置
  skins\皮肤11-抖动\                配套皮肤（200x82 逻辑单位，上层留给图表）

二、安装（手动复制，约 1 分钟）
  设 TrafficMonitor 目录为  <TM>（例：D:\TrafficMonitor_V1.86_x64\TrafficMonitor）

  1. 复制 TMGraph.exe、TMGraph.ini            ->  <TM>\
  2. 复制 plugins\TMJitter.dll、TMJitter.ini    ->  <TM>\plugins\
  3. 复制 skins\皮肤11-抖动\ 整个文件夹         ->  <TM>\skins\
  4. 启动 TrafficMonitor，右键菜单 -> 皮肤 -> 皮肤11-抖动
  5. 双击 <TM>\TMGraph.exe 启动图表（需管理员权限，与 TrafficMonitor 同权限）

  注意：若 <TM>\TMGraph.ini 已存在，请勿覆盖，否则会丢掉你调过的参数。

三、配置要点（TMGraph.ini）
  px_per_sample   柱子宽度与滚动速度，1~16；可见时长约 15.2 / 该值 秒
  bar_width       柱宽（布局单位），0 = 自动填满间距并留 1 像素缝
  line_width      叠加纯白趋势线，0 = 不画，1~4 为线宽
  chart           bar 柱状（默认） / line 折线
  plot_max_ms     纵轴上限，默认 200；超过的样本压到顶部并涂红
  slow_show_ms    数字饱和阈值，默认 400；达到即显示「400+」而非具体毫秒
                  （等满 timeout_ms 仍无回包才显示「超时」，两者含义不同）

四、排错
  - 图表没出现：确认 TMGraph.exe 与 TrafficMonitor.exe 权限级别相同；
    两者不同权限时窗口层级调整会被 UIPI 拦截，图表可能被压在皮肤后面。
  - 日志：TMGraph.log（与 TMGraph.exe 同目录），出现 z fallback: topmost 属预期。
  - 本包 scripts\ 下的两个脚本按作者的机器路径写死（<TM>\TMJitter-src），
    仅供作者本机使用；其他人请按上面的手动步骤安装。

许可证：GPL-3.0（见 LICENSE）。本组件派生自 TrafficMonitor 生态，
修改与再分发须遵守 GPL-3.0，并保留上游版权声明。
"@
Set-Content -LiteralPath "$stage\安装说明.txt" -Value $readme -Encoding UTF8

Write-Host '[3/4] zip' -ForegroundColor Cyan
$zip = Join-Path $dist "TMJitter_$Version.zip"
if (Test-Path $zip) { Remove-Item $zip -Force }
Compress-Archive -Path "$stage\*" -DestinationPath $zip -CompressionLevel Optimal

$hash = (Get-FileHash $zip -Algorithm SHA256).Hash.ToLower()
"$hash  TMJitter_$Version.zip" | Set-Content -LiteralPath "$zip.sha256" -Encoding ASCII

Write-Host '[4/4] done' -ForegroundColor Green
$len = (Get-Item $zip).Length
'{0}  {1:N0} B  sha256={2}' -f (Split-Path $zip -Leaf), $len, $hash
Write-Host "解压预览目录：$stage"
Write-Host '下一步：在 Gitee 网页 仓库 -> 服务 -> Release -> 新建 Release，粘贴 tag 与说明，上传该 zip。'
