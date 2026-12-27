#!/bin/bash
# Build Xiaomi 15 (dada) 9-Axis IMU / SPU userland stack for arm64e iOS:
#   1. dada-sensors-service  (standalone sensor-only HID LaunchDaemon; zero conflict with libredwood26.dylib)
#   2. AppleSPULib           (CFPlugIn bundle shim -> /redwood/lib/AppleSPULib.plugin/AppleSPULib)
#   3. IOHIDLib              (CFPlugIn bundle shim -> /redwood/lib/IOHIDLib.plugin/IOHIDLib)
#   4. orientd               (optional SpringBoard interface orientation daemon)
#
# Run inside WSL (Dada-iOS26):
#   bash /mnt/c/Users/TUSB/.gemini/antigravity/scratch/dada-ios26/merge-work/ir-imu/build_imu_userland.sh
set -euo pipefail

BASE=/mnt/c/Users/TUSB/.gemini/antigravity/scratch/dada-ios26
WORK="$BASE/merge-work/ir-imu"
K90_SVC="$BASE/upstream/k90-userland/userland/src/services"
K90_APPS="$BASE/upstream/k90-userland/userland/src/apps"
SDK="$BASE/Ai/dada-ios26-23G90/tools/iPhoneOS16.5.sdk"
LD="$BASE/Ai/dada-ios26-23G90/tools/theos-ios-test-210562a/linux/iphone/bin/ld"
OUT="$WORK/out-userland"
mkdir -p "$OUT"

echo "=== Building dada-sensors-service (arm64e iOS) ==="
clang-21 -target arm64e-apple-ios16.5 -isysroot "$SDK" -Os -Wall -Wextra -Werror \
    -I"$WORK" -I"$K90_SVC" -c "$WORK/dada_sensors_service.c" -o /tmp/dada_sensors_service.o
clang-21 -target arm64e-apple-ios16.5 -isysroot "$SDK" -Os -Wall -Wextra -Werror \
    -I"$K90_SVC" -c "$K90_SVC/input26_motion_fusion.c" -o /tmp/input26_motion_fusion.o
clang-21 -target arm64e-apple-ios16.5 -isysroot "$SDK" -Os -Wall -Wextra -Werror \
    -I"$WORK" -c "$WORK/dada_motion_fusion9.c" -o /tmp/dada_motion_fusion9.o
"$LD" -arch arm64e -platform_version ios 16.5 26.5 -syslibroot "$SDK" \
    -framework CoreFoundation -framework IOKit -lSystem -undefined dynamic_lookup \
    /tmp/dada_sensors_service.o /tmp/input26_motion_fusion.o /tmp/dada_motion_fusion9.o -no_adhoc_codesign \
    -o "$OUT/dada-sensors-service"

echo "=== Building AppleSPULib CFPlugIn shim (arm64e iOS) ==="
clang-21 -target arm64e-apple-ios16.5 -isysroot "$SDK" -Os -Wall -Wextra -Werror \
    -c "$K90_SVC/apple_spu_shim.c" -o /tmp/apple_spu_shim.o
"$LD" -arch arm64e -platform_version ios 16.5 26.5 -dylib \
    -install_name /redwood/lib/AppleSPULib.plugin/AppleSPULib -syslibroot "$SDK" \
    -framework CoreFoundation -lSystem /tmp/apple_spu_shim.o -no_adhoc_codesign \
    -o "$OUT/AppleSPULib"

echo "=== Building IOHIDLib CFPlugIn shim (arm64e iOS) ==="
clang-21 -target arm64e-apple-ios16.5 -isysroot "$SDK" -Os -Wall -Wextra -Werror \
    -c "$K90_SVC/iohidlib_shim.c" -o /tmp/iohidlib_shim.o
"$LD" -arch arm64e -platform_version ios 16.5 26.5 -dylib \
    -install_name /redwood/lib/IOHIDLib.plugin/IOHIDLib -syslibroot "$SDK" \
    -framework CoreFoundation -lSystem /tmp/iohidlib_shim.o -no_adhoc_codesign \
    -o "$OUT/IOHIDLib"

echo "=== Building orientd (arm64e iOS) ==="
clang-21 -target arm64e-apple-ios16.5 -isysroot "$SDK" -O1 -Wall -Wextra -Werror \
    -c "$K90_APPS/orientd.c" -o /tmp/orientd.o
"$LD" -arch arm64e -platform_version ios 16.5 26.5 -syslibroot "$SDK" \
    -lSystem -undefined dynamic_lookup /tmp/orientd.o -no_adhoc_codesign \
    -o "$OUT/orientd"

echo "=== Built IMU/SPU userland outputs ==="
ls -la "$OUT/dada-sensors-service" "$OUT/AppleSPULib" "$OUT/IOHIDLib" "$OUT/orientd"
