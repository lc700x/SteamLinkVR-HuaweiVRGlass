# Steam Link VR 华为 VR Glass 版

[English](README.md) | 简体中文

[![最新版本](https://img.shields.io/github/v/release/lc700x/SteamLinkVR-HuaweiVRGlass?label=%E7%89%88%E6%9C%AC)](https://github.com/lc700x/SteamLinkVR-HuaweiVRGlass/releases/latest)
[![下载量](https://badgen.net/github/assets-dl/lc700x/SteamLinkVR-HuaweiVRGlass?label=%E4%B8%8B%E8%BD%BD)](https://github.com/lc700x/SteamLinkVR-HuaweiVRGlass/releases)
[![许可证](https://img.shields.io/badge/%E8%AE%B8%E5%8F%AF%E8%AF%81-MIT-blue)](LICENSE)
![平台](https://img.shields.io/badge/%E5%B9%B3%E5%8F%B0-Android-3DDC84)

让 Valve 的 Steam Link VR (2.0.24) 在华为 VR Glass 上运行：可搭配 6DoF 套件，也可以不用套件，改用 CF20 手柄或手机。仅在华为 P40 Pro（ELS-AN00，Android 12 底层）这一款手机上测试过。

本项目用替换的 `libopenxr_loader.so` 重新打包原版应用，在 Steam Link 的 OpenXR 调用和华为较旧的 OpenXR 运行时之间做转换。这是非官方项目，见[法律声明](#法律声明)。

## 仓库内容

- `shim.cpp`：替换库，负责画面、手柄、视频、声音和网络修复。
- `AutoConnect.java`：在连接页面打开时通知替换库，并让它按下该页面的按钮。
- `TouchTap.java`：手机操控时统计屏幕上的手指数量，并识别向左滑动。
- `build.sh`：重新打包并签名应用。
- `setup-steamvr-models.cmd`、`setup-steamvr-models.ps1`：在电脑上把手柄模型添加到 SteamVR。
- `restart-steamvr.cmd`：重新启动 SteamVR。
- `driver/battery.cpp`：一个小型 SteamVR 驱动，在 SteamVR 状态栏显示手柄电量，并把手柄模型切换为当前使用的那一种。`driver\build.cmd` 用 Visual Studio 的 C++ 工具和 OpenVR 头文件把它编译到模型目录中。

## 不包含的内容

本仓库不含 Valve 和华为的文件。编译需要你自备：

- `../android-steamlinkvr-release.apk`：原版 Steam Link VR 2.0.24
- [lc700x/ALVR-OpenXR releases](https://github.com/lc700x/ALVR-OpenXR/releases) 中的 `alvr_client_openxr.apk`，提供华为的 Java 类（`build.sh` 的第三个参数）
- 华为的 OpenXR loader `libopenxr_loader_hvr.so`：从上述 APK 中取出 `lib/arm64-v8a/libopenxr_loader_hvr.so`，放到 `build.sh` 中 `ALVR` 所设文件夹下的 `deps/android_openxr/arm64-v8a/`
- OpenXR 头文件、cgltf 和手柄模型，来自 `build.sh` 中 `MONADO` 所设的 Monado 源码目录
- `steamvr-driver/huaweivr_models` 中的手柄模型，Release 的 SteamVR 安装包里包含
- `icon/vr_icon.png`、`icon/vr_icon_background.png`、`icon/vr_icon_foreground.png`：VR 主页使用的 576x324 图片

## 编译

在 Windows 的 Git Bash 中进行，需要 JDK、Android build-tools 36.0.0、platform android-34 和 NDK 27.0.12077973。先把 `build.sh` 顶部的 `ALVR` 和 `MONADO` 改成你自己的文件夹。

```sh
sh build.sh <APKEditor.jar> <工作目录> <ALVR apk>
```

生成的 `steamlinkvr-hvr.apk` 使用本机的 Android debug 密钥签名。修改 manifest 编辑、`AutoConnect.java` 或 `TouchTap.java` 后，请删除 `<工作目录>/base.apk`。

## 安装

1. 手机需要装有华为的 VR SDK 服务和 VR 主页。
2. 官方 Steam Link VR 的签名不同，请先卸载。
3. 从[最新版本](https://github.com/lc700x/SteamLinkVR-HuaweiVRGlass/releases/latest)下载 APK，运行 `adb install -r <下载的文件>.apk`。如果是自己编译的，安装 `steamlinkvr-hvr.apk`。
4. 解锁手机，从华为 VR 主页启动 Steam Link。

## 在 SteamVR 中添加手柄模型

要显示 6DoF 手柄、CF20 和手机的模型，以及在 SteamVR 状态栏显示它们的电量，需要这一步；不安装也能定位和使用按键。

请使用与应用同一版本的安装包，更新应用后再运行一次：两者版本一致时，CF20 和手机的射线才能对准。

Steam Link 不传递手柄电量，因此由手机在局域网内广播电量和当前使用的手柄类型（UDP 端口 47801）。手机操控时显示手机电量。电量以左手、右手两个电池图标显示在时钟旁。头显上报自身电量时，Steam 状态栏会隐藏手柄电量（且在没有电池的电脑上也无法显示头显电量），因此驱动会关闭头显的电量上报。

与 Quest 一样，SteamVR 中的音量是头显的媒体音量，而不是电脑音量。

1. 从[最新版本](https://github.com/lc700x/SteamLinkVR-HuaweiVRGlass/releases/latest)下载 SteamVR 安装包，在电脑上解压。
2. 双击 `setup-steamvr-models.cmd`。它会关闭 SteamVR，把模型复制到 `%LOCALAPPDATA%\SteamLinkVR-HuaweiVRGlass` 并注册，然后重新启动 SteamVR。请先退出 VR 游戏，并在眼镜里关闭 Steam Link。

如需移除模型，运行 `setup-steamvr-models.cmd -Remove`。

## 不用 6DoF 套件：CF20 手柄或手机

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

[在 SteamVR 中添加手柄模型](#在-steamvr-中添加手柄模型)后，模型会跟随当前使用的手柄切换，无需重启 SteamVR。安装或取下 6DoF 套件后，请关闭 Steam Link 再重新打开。

## 连接新的 Steam 电脑

每台电脑只需配对一次，之后在眼镜里打开 Steam Link 就会自动连接。

### 准备工作

- 在电脑上启动 Steam 并登录，安装好 SteamVR。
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

## 已知限制

- 手机发热会导致卡顿。
- CF20 手柄和手机只提供旋转数据，位置由手臂模型估算。CF20 手柄没有震动。
- 短时连续震动之后，每只手柄每秒最多 10 条震动指令。不做限制的话，有些游戏会导致两个手柄一起断开。
- 连接只使用 IPv4。

## 法律声明

本节是通俗说明，不构成法律意见。

### 独立性与利益关系

这是独立的非官方项目，与 Valve、华为、Khronos Group 以及 ALVR、Monado 项目没有隶属、认可或赞助关系。请不要就本项目向它们寻求支持。

### 商标

Steam、Steam Link、SteamVR 和 Valve 是 Valve Corporation 的商标。华为和 HUAWEI VR Glass 是华为技术有限公司的商标。OpenXR 是 Khronos Group 的商标。使用这些名称仅为说明本项目适配的对象。

### 第三方软件

- 本仓库源码不含 Valve 或华为的文件。`docs/images` 中的截图展示的是 Valve 的 Steam Link 界面，版权归 Valve 所有，仅用于说明操作步骤。相关软件须由你自行合法获取。
- 用 `build.sh` 编译出的 APK 包含 Valve 和华为的软件，仍受其权利和许可条款约束。未经许可请勿分享或出售。
- OpenXR 头文件、cgltf、ALVR 和 Monado 各有自己的许可证。分发包含它们的内容时，请保留其声明。

### 允许的用途

- 本项目的目的是互操作：在 Steam Link 不支持的头显上使用它，且仅使用你有权使用的硬件和账号。
- 请勿用于绕过付费、版权保护、账号限制或反作弊系统。
- 重新打包应用可能受其许可条款或当地法律限制，请自行确认。

### 本项目代码的许可

本仓库中的原创代码和说明文字采用 [MIT 许可证](LICENSE)，copyright (c) 2026 lc700x。仅涵盖 `shim.cpp`、`AutoConnect.java`、`TouchTap.java`、`build.sh`、`setup-steamvr-models.cmd`、`setup-steamvr-models.ps1`、`restart-steamvr.cmd`、`driver/`、`.gitignore` 以及 `README.md` 和 `README.zh-CN.md` 的文字。

不涵盖 `docs/images` 中的截图，也不涵盖 Valve、华为或其他第三方的任何软件。编译或发布的 APK 含有这些软件，因此 MIT 许可证并不授权你分享该 APK。

### 免责声明

本软件按“原样”提供，不作任何担保。在法律允许的范围内，作者不对使用本软件造成的任何损害或损失负责，包括设备损坏、数据丢失或账号受限。

### 健康与安全

请遵守头显和手机的安全说明。感到不适时请停止使用，保持活动区域无障碍物，手机发热时让它降温。

### 权利人

如果你对本项目中的内容享有权利并有疑虑，请在本仓库提交 issue。
