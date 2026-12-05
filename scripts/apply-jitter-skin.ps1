$ErrorActionPreference = 'Stop'

# --- 自提升为管理员（TrafficMonitor 以管理员权限运行，关闭它需要提权） ---
$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) {
    Write-Host '正在申请管理员权限（会弹出 UAC 提示，请点“是”）...'
    Start-Process -FilePath 'powershell.exe' -Verb RunAs -ArgumentList @(
        '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$PSCommandPath`""
    ) | Out-Null
    exit
}

$dir     = 'D:\TrafficMonitor_V1.86_x64\TrafficMonitor'
$exe     = Join-Path $dir 'TrafficMonitor.exe'
$cfg     = Join-Path $dir 'config.ini'
$src     = Join-Path $dir 'TMJitter-src'
$graph   = Join-Path $dir 'TMGraph.exe'
$dll     = Join-Path $dir 'plugins\TMJitter.dll'
$skin    = '皮肤11-抖动'
# 窗口位置不再强制改写：皮肤宽度没变，用户自己摆在哪就留在哪（读 config.ini 里已有的 position_x）

# --- 1. 关闭折线图与 TrafficMonitor（正常退出，让 TM 保存配置） ---
Get-Process -Name TMGraph -ErrorAction SilentlyContinue | ForEach-Object { Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue }
$p = Get-Process -Name TrafficMonitor -ErrorAction SilentlyContinue
if ($p) {
    foreach ($proc in $p) { $proc.CloseMainWindow() | Out-Null }
    Start-Sleep -Seconds 2
    $p = Get-Process -Name TrafficMonitor -ErrorAction SilentlyContinue
    if ($p) {
        foreach ($proc in $p) { Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue }
        Start-Sleep -Seconds 1
    }
}

if (-not (Test-Path $cfg)) { Write-Host "找不到 $cfg" -ForegroundColor Red; Read-Host '按回车退出'; exit 1 }

# --- 2. 安装 / 更新二进制 ---
try {
    if (Test-Path (Join-Path $src 'TMGraph.exe')) { Copy-Item (Join-Path $src 'TMGraph.exe') $graph -Force }
    if (Test-Path (Join-Path $src 'TMJitter.dll')) {
        New-Item -ItemType Directory -Force -Path (Split-Path $dll) | Out-Null
        Copy-Item (Join-Path $src 'TMJitter.dll') $dll -Force
    }
} catch {
    Write-Host "复制程序文件失败：$($_.Exception.Message)" -ForegroundColor Red
}

# --- 3. 切换皮肤并修正窗口位置（窗口宽度变了，右边要保持贴边） ---
Copy-Item $cfg "$cfg.bak_$(Get-Date -Format yyyyMMdd_HHmmss)" -Force
$lines = Get-Content -LiteralPath $cfg -Encoding UTF8
$lines = $lines -replace '^skin_selected\s*=.*', "skin_selected = $skin"

# 皮肤从 200x41 改成 200x82（上下两层：上层折线，下层原有信息），
# 窗口高度多了一半，所以把 top 上移 61 像素，保持"底边不动"。只做一次。
$marker = Join-Path (Join-Path $dir 'tools') '.skin82.done'
if (-not (Test-Path $marker)) {
    $line = $lines | Where-Object { $_ -match '^position_y\s*=' } | Select-Object -First 1
    if ($line -and $line -match 'position_y\s*=\s*(-?\d+)') {
        $y = [int]$Matches[1] - 61
        if ($y -lt 0) { $y = 0 }
        $lines = $lines -replace '^position_y\s*=.*', "position_y = $y"
        Write-Host "窗口上移 61px（position_y -> $y）" -ForegroundColor Green
    }
    New-Item -ItemType File -Force -Path $marker | Out-Null
}

Set-Content -LiteralPath $cfg -Value $lines -Encoding UTF8

# --- 4. 折线图的自启与守护：不再注册计划任务（旧写法会因 Duration 越界失败），
#     改为 (a) 登录自启项；(b) 由插件在 TM 进程内每 10 秒检查一次窗口，没有就拉起。
#     插件拉起的子进程不挂在任何控制台下，关掉 CMD / PowerShell 不会把它带走。 ---
try {
    New-ItemProperty -Path 'HKCU:\SOFTWARE\Microsoft\Windows\CurrentVersion\Run' -Name 'TMGraph' `
        -Value "`"$graph`"" -PropertyType String -Force | Out-Null
} catch {
    Write-Host "写入自启项失败：$($_.Exception.Message)" -ForegroundColor Yellow
}

# --- 5. 以管理员权限重新启动 TrafficMonitor（走原来的自启计划任务，避免再弹 UAC） ---
$ok = $false
try {
    schtasks /Run /TN 'Autorun for w4263' | Out-Null
    Start-Sleep -Seconds 2
    if (Get-Process -Name TrafficMonitor -ErrorAction SilentlyContinue) { $ok = $true }
} catch { }

if (-not $ok) {
    try {
        Start-Process -FilePath $exe -Verb RunAs | Out-Null
        Start-Sleep -Seconds 2
        if (Get-Process -Name TrafficMonitor -ErrorAction SilentlyContinue) { $ok = $true }
    } catch { }
}

# --- 6. 等皮肤窗口出现，再确保折线图在跑（正常由插件拉起，这里只兜底一次） ---
if ($ok) {
    for ($i = 0; $i -lt 30; $i++) {
        $tm = Get-Process -Name TrafficMonitor -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($tm -and $tm.MainWindowHandle -ne 0) { break }
        Start-Sleep -Milliseconds 500
    }
    Start-Sleep -Seconds 2      # 留时间给插件加载 DLL 并自行拉起折线图
}

if ((Test-Path $graph) -and -not (Get-Process -Name TMGraph -ErrorAction SilentlyContinue)) {
    # 经 explorer 启动：不挂在当前控制台下，关掉本窗口也不会退
    try { Start-Process -FilePath 'explorer.exe' -ArgumentList "`"$graph`"" | Out-Null } catch { }
    Start-Sleep -Seconds 2
}

if ($ok) {
    Write-Host ''
    Write-Host "皮肤已切换：$skin（最右淡蓝块 = 延迟 ms，数字按 40/90 阈值着色）" -ForegroundColor Green
    if (Get-Process -Name TMGraph -ErrorAction SilentlyContinue) {
        Write-Host '延迟折线图已在跑：贴在皮肤左侧，关掉这个窗口也不会退' -ForegroundColor Green
    } else {
        Write-Host '折线图未启动，稍后可双击 TMGraph.exe' -ForegroundColor Yellow
    }
} else {
    Write-Host "TrafficMonitor 自动启动失败，请手动双击 $exe" -ForegroundColor Red
}
Write-Host ''
Read-Host '按回车退出'
