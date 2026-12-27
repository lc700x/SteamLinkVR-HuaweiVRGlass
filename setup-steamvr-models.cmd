@echo off
rem One-click setup: adds the controller models to SteamVR, restarting it around the change.
rem Run with -Remove to take them out again.
call "%~dp0restart-steamvr.cmd" powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0setup-steamvr-models.ps1" %*
pause
