# 只重启 TMGraph（不动 TrafficMonitor），用来换上刚编译好的叠加层
# 要点：Stop-Process 返回时进程映像未必已释放，必须等待退出后再复制；
#       复制后用哈希校验，校验不过就中止，绝不启动旧文件。
$ErrorActionPreference = 'Continue'
$dir = 'D:\TrafficMonitor_V1.86_x64\TrafficMonitor'
$log = Join-Path $dir 'restart-tmgraph.log'
function Say($m) { "$(Get-Date -Format 'HH:mm:ss')  $m" | Tee-Object -FilePath $log -Append }

Say '--- restart TMGraph begin ---'

Get-Process TMGraph -ErrorAction SilentlyContinue | ForEach-Object {
    Say "stop pid $($_.Id)"
    Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue
}

# 等进程真正退出（最多 5 秒），否则复制会遇到共享冲突
for ($i = 0; $i -lt 20; $i++) {
    if (-not (Get-Process TMGraph -ErrorAction SilentlyContinue)) { break }
    Start-Sleep -Milliseconds 250
}
Start-Sleep -Milliseconds 300

$src = Join-Path $dir 'TMJitter-src\TMGraph.exe'
$dst = Join-Path $dir 'TMGraph.exe'
if (-not (Test-Path $src)) {
    Say "source missing: $src"
    Say '--- aborted ---'
    exit 1
}

$ok = $false
for ($i = 1; $i -le 5; $i++) {
    try {
        Copy-Item $src $dst -Force -ErrorAction Stop
        if ((Get-FileHash $src).Hash -eq (Get-FileHash $dst).Hash) {
            $ok = $true
            Say "copied and verified -> $((Get-Item $dst).LastWriteTime) (try $i)"
            break
        }
        Say "copy hash mismatch (try $i)"
    } catch {
        Say "copy failed (try $i): $($_.Exception.Message)"
    }
    Start-Sleep -Milliseconds 800
}

if (-not $ok) {
    Say 'copy NOT verified - abort start, old exe untouched'
    Say '--- aborted ---'
    exit 2
}

Start-Process -FilePath $dst -WorkingDirectory $dir
Start-Sleep -Seconds 2
$p = Get-Process TMGraph -ErrorAction SilentlyContinue | Select-Object -First 1
if ($p) { Say "started pid $($p.Id) at $($p.StartTime)" } else { Say 'start failed' }

Say '--- done ---'
