# build.ps1 - build all binaries into bin\ (ASCII only: safe for Windows PowerShell 5.1)
# Usage: powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1
# Requires zig. Either install it via `pip install ziglang`, put zig.exe on PATH,
# or set the ZIG environment variable to the full path of zig.exe.
$ErrorActionPreference = 'Stop'

$root = $PSScriptRoot
$src  = Join-Path $root 'src'
$out  = Join-Path $root 'bin'
New-Item -ItemType Directory -Force -Path $out | Out-Null

function Find-Zig {
    if ($env:ZIG -and (Test-Path $env:ZIG)) { return $env:ZIG }

    $cmd = Get-Command zig -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }

    # pip-installed ziglang package: ask every python we can reach
    foreach ($py in @('python', 'python3', 'py')) {
        $exe = (Get-Command $py -ErrorAction SilentlyContinue)
        if (-not $exe) { continue }
        try {
            $p = & $exe.Source -c "import ziglang,os;print(os.path.join(os.path.dirname(ziglang.__file__),'zig.exe'))" 2>$null
            if ($LASTEXITCODE -eq 0 -and $p -and (Test-Path $p.Trim())) { return $p.Trim() }
        } catch { }
    }

    # common install locations
    $patterns = @(
        "$env:LOCALAPPDATA\Programs\Python\Python*\Lib\site-packages\ziglang\zig.exe",
        "$env:ProgramFiles\Python*\Lib\site-packages\ziglang\zig.exe",
        "$env:APPDATA\Python\Python*\site-packages\ziglang\zig.exe",
        "$env:USERPROFILE\scoop\apps\zig\current\zig.exe",
        "C:\zig\zig.exe"
    )
    foreach ($pat in $patterns) {
        $hit = Get-Item $pat -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($hit) { return $hit.FullName }
    }
    return $null
}

$zig = Find-Zig
if (-not $zig) {
    Write-Host 'zig not found. Install it with:  pip install ziglang' -ForegroundColor Red
    Write-Host 'or set ZIG=C:\path\to\zig.exe and run this script again.' -ForegroundColor Red
    exit 1
}

# python: 需要能真正执行的解释器（Windows 自带的 Store 别名 python.exe 是空壳，要跳过）
function Find-Python {
    if ($env:PYTHON -and (Test-Path $env:PYTHON)) { return $env:PYTHON }
    foreach ($name in @('python', 'python3', 'py')) {
        $c = Get-Command $name -ErrorAction SilentlyContinue
        if (-not $c) { continue }
        if ($c.Source -like '*WindowsApps*') { continue }
        try {
            $out = & $c.Source -c "print('ok')" 2>$null
            if ($LASTEXITCODE -eq 0 -and "$out".Trim() -eq 'ok') { return $c.Source }
        } catch { }
    }
    # ziglang 装在哪，就找同目录层级的 python
    $guess = @(
        "$env:LOCALAPPDATA\Programs\Python\Python*\python.exe",
        "$env:ProgramFiles\Python*\python.exe",
        "C:\Python*\python.exe"
    )
    foreach ($g in $guess) {
        $hit = Get-Item $g -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($hit) { return $hit.FullName }
    }
    return $null
}
$python = Find-Python

$tgt = @('-target', 'x86_64-windows-gnu')
Write-Host "zig : $zig"
Write-Host "src : $src"
Write-Host "out : $out"
Write-Host ''

# 1) overlay window for the latency graph (no console)
Write-Host '[1/3] TMGraph.exe'
& $zig c++ @tgt -O2 '-Wl,--subsystem,windows' -o "$out\TMGraph.exe" "$src\TMGraph.cpp" -lws2_32 -luser32 -lgdi32
if ($LASTEXITCODE -ne 0) { throw 'TMGraph build failed' }

# 2) TrafficMonitor plugin DLL (links system DLLs only, no libstdc++/libgcc)
Write-Host '[2/3] TMJitter.dll'
& $zig c++ @tgt -shared -O2 -fno-exceptions -fno-rtti -o "$out\TMJitter.dll" "$src\TMJitter.cpp" -lws2_32 -luser32
if ($LASTEXITCODE -ne 0) { throw 'TMJitter build failed' }

# 3) offline self-test (loads the DLL, prints every display item value)
Write-Host '[3/4] TMTest.exe'
& $zig c++ @tgt -O2 -municode -o "$out\TMTest.exe" "$src\TMTest.cpp" -luser32
if ($LASTEXITCODE -ne 0) { throw 'TMTest build failed' }

# 4) one-click setup (payload embedded, no sidecar files needed)
Write-Host '[4/4] TMJitterSetup.exe'
if (-not $python) { throw 'python not found: need it to embed the payload (set PYTHON=...)' }
& $python (Join-Path $root 'scripts\gen-payload.py') $root
if ($LASTEXITCODE -ne 0) { throw 'payload generation failed' }
$res = Join-Path $root 'build\TMSetup.res'
& $zig rc /fo $res (Join-Path $src 'TMSetup.rc')
if ($LASTEXITCODE -ne 0) { throw 'resource (manifest) build failed' }

& $zig c++ @tgt -O2 '-Wl,--subsystem,windows' -o "$out\TMJitterSetup.exe" `
    "-I$src" (Join-Path $root 'build\payload.cpp') "$src\TMSetup.cpp" $res `
    -luser32 -lgdi32 -lshell32 -ladvapi32 -lole32
if ($LASTEXITCODE -ne 0) { throw 'TMJitterSetup build failed' }

Write-Host ''
Get-ChildItem $out -Include *.exe, *.dll -Recurse -ErrorAction SilentlyContinue |
    ForEach-Object { '{0,-16} {1,9:N0} B  {2}' -f $_.Name, $_.Length, $_.LastWriteTime.ToString('yyyy-MM-dd HH:mm:ss') }
Write-Host ''
Write-Host 'build ok' -ForegroundColor Green
