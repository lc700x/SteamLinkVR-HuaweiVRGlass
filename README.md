# Steam Link VR for Huawei VR Glass

Makes Valve's Steam Link VR (2.0.24) run on the Huawei VR Glass, with the 6DoF kit, or without it using the CF20 controller or the phone. Tested on one phone, the Huawei P40 Pro (ELS-AN00, Android 12 base).

The original app is repackaged with a replacement `libopenxr_loader.so`, which translates between Steam Link's OpenXR calls and Huawei's older OpenXR runtime. This is an unofficial project; see [Legal](#legal).

## What is here

- `shim.cpp`: the replacement library. It handles drawing, controllers, video, sound and network fixes.
- `AutoConnect.java`: tells the library when the connection page opens, and lets it press that page's button.
- `TouchTap.java`: in phone control, counts the fingers on the phone's screen and notices a swipe to the left.
- `build.sh`: repackages and signs the app.
- `setup-steamvr-models.cmd`, `setup-steamvr-models.ps1`: add the controller models to SteamVR on the PC.
- `restart-steamvr.cmd`: restarts SteamVR.

## Not included

Valve's and Huawei's files are not in this repository. The build needs your own copies:

- `../android-steamlinkvr-release.apk`: the original Steam Link VR 2.0.24
- `alvr_client_openxr.apk` from the [lc700x/ALVR-OpenXR releases](https://github.com/lc700x/ALVR-OpenXR/releases), for Huawei's Java classes (third argument of `build.sh`)
- `libopenxr_loader_hvr.so`, Huawei's OpenXR loader: take `lib/arm64-v8a/libopenxr_loader_hvr.so` out of that APK and put it in `deps/android_openxr/arm64-v8a/` under the folder set as `ALVR` in `build.sh`
- OpenXR headers, cgltf and the controller models, from the Monado tree set as `MONADO` in `build.sh`
- the CF20 and phone models in `steamvr-driver/huaweivr_models`, which the SteamVR setup archive of a release contains
- `icon/vr_icon.png`, `icon/vr_icon_background.png` and `icon/vr_icon_foreground.png`: 576x324 images for VR home

SteamVR shows the 6DoF controllers' models only if Huawei's [6DoF driver](https://store.steampowered.com/app/1810290) is installed on the PC. It is not included either.

## Build

On Windows, from Git Bash, with a JDK, Android build-tools 36.0.0, platform android-34 and NDK 27.0.12077973. Set `ALVR` and `MONADO` at the top of `build.sh` to your own folders first.

```sh
sh build.sh <APKEditor.jar> <work dir> <ALVR apk>
```

The result is `steamlinkvr-hvr.apk`, signed with your local Android debug key. Delete `<work dir>/base.apk` after changing the manifest edits, `AutoConnect.java` or `TouchTap.java`.

## Install

1. The phone needs Huawei's VR SDK service and VR home.
2. Uninstall the official Steam Link VR, because its signature differs.
3. Run `adb install -r steamlinkvr-hvr.apk`.
4. Start Steam Link from Huawei's VR home, with the phone unlocked.

## Add the controller models to SteamVR

[中文说明](#在-steamvr-中添加手柄模型)

Needed for the CF20 and phone models. Tracking and buttons work without it.

1. Download the SteamVR setup archive from the release and unpack it on the PC.
2. Double-click `setup-steamvr-models.cmd`. It closes SteamVR, copies the models to `%LOCALAPPDATA%\SteamLinkVR-HuaweiVRGlass`, registers them and starts SteamVR again. Close any VR game first.
3. For the 6DoF controllers, also install [HUAWEI VR Glass 6DoF Driver](https://store.steampowered.com/app/1810290) from the Steam store (free).

To remove the models, run `setup-steamvr-models.cmd -Remove`.

## Without the 6DoF kit: CF20 controller or phone

[中文说明](#不用-6dof-套件cf20-手柄或手机)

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

SteamVR keeps the controller model it saw first. After switching between the CF20 and the phone, close Steam Link on the glasses, run `restart-steamvr.cmd` on the PC, then open Steam Link again.

## Connect a new Steam computer

[中文指南](#连接新的-steam-电脑)

Pair each computer once. After that, Steam Link connects from the glasses by itself.

### Before you start

- On the computer, start Steam, sign in and install SteamVR.
- Optional: install [HUAWEI VR Glass 6DoF Driver](https://store.steampowered.com/app/1810290) from the Steam store, then restart SteamVR. It gives SteamVR the 3D models of Huawei's controllers. Tracking does not need it, because the phone does the tracking.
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

## 连接新的 Steam 电脑

[English guide](#connect-a-new-steam-computer)

每台电脑只需配对一次，之后在眼镜里打开 Steam Link 就会自动连接。

### 准备工作

- 在电脑上启动 Steam 并登录，安装好 SteamVR。
- 可选：在 Steam 商店安装 [HUAWEI VR Glass 6DoF Driver](https://store.steampowered.com/app/1810290)，然后重启 SteamVR，这样 SteamVR 里才能显示华为手柄的 3D 模型。定位由手机完成，不依赖这个驱动。
- 手机和电脑连接到同一个网络，建议使用 5 GHz Wi-Fi。
- **第一次连接需要在页面上点按，而眼镜里的这个页面不显示手柄光标。** 请任选一种方式：
  - **不连接眼镜：** 拔下眼镜，从手机桌面打开 Steam Link。
  - **连接眼镜：** 使用华为的 **VR 手机投屏** 应用，在 VR 里操作手机。

截图中的电脑名称和配对码均为示例。

### 配对电脑

1. 打开 Steam Link。如果出现欢迎页面，点按**入门指南**。

   <img src="docs/images/1-welcome.png" width="480" alt="欢迎页面和“入门指南”按钮">

2. 如果出现“计算机选择”页面，点按**其他计算机**，再点按**开始配对**。

   <img src="docs/images/2-other-computer.png" width="480" alt="选中“其他计算机”，下方是“开始配对”按钮">

3. Steam Link 会显示四位配对码。在电脑上打开 **Steam > 设置 > 远程畅玩**，点击**配对 Steam 流式设备**，输入该配对码。

   <img src="docs/images/3-pairing-code.png" width="480" alt="显示四位配对码的页面">

4. 选中新电脑和头显图标，点按**连接**。

   <img src="docs/images/4-connect.png" width="480" alt="选中新电脑和头显图标，下方是“连接”按钮">

### 开始使用

1. 连接眼镜，解锁手机，从华为 VR 主页启动 Steam Link。
2. 稍等约 4 秒，Steam Link 会自动为选中的电脑点按**连接**。

   <img src="docs/images/5-connecting.png" width="480" alt="正在连接页面">

要换一台电脑，请按第一次的方式在手机上选择。

### 连接失败时

<img src="docs/images/6-failed.png" width="480" alt="“连接失败”页面，提示无法启动 SteamVR">

- 图中的提示表示 SteamVR 无法启动。请在电脑上手动启动 SteamVR，然后重试。
- 如果找不到电脑，请确认 Steam 正在运行，并且两台设备在同一个网络。
- 请保持手机解锁。锁屏时连接页面会暂停。

## 在 SteamVR 中添加手柄模型

[English](#add-the-controller-models-to-steamvr)

CF20 和手机的模型需要这一步；不安装也能定位和使用按键。

1. 从 Release 下载 SteamVR 安装包，在电脑上解压。
2. 双击 `setup-steamvr-models.cmd`。它会关闭 SteamVR，把模型复制到 `%LOCALAPPDATA%\SteamLinkVR-HuaweiVRGlass` 并注册，然后重新启动 SteamVR。请先退出 VR 游戏。
3. 6DoF 手柄还需在 Steam 商店安装免费的 [HUAWEI VR Glass 6DoF Driver](https://store.steampowered.com/app/1810290)。

如需移除模型，运行 `setup-steamvr-models.cmd -Remove`。

## 不用 6DoF 套件：CF20 手柄或手机

[English](#without-the-6dof-kit-cf20-controller-or-phone)

应用使用华为 VR 服务当前使用的手柄，在 SteamVR 中显示为右手柄。

| CF20 | SteamVR 中 |
|---|---|
| 扳机 | 扳机 |
| 触摸板滑动 | 摇杆 |
| 按下触摸板中间 | 扳机和摇杆按下 |
| 按下触摸板边缘 | A 和摇杆按下 |
| 短按返回键 | B |
| 长按返回键 | SteamVR 菜单 |

使用手机时，请打开华为的手机操控模式：

| 手机屏幕 | SteamVR 中 |
|---|---|
| 单指点按 | 扳机（桌面上为左键） |
| 双指点按 | 摇杆按下（桌面上为右键） |
| 滑动 | 摇杆 |
| 向左滑动并按住 | SteamVR 菜单 |

两种模型在 SteamVR 中都显示电量：CF20 手柄的电量，手机操控时为手机电量。

SteamVR 会保留它最先识别到的手柄模型。在 CF20 和手机之间切换后，请先在眼镜里关闭 Steam Link，在电脑上运行 `restart-steamvr.cmd`，再重新打开 Steam Link。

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

The original code and README text in this repository are under the [MIT licence](LICENSE), copyright (c) 2026 lc700x. It covers only `shim.cpp`, `AutoConnect.java`, `TouchTap.java`, `build.sh`, `setup-steamvr-models.cmd`, `setup-steamvr-models.ps1`, `restart-steamvr.cmd`, `.gitignore` and the text of this README.

It does not cover the screenshots in `docs/images`, or any software of Valve, Huawei or other third parties. A built or released APK contains such software, so the MIT licence does not give you permission to share that APK.

### No warranty

The software is provided "as is", without warranty of any kind. To the extent the law allows, the author is not liable for any damage or loss from using it, including damage to devices, loss of data or account restrictions.

### Health and safety

Follow the safety instructions of the headset and phone. Stop if you feel unwell, keep the play area clear, and let the phone cool down if it gets hot.

### Rights holders

If you own rights in something here and have a concern, please open an issue in this repository.
