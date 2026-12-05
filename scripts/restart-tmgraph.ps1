# 只重启 TMGraph（不动 TrafficMonitor），用来换上刚编译好的叠加层
$ErrorActionPreference = 'Continue'
$dir = 'D:\TrafficMonitor_V1.86_x64\TrafficMonitor'
$log = Join-Path $dir 'restart-tmgraph.log'
function Say($m) { "$(Get-Date -Format 'HH:mm:ss')  $m" | Tee-Object -FilePath $log -Append }

Say '--- restart TMGraph begin ---'

Get-Process TMGraph -ErrorAction SilentlyContinue | ForEach-Object {
    Say "stop pid $($_.Id)"
    Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue
}
Start-Sleep -Milliseconds 600

$src = Join-Path $dir 'TMJitter-src\TMGraph.exe'
$dst = Join-Path $dir 'TMGraph.exe'
if (Test-Path $src) {
    try {
        Copy-Item $src $dst -Force -ErrorAction Stop
        Say "copied exe -> $((Get-Item $dst).LastWriteTime)"
    } catch { Say "copy failed: $($_.Exception.Message)" }
}

Start-Process -FilePath $dst -WorkingDirectory $dir
Start-Sleep -Seconds 2
$p = Get-Process TMGraph -ErrorAction SilentlyContinue | Select-Object -First 1
if ($p) { Say "started pid $($p.Id) at $($p.StartTime)" } else { Say 'start failed' }

Say '--- done ---'
