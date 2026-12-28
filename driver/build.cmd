@echo off
rem Builds the battery driver into the SteamVR model folder. Needs Visual Studio C++ tools and OpenVR headers:
rem   build.cmd [folder with openvr_driver.h]
setlocal
set "OPENVR=%~1"
if "%OPENVR%"=="" set "OPENVR=F:\alvr-openxr-v20\openvr\headers"
for /f "usebackq delims=" %%P in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath`) do set "VS=%%P"
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set "OUT=%~dp0..\steamvr-driver\huaweivr_models\bin\win64"
if not exist "%OUT%" mkdir "%OUT%"
cl /nologo /O2 /EHsc /MT /W3 /std:c++17 /I "%OPENVR%" "%~dp0battery.cpp" /Fo"%TEMP%\battery.obj" /LD /Fe"%OUT%\driver_huaweivr_models.dll" /link /IMPLIB:"%TEMP%\battery.lib" ws2_32.lib
