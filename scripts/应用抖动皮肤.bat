@echo off
chcp 65001 >nul
title Apply Jitter Skin
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0apply-jitter-skin.ps1"
