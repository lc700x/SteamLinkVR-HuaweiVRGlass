# Steam Link VR for Huawei VR Glass

Makes Valve's Steam Link VR (2.0.24) run on the Huawei VR Glass with the 6DoF kit. Tested on one phone, the Huawei P40 Pro (ELS-AN00, Android 12 base).

The original app is repackaged with a replacement `libopenxr_loader.so`, which translates between Steam Link's OpenXR calls and Huawei's older OpenXR runtime. This is an unofficial project; see [Legal](#legal).

## What is here

- `shim.cpp`: the replacement library. It handles drawing, controllers, video, sound and network fixes.
- `AutoConnect.java`: tells the library when the connection page opens, and lets it press that page's button.
- `build.sh`: repackages and signs the app.

## Not included

Valve's and Huawei's files are not in this repository. The build needs your own copies:

- `../android-steamlinkvr-release.apk`: the original Steam Link VR 2.0.24
- an ALVR APK built for Huawei VR, for Huawei's Java classes (third argument of `build.sh`)
- `libopenxr_loader_hvr.so`, from the ALVR source tree set as `ALVR` in `build.sh`
- OpenXR headers, cgltf and the controller models, from the Monado tree set as `MONADO` in `build.sh`
- `icon/vr_icon.png`, `icon/vr_icon_background.png` and `icon/vr_icon_foreground.png`: 576x324 images for VR home

SteamVR shows Huawei's controller models only if a resource driver named `huaweivr_models` is registered on the PC. It is not included either.

## Build

On Windows, from Git Bash, with a JDK, Android build-tools 36.0.0, platform android-34 and NDK 27.0.12077973. Set `ALVR` and `MONADO` at the top of `build.sh` to your own folders first.

```sh
sh build.sh <APKEditor.jar> <work dir> <ALVR apk>
```

The result is `steamlinkvr-hvr.apk`, signed with your local Android debug key. Delete `<work dir>/base.apk` after changing the manifest edits or `AutoConnect.java`.

## Install

1. The phone needs Huawei's VR SDK service and VR home.
2. Uninstall the official Steam Link VR, because its signature differs.
3. Run `adb install -r steamlinkvr-hvr.apk`.
4. Start Steam Link from Huawei's VR home, with the phone unlocked.

## Known limits

- A hot phone causes lag.
- Vibration is limited to 10 commands a second per hand after a short burst. Without the limit, some games make both controllers disconnect.
- The connection uses IPv4 only.

## Legal

This section is a plain-language notice, not legal advice.

### Independence and interests

This is an independent, unofficial project. It is not affiliated with, endorsed by or sponsored by Valve, Huawei, the Khronos Group or the ALVR and Monado projects. Please don't ask them for support with it.

### Trademarks

Steam, Steam Link, SteamVR and Valve are trademarks of Valve Corporation. Huawei and HUAWEI VR Glass are trademarks of Huawei Technologies Co., Ltd. OpenXR is a trademark of the Khronos Group. All names are used only to say what this project works with.

### Third-party software

- The source here does not include Valve's or Huawei's files. You must obtain your own copies lawfully.
- An APK built with `build.sh` contains Valve's and Huawei's software. Their rights and licence terms still apply to it. Do not share or sell such an APK without their permission.
- OpenXR headers, cgltf, ALVR and Monado are covered by their own licences. Keep their notices if you distribute anything that contains them.

### Permitted use

- The purpose is interoperability: using Steam Link with a headset it does not support, with hardware and accounts you are entitled to use.
- Do not use it to bypass payment, copy protection, account limits or anti-cheat systems.
- Repackaging an app may be restricted by its licence terms or by the law where you live. Checking that is your responsibility.

### Licence for this code

No open-source licence has been chosen yet. Until a `LICENSE` file is added, all rights to the original code in this repository are reserved.

### No warranty

The software is provided "as is", without warranty of any kind. To the extent the law allows, the author is not liable for any damage or loss from using it, including damage to devices, loss of data or account restrictions.

### Health and safety

Follow the safety instructions of the headset and phone. Stop if you feel unwell, keep the play area clear, and let the phone cool down if it gets hot.

### Rights holders

If you own rights in something here and have a concern, please open an issue in this repository.
