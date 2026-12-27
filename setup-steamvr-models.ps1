# Adds the Huawei controller models used by Steam Link VR to SteamVR on this PC. Close SteamVR first.
#   powershell -ExecutionPolicy Bypass -File setup-steamvr-models.ps1 [-Models <folder>] [-Remove]
param([string]$Models = "$PSScriptRoot\steamvr-driver\huaweivr_models", [switch]$Remove)
$ErrorActionPreference = 'Stop'
$target = "$env:LOCALAPPDATA\SteamLinkVR-HuaweiVRGlass\huaweivr_models"

$list = if ($env:VR_PATHREG_OVERRIDE) { $env:VR_PATHREG_OVERRIDE } else { "$env:LOCALAPPDATA\openvr\openvrpaths.vrpath" }
if (-not (Test-Path $list)) { throw 'SteamVR was not found. Install it and start it once, then run this again.' }
$tool = "$((Get-Content $list -Raw | ConvertFrom-Json).runtime[0])\bin\win64\vrpathreg.exe"
if (-not (Test-Path $tool)) { throw "SteamVR's vrpathreg.exe was not found: $tool" }
if (Get-Process vrserver -ErrorAction SilentlyContinue) { throw 'SteamVR is running. Close it, then run this again.' }

function Get-Driver([string]$name) {  # folders of the registered drivers with this name
    foreach ($dir in (Get-Content $list -Raw | ConvertFrom-Json).external_drivers) {
        $manifest = Join-Path $dir 'driver.vrdrivermanifest'
        if ((Test-Path $manifest) -and (Get-Content $manifest -Raw | ConvertFrom-Json).name -eq $name) { $dir }
    }
}

if (-not $Remove) {
    if (-not (Test-Path "$Models\driver.vrdrivermanifest")) { throw "The model folder was not found: $Models" }
    if ((Resolve-Path $Models).Path -ne $target) {
        New-Item -ItemType Directory -Force $target | Out-Null
        Copy-Item "$Models\*" $target -Recurse -Force
    }
}
foreach ($dir in @(Get-Driver 'huaweivr_models')) { & $tool removedriver $dir | Out-Null }
if ($Remove) {
    if (Test-Path $target) { Remove-Item $target -Recurse -Force }
    'Removed. Restart SteamVR.'
    return
}
& $tool adddriver $target | Out-Null
if (@(Get-Driver 'huaweivr_models').Count -ne 1) { throw 'SteamVR did not accept the model folder.' }
"Models added: $target"
Get-ChildItem "$target\resources\rendermodels" -Directory | ForEach-Object { "  $($_.Name)" }
if (-not (Get-Driver 'huaweiVR')) {
    'The 6DoF controllers also need HUAWEI VR Glass 6DoF Driver from Steam (free): steam://install/1810290'
}
'Start SteamVR to use them.'
