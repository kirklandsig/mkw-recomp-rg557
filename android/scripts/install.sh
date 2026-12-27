#!/bin/bash
# android/scripts/install.sh [GAME.nup]: the app and its files onto the device adb sees (ADB="adb -s SERIAL" for one of several).
# With the .nup the first time (23 GB); without it, the app, the shaders and the settings only.
. "$(dirname "$0")/env.sh"
ADB=${ADB:-adb} PKG=org.mkwrecomp.app
X=/sdcard/Android/data/$PKG/files R=/data/local/tmp/mkw
$ADB install -r -g "$W/mkw.apk"
$ADB shell "mkdir -p $X/spirv $X/exefs $R"
if [ -n "${1:-}" ]; then
    $ADB push "$1" "$R/mkw.nup"
    $ADB shell "chmod 755 $R; chmod 644 $R/mkw.nup"
fi
$ADB push "$W"/game/exefs/. "$X/exefs/"
$ADB push "$W/spirv-opt/shaders.pack" "$X/spirv/shaders.pack"
$ADB push "$W/pipeline-pairs.bin" "$X/pipeline-pairs.bin"
for f in mkw.ini args.txt; do   # the player's own settings stay
    $ADB shell "[ -s $X/$f ]" || $ADB push "$ROOT/android/app/$f" "$X/"
done
$ADB shell "chmod -R a+rwX $X 2>/dev/null; sleep 1; touch $X/spirv/shaders.pack"   # the pack must be newer than its folder
echo "installed: start 'mkw-recomp'. The first start builds the shaders first (a progress bar). Its log: $X/stderr.txt"
