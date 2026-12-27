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
taskkill /IM vrmonitor.exe >nul 2>&1
set tries=30
:wait
tasklist | findstr /i "vrserver.exe vrmonitor.exe" >nul || goto start
set /a tries-=1
if %tries% leq 0 (
    echo SteamVR did not close. Close any VR game, then run this again.
    pause
    exit /b 1
)
ping -n 2 127.0.0.1 >nul
goto wait

:start
if not "%~1"=="" call %*
if errorlevel 1 (
    pause
    exit /b 1
)
echo Starting SteamVR...
start "" "%VR%\bin\win64\vrstartup.exe"
