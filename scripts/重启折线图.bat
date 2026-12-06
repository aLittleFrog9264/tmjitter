@echo off
rem Restart TMGraph with the freshly built exe (TMJitter-src\TMGraph.exe -> TMGraph.exe).
rem ASCII only on purpose: this file may be saved as UTF-8 or GBK, and any
rem non-ASCII byte would be mis-decoded by cmd.exe.
setlocal EnableExtensions
set "SELF=%~f0"
set "DIR=%~dp0"
set "SRC=%DIR%TMJitter-src\TMGraph.exe"
set "DST=%DIR%TMGraph.exe"

net session >nul 2>&1
if errorlevel 1 (
    powershell -NoProfile -Command "Start-Process -FilePath '%SELF%' -Verb RunAs"
    exit /b
)

echo [1/4] stop TMGraph
taskkill /F /IM TMGraph.exe >nul 2>&1
set /a waited=0
:waitloop
tasklist /FI "IMAGENAME eq TMGraph.exe" 2>nul | find /I "TMGraph.exe" >nul
if errorlevel 1 goto :stopped
set /a waited+=1
if %waited% GEQ 10 goto :stopped
timeout /t 1 /nobreak >nul
goto :waitloop
:stopped
echo       process gone after %waited%s

echo [2/4] copy new build
if not exist "%SRC%" goto :nosrc
set /a tries=0
:copyretry
set /a tries+=1
copy /Y "%SRC%" "%DST%" >nul 2>&1
fc /b "%SRC%" "%DST%" >nul 2>&1
if not errorlevel 1 goto :copied
if %tries% GEQ 5 goto :copyfail
timeout /t 1 /nobreak >nul
goto :copyretry
:copied
echo       copied and verified (try %tries%)

echo [3/4] start TMGraph
start "" "%DST%"

echo [4/4] done
timeout /t 2 /nobreak >nul
exit /b 0

:nosrc
echo [ERROR] source not found:
echo         %SRC%
timeout /t 10 /nobreak >nul
exit /b 1

:copyfail
echo [ERROR] copy failed after %tries% tries - the exe is probably still locked.
echo         Stop TMGraph manually, then run this script again.
timeout /t 10 /nobreak >nul
exit /b 2
