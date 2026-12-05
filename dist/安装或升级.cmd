@echo off
title FanPilot - Install / Upgrade
cd /d "%~dp0"
echo.
echo   FanPilot: requesting administrator rights...
echo   (please click "Yes" on the UAC prompt)
echo.
powershell -NoProfile -ExecutionPolicy Bypass -Command "$ErrorActionPreference='Stop'; try { Start-Process powershell -Verb RunAs -ArgumentList '-NoProfile','-ExecutionPolicy','Bypass','-File','\"%~dp0tools\setup.ps1\"' } catch { Write-Host ''; Write-Host 'Cancelled - administrator rights are required.' -ForegroundColor Yellow; Write-Host ''; pause }"
exit /b