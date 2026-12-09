# make-release.ps1 —— 生成可上传到 GitHub Release 的产物
# 用法：powershell -NoProfile -ExecutionPolicy Bypass -File scripts\make-release.ps1 -Version v0.6.0
#       加 -SkipBuild 可跳过编译，直接用 bin\ 现有产物打包
#
# 产物（都在 dist\ 下）：
#   TMJitter_Setup_<版本>.exe          ← 主产物：双击即装，含全部文件
#   TMJitter_Setup_<版本>.exe.sha256   ← 校验
#   TMJitter_<版本>.zip                ← 备用：exe + 说明 + 许可证，文件名全 ASCII 避免解压乱码
#
# 为什么要单文件 exe：
#   旧包要人手复制 7 个文件、右键切皮肤，绝大多数人只双击了 TMGraph.exe，
#   于是叠加层贴在旧的单层皮肤上 —— 就是 issue 里那张“只看到一小块”的截图。
param(
    [string]$Version = '',
    [switch]$SkipBuild
)

$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$bin  = Join-Path $root 'bin'
$dist = Join-Path $root 'dist'

if (-not $Version) { $Version = 'v0.6.0' }

if (-not $SkipBuild) {
    Write-Host '[1/3] build' -ForegroundColor Cyan
    & (Join-Path $root 'build.ps1')
    if ($LASTEXITCODE -ne 0) { throw 'build failed' }
} else {
    Write-Host '[1/3] build skipped' -ForegroundColor DarkGray
}

$setup = Join-Path $bin 'TMJitterSetup.exe'
foreach ($f in @($setup, (Join-Path $bin 'TMGraph.exe'), (Join-Path $bin 'TMJitter.dll'))) {
    if (-not (Test-Path $f)) { throw "缺少产物：$f（先运行 build.ps1）" }
}

Write-Host '[2/3] stage' -ForegroundColor Cyan
$stage = Join-Path $dist "TMJitter_$Version"
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
New-Item -ItemType Directory -Force -Path $stage | Out-Null

$setupName = "TMJitter_Setup_$Version.exe"
Copy-Item $setup (Join-Path $stage $setupName) -Force
Copy-Item (Join-Path $root 'README.md') (Join-Path $stage 'README.md') -Force
Copy-Item (Join-Path $root 'LICENSE')   (Join-Path $stage 'LICENSE')   -Force

$readme = @"
TMJitter $Version —— TrafficMonitor 延迟柱状图叠加组件
==========================================================

用法（一步）
  双击 $setupName → 若弹 UAC 点“是” → 等它自己关掉。
  悬浮窗会直接变成：延迟柱状图 + 最大/延迟 + 网速/CPU/内存。
  不需要手工复制文件，也不需要右键菜单切皮肤。

安装程序做了什么
  1. 自动找到 TrafficMonitor 目录（运行中的进程 → 常见安装位置 → 扫描各盘 →
     都找不到才让你手动选文件夹）；
  2. 结束旧实例，写入 7 个文件（TMGraph.exe / TMGraph.ini /
     plugins\TMJitter.dll / plugins\TMJitter.ini / skins\皮肤11-抖动\ 三个文件）；
  3. 改 TrafficMonitor 的 config.ini：切到皮肤11-抖动、打开 CPU/内存显示、
     关掉皮肤自动适配（避免深色/浅色主题把它切成别的皮肤），
     并把窗口位置上移到屏幕内（双层面板比原来高一倍）；原配置备份为
     config.ini.tmjitter.bak；
  4. 写开机自启 HKCU\...\Run\TMGraph，然后重启 TrafficMonitor，
     等插件把 TMGraph.exe 拉起，并确认叠加层窗口真的出现。

卸载
  再运行一次 $setupName --uninstall
  （或：结束 TMGraph.exe，删掉 TMGraph.exe / TMGraph.ini /
   plugins\TMJitter.dll / plugins\TMJitter.ini / skins\皮肤11-抖动）
  卸载不会动 TrafficMonitor 本体和你自己的其它皮肤。

前提
  仅 Windows x64，仅 TrafficMonitor 1.86（x64）及以上。

排错
  - 提示“没有找到 TrafficMonitor”：把本 exe 复制到 TrafficMonitor.exe
    所在文件夹再运行，或在弹窗里手动选择该文件夹。
  - 装了但看不到柱子：看 TrafficMonitor 目录下的 TMGraph.log；
    出现 z fallback: topmost 属预期（表示跨进程调序被拒，退回置顶）。
  - 目标地址默认 223.5.5.5，可改 TMGraph.ini 的 host（建议改成本地网关
    或本地 DNS，跨运营商会让抖动变大）。
  - 本程序未签名，首次运行可能被 SmartScreen 拦一次，点“更多信息 → 仍要运行”。

许可证：GPL-3.0（见 LICENSE）。本组件派生自 TrafficMonitor 生态，
修改与再分发须遵守 GPL-3.0，并保留上游版权声明。
"@
Set-Content -LiteralPath (Join-Path $stage '安装说明.txt') -Value $readme -Encoding UTF8

Write-Host '[3/3] pack' -ForegroundColor Cyan
$exeOut = Join-Path $dist $setupName
if (Test-Path $exeOut) { Remove-Item $exeOut -Force }
Copy-Item $setup $exeOut -Force
$hash = (Get-FileHash $exeOut -Algorithm SHA256).Hash.ToLower()
"$hash  $setupName" | Set-Content -LiteralPath "$exeOut.sha256" -Encoding ASCII

$zip = Join-Path $dist "TMJitter_$Version.zip"
if (Test-Path $zip) { Remove-Item $zip -Force }
Compress-Archive -Path "$stage\*" -DestinationPath $zip -CompressionLevel Optimal

$zipHash = (Get-FileHash $zip -Algorithm SHA256).Hash.ToLower()
"$zipHash  TMJitter_$Version.zip" | Set-Content -LiteralPath "$zip.sha256" -Encoding ASCII

Write-Host '[done]' -ForegroundColor Green
'{0}  {1:N0} B  sha256={2}' -f $setupName, (Get-Item $exeOut).Length, $hash
'{0}  {1:N0} B  sha256={2}' -f (Split-Path $zip -Leaf), (Get-Item $zip).Length, $zipHash
Write-Host "解压预览目录：$stage"
Write-Host ''
Write-Host '上传到 GitHub Release 时：' -ForegroundColor Yellow
Write-Host "  资产 1：dist\$setupName   ← 主推荐下载" -ForegroundColor Yellow
Write-Host "  资产 2：dist\TMJitter_$Version.zip" -ForegroundColor Yellow
Write-Host '  正文里只写一句：下载 exe，双击，UAC 点“是”。' -ForegroundColor Yellow
