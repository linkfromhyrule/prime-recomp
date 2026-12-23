#!/bin/bash
# Builds the Prime Recomp Android app (Git Bash): tools/android_build.sh [gradle tasks; default :app:assembleDebug]
# The SDK, Gradle home, debug key and LLVM are in dl/ (PHR_DL: another folder). Offline, unless PHR_ONLINE=1 (the first build
# downloads Gradle and the Java libraries). APKs: dolphin/Source/Android/app/build/outputs/apk/. A release APK comes out unsigned.
# The app's assets not in git (room pictures, font, license texts): made if missing (tools/make_assets.mjs; minutes the first time)
node "$(dirname "$0")/make_assets.mjs" || exit 1
R=$(cd "$(dirname "$0")/.." && pwd -W); DL=${PHR_DL:-$R/dl}; export PHR_DL=$DL
cd "$R/dolphin/Source/Android" || exit 1
export JAVA_HOME="${JAVA_HOME:-/c/Program Files/Microsoft/jdk-17.0.21.102-hotspot}"   # Java 17
export ANDROID_HOME=$DL/android-sdk GRADLE_USER_HOME=$DL/gradle-home ANDROID_USER_HOME=$DL/android-user
unset ANDROID_SDK_ROOT
[ $# = 0 ] && set -- :app:assembleDebug
OFFLINE=--offline; [ "$PHR_ONLINE" = 1 ] && OFFLINE=
./gradlew.bat $OFFLINE --no-daemon "$@" || exit 1
# The shader cache tag in the APK must be this source's, or an update would keep outdated shaders (or drop good ones)
O=$R/dolphin/Source/Android/app/build/outputs/apk
case "$*" in *assembleDebug*) python -I "$R/tools/apktag.py" "$O/debug/app-debug.apk" || exit 1 ;; esac
case "$*" in *assembleRelease*) python -I "$R/tools/apktag.py" "$(ls "$O"/release/app-release*.apk | head -1)" &&
  python -I "$R/tools/jnicheck.py" "$(ls "$O"/release/app-release*.apk | head -1)" || exit 1 ;; esac
