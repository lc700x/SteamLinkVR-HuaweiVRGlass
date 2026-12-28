# Steam Link VR for Huawei VR Glass

English | [简体中文](README.zh-CN.md)

[![Latest release](https://img.shields.io/github/v/release/lc700x/SteamLinkVR-HuaweiVRGlass?label=release)](https://github.com/lc700x/SteamLinkVR-HuaweiVRGlass/releases/latest)
[![Downloads](https://badgen.net/github/assets-dl/lc700x/SteamLinkVR-HuaweiVRGlass?label=downloads)](https://github.com/lc700x/SteamLinkVR-HuaweiVRGlass/releases)
[![License](https://img.shields.io/badge/license-MIT-blue)](LICENSE)
![Platform](https://img.shields.io/badge/platform-Android-3DDC84)

Makes Valve's Steam Link VR (2.0.24) run on the Huawei VR Glass, with the 6DoF kit, or without it using the CF20 controller or the phone. Tested on one phone, the Huawei P40 Pro (ELS-AN00, Android 12 base).

The original app is repackaged with a replacement `libopenxr_loader.so`, which translates between Steam Link's OpenXR calls and Huawei's older OpenXR runtime. This is an unofficial project; see [Legal](#legal).

## What is here

- `shim.cpp`: the replacement library. It handles drawing, controllers, video, sound and network fixes.
- `AutoConnect.java`: tells the library when the connection page opens, and lets it press that page's button.
- `TouchTap.java`: in phone control, counts the fingers on the phone's screen and notices a swipe to the left.
- `build.sh`: repackages and signs the app.
- `setup-steamvr-models.cmd`, `setup-steamvr-models.ps1`: add the controller models to SteamVR on the PC.
- `restart-steamvr.cmd`: restarts SteamVR.
- `driver/battery.cpp`: a small SteamVR driver that puts the controllers' battery in SteamVR's status bar and switches the controller model to the one in use. `driver\build.cmd` builds it with Visual Studio's C++ tools and the OpenVR headers into the model folder.

## Not included

Valve's and Huawei's files are not in this repository. The build needs your own copies:

- `../android-steamlinkvr-release.apk`: the original Steam Link VR 2.0.24
- `alvr_client_openxr.apk` from the [lc700x/ALVR-OpenXR releases](https://github.com/lc700x/ALVR-OpenXR/releases), for Huawei's Java classes (third argument of `build.sh`)
- `libopenxr_loader_hvr.so`, Huawei's OpenXR loader: take `lib/arm64-v8a/libopenxr_loader_hvr.so` out of that APK and put it in `deps/android_openxr/arm64-v8a/` under the folder set as `ALVR` in `build.sh`
- OpenXR headers, cgltf and the controller models, from the Monado tree set as `MONADO` in `build.sh`
- the controller models in `steamvr-driver/huaweivr_models`, which the SteamVR setup archive of a release contains
- `icon/vr_icon.png`, `icon/vr_icon_background.png` and `icon/vr_icon_foreground.png`: 576x324 images for VR home

## Build

On Windows, from Git Bash, with a JDK, Android build-tools 36.0.0, platform android-34 and NDK 27.0.12077973. Set `ALVR` and `MONADO` at the top of `build.sh` to your own folders first.

```sh
sh build.sh <APKEditor.jar> <work dir> <ALVR apk>
```

The result is `steamlinkvr-hvr.apk`, signed with your local Android debug key. Delete `<work dir>/base.apk` after changing the manifest edits, `AutoConnect.java` or `TouchTap.java`.

## Install

1. The phone needs Huawei's VR SDK service and VR home.
2. Uninstall the official Steam Link VR, because its signature differs.
3. Download the APK from the [latest release](https://github.com/lc700x/SteamLinkVR-HuaweiVRGlass/releases/latest) and run `adb install -r <downloaded file>.apk`. If you built it yourself, install `steamlinkvr-hvr.apk`.
4. Start Steam Link from Huawei's VR home, with the phone unlocked.

## Add the controller models to SteamVR

Needed to see the controllers' models, 6DoF, CF20 and phone, and their battery in SteamVR's status bar. Tracking and buttons work without it.

Take the setup archive from the same release as the app, and run it again after updating: the laser of the CF20 and the phone lines up only when both match.

The phone broadcasts the battery levels and which controller is in use on your network (UDP port 47801), because Steam Link does not pass them on. In phone control the level is the phone's. They appear beside the clock as two battery symbols, left hand and right hand. Steam's bar hides them while the headset reports its own battery (and cannot show that one on a PC without a battery), so the driver switches the headset's report off.

The volume in SteamVR is the headset's media volume, as on Quest, not the PC's.

1. Download the SteamVR setup archive from the [latest release](https://github.com/lc700x/SteamLinkVR-HuaweiVRGlass/releases/latest) and unpack it on the PC.
2. Double-click `setup-steamvr-models.cmd`. It closes SteamVR, copies the models to `%LOCALAPPDATA%\SteamLinkVR-HuaweiVRGlass`, registers them and starts SteamVR again. Close any VR game, and Steam Link on the glasses, first.

To remove the models, run `setup-steamvr-models.cmd -Remove`.

## Without the 6DoF kit: CF20 controller or phone

The app uses whichever controller Huawei's VR service is using. SteamVR shows it as the right controller.

| CF20 | In SteamVR |
|---|---|
| Trigger | Trigger |
| Touchpad slide | Thumbstick |
| Touchpad click, centre | Trigger and thumbstick click |
| Touchpad click, edge | A and thumbstick click |
| Back, short press | B |
| Back, held | SteamVR menu |

For the phone, turn on Huawei's phone control mode (手机操控模式):

| Phone screen | In SteamVR |
|---|---|
| Tap | Trigger (left click on the desktop) |
| Two-finger tap | Thumbstick click (right click on the desktop) |
| Slide | Thumbstick |
| Swipe left and hold | SteamVR menu |

Both models show a battery gauge in SteamVR: the CF20's battery, or the phone's in phone control.

With [the models added to SteamVR](#add-the-controller-models-to-steamvr), the model follows the controller in use without restarting SteamVR. After attaching or removing the 6DoF kit, close Steam Link and open it again.

## Connect a new Steam computer

Pair each computer once. After that, Steam Link connects from the glasses by itself.

### Before you start

- On the computer, start Steam, sign in and install SteamVR.
- Put the phone and the computer on the same network. 5 GHz Wi-Fi is best.
- **The first time, you need to touch the page, and no controller pointer appears on it in the glasses.** Use one of these:
  - **Without the glasses:** unplug them, then open Steam Link from the phone's home screen.
  - **With the glasses:** use Huawei's **VR 手机投屏** (VR Screen Mirroring) app to operate the phone from inside VR.

The screenshots are from a phone set to Chinese. The computer name and code in them are examples.

### Pair the computer

1. Open Steam Link. If the welcome page appears, tap **Get Started** (入门指南).

   <img src="docs/images/1-welcome.png" width="480" alt="Welcome page with the Get Started button">

2. If the computer selection page appears, tap **Other Computer** (其他计算机), then **Start Pairing** (开始配对).

   <img src="docs/images/2-other-computer.png" width="480" alt="Computer selection page with Other Computer selected and the Start Pairing button">

3. Steam Link shows a four-digit code. On the computer, open **Steam > Settings > Remote Play**, click **Pair Steam Link** and enter that code.

   <img src="docs/images/3-pairing-code.png" width="480" alt="Pairing page showing a four-digit code">

4. Select the new computer and the headset icon, then tap **Connect** (连接).

   <img src="docs/images/4-connect.png" width="480" alt="Computer selection page with the new computer, the headset icon and the Connect button">

### Play

1. Connect the glasses, unlock the phone and start Steam Link from Huawei's VR home.
2. Wait. After about 4 seconds, Steam Link presses **Connect** by itself for the selected computer.

   <img src="docs/images/5-connecting.png" width="480" alt="Connecting page">

To use a different computer, select it on the phone the same way as the first time.

### If the connection fails

<img src="docs/images/6-failed.png" width="480" alt="Connection Failed page saying SteamVR could not be started">

- This message says SteamVR could not be started. Start SteamVR on the computer, then try again.
- If the computer is not listed, check that Steam is running and that both devices are on the same network.
- Keep the phone unlocked. The connection page pauses behind the lock screen.

## Known limits

- A hot phone causes lag.
- The CF20 and the phone report rotation only; their position is estimated from an arm model. The CF20 has no vibration.
- Vibration is limited to 10 commands a second per hand after a short burst. Without the limit, some games make both controllers disconnect.
- The connection uses IPv4 only.

## Legal

This section is a plain-language notice, not legal advice.

### Independence and interests

This is an independent, unofficial project. It is not affiliated with, endorsed by or sponsored by Valve, Huawei, the Khronos Group or the ALVR and Monado projects. Please don't ask them for support with it.

### Trademarks

Steam, Steam Link, SteamVR and Valve are trademarks of Valve Corporation. Huawei and HUAWEI VR Glass are trademarks of Huawei Technologies Co., Ltd. OpenXR is a trademark of the Khronos Group. All names are used only to say what this project works with.

### Third-party software

- The source here does not include Valve's or Huawei's files. The screenshots in `docs/images` show Valve's Steam Link interface, which belongs to Valve, and are used only to explain the steps. You must obtain your own copies lawfully.
- An APK built with `build.sh` contains Valve's and Huawei's software. Their rights and licence terms still apply to it. Do not share or sell such an APK without their permission.
- OpenXR headers, cgltf, ALVR and Monado are covered by their own licences. Keep their notices if you distribute anything that contains them.

### Permitted use

- The purpose is interoperability: using Steam Link with a headset it does not support, with hardware and accounts you are entitled to use.
- Do not use it to bypass payment, copy protection, account limits or anti-cheat systems.
- Repackaging an app may be restricted by its licence terms or by the law where you live. Checking that is your responsibility.

### Licence for this code

The original code and README text in this repository are under the [MIT licence](LICENSE), copyright (c) 2026 lc700x. It covers only `shim.cpp`, `AutoConnect.java`, `TouchTap.java`, `build.sh`, `setup-steamvr-models.cmd`, `setup-steamvr-models.ps1`, `restart-steamvr.cmd`, `driver/`, `.gitignore` and the text of `README.md` and `README.zh-CN.md`.

It does not cover the screenshots in `docs/images`, or any software of Valve, Huawei or other third parties. A built or released APK contains such software, so the MIT licence does not give you permission to share that APK.

### No warranty

The software is provided "as is", without warranty of any kind. To the extent the law allows, the author is not liable for any damage or loss from using it, including damage to devices, loss of data or account restrictions.

### Health and safety

Follow the safety instructions of the headset and phone. Stop if you feel unwell, keep the play area clear, and let the phone cool down if it gets hot.

### Rights holders

If you own rights in something here and have a concern, please open an issue in this repository.
