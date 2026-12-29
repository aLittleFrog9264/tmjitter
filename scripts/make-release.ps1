# make-release.ps1 —— 生成可上传到 GitHub Release 的产物
# 用法：powershell -NoProfile -ExecutionPolicy Bypass -File scripts\make-release.ps1 -Version v0.7.1
#       加 -SkipBuild 可跳过编译，直接用 bin\ 现有产物打包
#
# 产物（都在 dist\ 下）：
#   TMJitter_Setup_<版本>.exe          ← 主产物：双击即装，含全部文件 + 内置 TrafficMonitor V1.86 x64
#   TMJitter_Setup_<版本>.exe.sha256   ← 校验
#   TMJitter_<版本>.zip                ← 备用：exe + 说明 + 两份许可证，文件名全 ASCII 避免解压乱码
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

if (-not $Version) { $Version = 'v0.7.1' }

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
Copy-Item (Join-Path $root 'assets\LICENSE-TrafficMonitor.txt') (Join-Path $stage 'LICENSE-TrafficMonitor.txt') -Force

$readme = @"
TMJitter $Version —— TrafficMonitor 延迟柱状图叠加组件
==========================================================

用法（一步，什么都不用先装）
  双击 $setupName → 若弹 UAC 点“是” → 等它自己关掉（约 15 秒）。
  悬浮窗会直接变成：延迟柱状图 + 延迟(上)/最大(下) + 网速 / CPU / 内存。

  安装包里已经带了 TrafficMonitor V1.86 x64 便携版：
  机器上没装 TrafficMonitor 也能一键装完，不需要先去下载它。

安装程序做了什么
  1. 找 TrafficMonitor：运行中的进程 → 常见安装位置 → 扫描各盘；
     找到就用它；找不到就把内置的 V1.86 x64 解压到
     C:\Program Files\TrafficMonitor（不可写则用 %LOCALAPPDATA%\Programs\TrafficMonitor）；
  2. 写入 7 个组件文件（TMGraph.exe / TMGraph.ini / plugins 下 2 个 /
     skins\皮肤11-抖动 下 3 个）；
  3. 改 TrafficMonitor 的 config.ini：切到皮肤11-抖动、打开 CPU/内存显示与网速短格式
     （speed_short_mode，否则 "13.83 KB/s" 会盖住箭头图标）、关掉皮肤自动适配；
     全新安装时把窗口放到工作区右下角；
     原配置备份为 config.ini.tmjitter.bak；若 TM 设为「保存配置到 AppData 目录」
     （global_cfg.ini 的 portable_mode = false），%APPDATA%\TrafficMonitor\config.ini 同步改写；
  4. 登记开机自启：计划任务「TMJitter Overlay」，登录时以最高权限启动
     TrafficMonitor，再由插件把 TMGraph.exe 拉起；启动（或重启）TrafficMonitor，
     等插件把叠加层拉起来，并确认叠加层窗口真的出现。
     用计划任务而不是 HKCU\...\Run：Run 项拿不到管理员权限（TrafficMonitor 的清单
     要求管理员），叠加层会被 UIPI 挡在皮肤之下 —— 那正是 v0.6.1 柱子整块消失的原因。

关于内置的 TrafficMonitor
  - 版本固定为 V1.86 x64，不随上游更新；上游新版见
    https://github.com/zhongyang219/TrafficMonitor/releases
  - 内置版版权归 Zhong Yang，许可证为 "Anti 996" License v1.0，
    原文见包内 LICENSE-TrafficMonitor.txt（安装时也会写入 TrafficMonitor 目录）。
  - 内置配置关掉了“启动时检查更新”，避免它提示升级到未经本组件验证的版本。

卸载
  再运行一次本 exe 并加 --uninstall
  卸载只移除本组件，保留 TrafficMonitor 本体与你的其它皮肤。
  想把内置的 TrafficMonitor 一起删掉，手动删除对应目录即可。

前提
  仅 Windows x64（Win10 1803 及以上；解压优先用系统自带 tar，缺失时退回 PowerShell）。

排错
  - 装了但看不到柱子：看 TrafficMonitor 目录下的 TMGraph.log；
    若出现 hide: unsupported skin 90x41 ...，说明 TM 显示的不是本组件的 200x82 皮肤
    （多半是 TM 停在 AppData 配置模式且那边还是默认皮肤11）；重跑一次本安装器即可，
    它会同时改写程序目录与 AppData 两份 config.ini；
    若出现 z blocked: uipi (integrity mismatch...)，说明叠加层权限低于
    TrafficMonitor（多半是被 HKCU\...\Run 或旧版安装器拉起的）。v0.6.2 会自动退出
    并让插件以相同权限重启它，正常 2 秒内恢复。
  - 想确认权限是否对齐：在 TrafficMonitor 目录运行 TMGraph.exe --ildiag，
    会往 TMGraph.log 写一行 self / tm 的完整性级别与结论。
  - 目标地址默认 223.5.5.5，可改 TMGraph.ini 的 host（建议改成本地网关
    或本地 DNS，跨运营商会让抖动变大）。
  - 本程序未签名，首次运行可能被 SmartScreen 拦一次，点“更多信息 → 仍要运行”。

许可证：本组件 GPL-3.0（见 LICENSE）；内置的 TrafficMonitor 为 Anti-996 v1.0，
见 LICENSE-TrafficMonitor.txt。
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
