@echo off
setlocal
set "SELF=%~f0"
set "DIR=%~dp0"

net session >nul 2>&1
if errorlevel 1 (
    powershell -NoProfile -Command "Start-Process -FilePath '%SELF%' -Verb RunAs"
    exit /b
)

echo [1/3] stop TMGraph
taskkill /F /IM TMGraph.exe >nul 2>&1
timeout /t 1 /nobreak >nul

echo [2/3] copy new build
if exist "%DIR%TMJitter-src\TMGraph.exe" copy /Y "%DIR%TMJitter-src\TMGraph.exe" "%DIR%TMGraph.exe" >nul

echo [3/3] start TMGraph
start "" "%DIR%TMGraph.exe"

echo Done. This window closes itself.
timeout /t 2 /nobreak >nul
exit /b 0
