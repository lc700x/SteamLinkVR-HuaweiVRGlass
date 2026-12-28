#!/bin/sh
# Builds steamlinkvr-hvr.apk from the original Steam Link VR APK. Run from Git Bash:
#   sh build.sh <APKEditor.jar> <work dir> <installed ALVR apk, for its Huawei classes>
# The repackaged APK is cached as <work dir>/base.apk; delete it after changing the manifest edits or a .java file,
# or the app keeps the old Java classes (a missing method crashes it).
set -e
JAR=$1; W=$2; ALVR_APK=$3
HERE=$(cd "$(dirname "$0")" && pwd -W)
SRC="$HERE/../android-steamlinkvr-release.apk"
ALVR=F:/alvr-openxr-v20
MONADO=F:/HUAWEI_CV10_EVO/ports/Monado_CV10
SDK="$LOCALAPPDATA/Android/Sdk"
BT="$SDK/build-tools/36.0.0"
CXX="$SDK/ndk/27.0.12077973/toolchains/llvm/prebuilt/windows-x86_64/bin/clang++.exe"
LIB=lib/arm64-v8a

mkdir -p "$W/add/$LIB"
"$CXX" --target=aarch64-linux-android30 -shared -fPIC -O2 -std=c++17 -static-libstdc++ -Wall \
    -fvisibility=hidden -Wl,-Bsymbolic -Wl,-soname,libopenxr_loader.so \
    -I$MONADO/src/external/openxr_includes -I$MONADO/src/external/cgltf -DKIT_DIR="\"$MONADO/assets/models/kit\"" \
    -DCF20_GLB="\"$HERE/steamvr-driver/huaweivr_models/resources/rendermodels/huawei_cf20/huawei_cf20.glb\"" \
    -DPHONE_GLB="\"$HERE/steamvr-driver/huaweivr_models/resources/rendermodels/huawei_phone/huawei_phone.glb\"" "$HERE/shim.cpp" \
    -o "$W/add/$LIB/libopenxr_loader.so" -llog -ljnigraphics -lEGL -lGLESv3 -landroid -lmediandk -ldl

if [ ! -f "$W/base.apk" ]; then
    rm -rf "$W/apk"
    java -jar "$JAR" d -i "$SRC" -o "$W/apk" -dex >"$W/decode.log" 2>&1
    M="$W/apk/AndroidManifest.xml"
    sed -i 's#android:value="vrlink_scene"#android:value="openxr_loader"#' "$M"
    sed -i 's#<category android:name="org.khronos.openxr.intent.category.IMMERSIVE_HMD" />#&\n      </intent-filter>\n      <intent-filter>\n        <action android:name="com.huawei.android.vr.action.MAIN" />\n        <category android:name="android.intent.category.DEFAULT" />#' "$M"
    sed -i 's#</application>#  <meta-data android:name="com.huawei.android.vr.application.mode" android:value="vr_only" />\n    <meta-data android:name="com.huawei.vr.application.freeDegree" android:value="3dof|6dof" />\n  </application>\n  <uses-permission android:name="com.huawei.android.permission.VR" />\n  <uses-permission android:name="com.huawei.vrhandle.permission.DEVICE_MANAGER" />\n  <queries>\n    <package android:name="com.huawei.hvrsdkserverapp" />\n    <package android:name="com.huawei.vrhandle" />\n  </queries>#' "$M"
    # Huawei's VR service asks for the phone call state; from target 31 that needs a permission and crashes the app.
    sed -i 's#android:targetSdkVersion="32"#android:targetSdkVersion="30"#' "$M"
    # ALVR's dex carries Huawei's LibUpdateClient and its helper classes.
    unzip -p "$ALVR_APK" classes.dex >"$W/apk/dex/classes2.dex"
    cp "$ALVR/deps/android_openxr/arm64-v8a/libopenxr_loader_hvr.so" "$W/apk/root/$LIB/"
    # AutoConnect.java: lets the shim press the connection page's own button, since the headset
    # never shows a controller pointer over that page (confirmed live; see shim.cpp).
    mkdir -p "$W/apk/dex-src"
    javac -d "$W/apk/dex-src" -cp "$SDK/platforms/android-34/android.jar" --release 8 "$HERE/AutoConnect.java" "$HERE/TouchTap.java" >>"$W/build.log" 2>&1
    "$BT/d8.bat" --output "$W/apk/dex-src" --min-api 30 "$W/apk/dex-src/com/hvrshim/"*.class >>"$W/build.log" 2>&1
    mv "$W/apk/dex-src/classes.dex" "$W/apk/dex/classes3.dex"
    java -jar "$JAR" b -i "$W/apk" -o "$W/base.apk" -f >"$W/build.log" 2>&1
fi

# Present the controllers to SteamVR the way Huawei's own PC driver does: Touch input, Huawei models. The 6DoF models
# are copies of that driver's (Steam app 1810290), which sit exactly at Huawei's grip pose. The CF20 goes by the Quest
# Pro's profile and the phone by the Quest 3's (see shim.cpp). setup-steamvr-models.ps1 installs all the models.
mkdir -p "$W/add/assets/config"
unzip -p "$SRC" assets/config/controller_config.json | tr -d '\r' | sed \
    -e 's#"oculus_quest2_controller_\(left\|right\)"#"{huaweivr_models}/rendermodels/huawei_controller_\1"#' \
    -e 's#Oculus Quest2 (#HUAWEI VR Glass (#' \
    -e 's#"oculus_quest_pro_controller_\(left\|right\)"#"{huaweivr_models}/rendermodels/huawei_cf20"#' \
    -e 's#Oculus Quest Pro (#HUAWEI VR Glass 3DoF (#' \
    -e 's#"oculus_quest_plus_controller_\(left\|right\)"#"{huaweivr_models}/rendermodels/huawei_phone"#' \
    -e 's#Oculus Quest3 (#HUAWEI VR Glass Phone (#' \
    -e '/touch_controller"/,/pico_neo3_controller/s#"sResourceRoot": "vrlink"#"sResourceRoot": "huaweivr_models"#' \
    -e '/"poseAction"/,/pico_neo3_controller/{s#-0.007#0.0#;s#-0.03416#0.0#;s#-0.09607#0.0#;s#-20.6#0.0#}' \
    >"$W/add/assets/config/controller_config.json"

# VR Home draws these 576x324 images (Steam Link's logo); without them it stretches the phone icon.
mkdir -p "$W/add/assets"
cp "$HERE/icon/"vr_icon*.png "$W/add/assets/"

cp "$W/base.apk" "$W/unsigned.apk"
(cd "$W/add" && "$BT/aapt.exe" remove ../unsigned.apk $LIB/libopenxr_loader.so assets/config/controller_config.json && "$BT/aapt.exe" add ../unsigned.apk $LIB/libopenxr_loader.so assets/config/controller_config.json assets/vr_icon.png assets/vr_icon_background.png assets/vr_icon_foreground.png) >/dev/null
"$BT/zipalign.exe" -f -p 4 "$W/unsigned.apk" "$W/aligned.apk"
"$BT/apksigner.bat" sign --ks "$USERPROFILE/.android/debug.keystore" --ks-pass pass:android \
    --out "$HERE/steamlinkvr-hvr.apk" "$W/aligned.apk"
rm "$W/unsigned.apk" "$W/aligned.apk"
echo "built $HERE/steamlinkvr-hvr.apk"
