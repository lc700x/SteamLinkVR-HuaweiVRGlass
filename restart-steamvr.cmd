@echo off
rem Restarts SteamVR. Run it after switching between the CF20 and the phone: SteamVR keeps the
rem controller model it saw first. Close Steam Link on the glasses before switching.
rem A command given as arguments is run while SteamVR is closed (setup-steamvr-models.cmd uses this).
setlocal
for /f "usebackq delims=" %%P in (`powershell -NoProfile -Command "(Get-Content \"$env:LOCALAPPDATA\openvr\openvrpaths.vrpath\" -Raw | ConvertFrom-Json).runtime[0]"`) do set "VR=%%P"
if not exist "%VR%\bin\win64\vrstartup.exe" (
    echo SteamVR was not found. Start it once, then run this again.
    pause
    exit /b 1
)

echo Closing SteamVR...
rem Asks SteamVR's window to close and gives it 30 seconds. It is never killed: that can turn its add-ons off.
powershell -NoProfile -Command "Get-Process vrmonitor -ErrorAction SilentlyContinue | ForEach-Object { $null = $_.CloseMainWindow() }; for ($i = 0; $i -lt 30 -and (Get-Process vrserver, vrmonitor -ErrorAction SilentlyContinue); $i++) { Start-Sleep 1 }; exit [int][bool](Get-Process vrserver, vrmonitor -ErrorAction SilentlyContinue)"
if errorlevel 1 (
    echo SteamVR did not close, or started again. Close Steam Link on the glasses, then run this again.
    pause
    exit /b 1
)

:start
if not "%~1"=="" call %*
if errorlevel 1 (
    pause
    exit /b 1
)
echo Starting SteamVR...
start "" "%VR%\bin\win64\vrstartup.exe"
