#!/bin/sh
# Build and run the tests/*.cpp programs against a headless build directory.
# Usage: tests/run-tests.sh <path to headless build directory containing .o files and Makefile>

set -u

if [ $# -ne 1 ]; then
    echo "Usage: $0 <build-dir>" >&2
    exit 2
fi

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)
BUILD_DIR=$(CDPATH= cd -- "$1" 2>/dev/null && pwd) || {
    echo "error: build directory not found: $1" >&2
    exit 2
}

MAKEFILE="$BUILD_DIR/Makefile"
if [ ! -f "$MAKEFILE" ]; then
    echo "error: Makefile not found in build directory: $BUILD_DIR" >&2
    exit 2
fi

CXX="${CXX:-c++}"

# Extract INCPATH and LIBS from the qmake-generated Makefile.
INCPATH=$(awk '/^INCPATH[[:space:]]*=/{sub(/^INCPATH[[:space:]]*=[[:space:]]*/, ""); print; exit}' "$MAKEFILE")
LIBS=$(awk '/^LIBS[[:space:]]*=/{sub(/^LIBS[[:space:]]*=[[:space:]]*/, ""); gsub(/\$\(SUBLIBS\)/, ""); print; exit}' "$MAKEFILE")

TMP_BIN_DIR=$(mktemp -d "${TMPDIR:-/tmp}/openrgb-tests.XXXXXX")
trap 'rm -rf "$TMP_BIN_DIR"' EXIT INT TERM

PASS_COUNT=0
FAIL_COUNT=0
RAN_TESTS=""
# Space-separated basenames of tests/*.cpp intentionally left out (add a one-line reason per entry).
# SMBusExitGateTest.cpp: Windows only, build line in the file.
EXCLUDED_TESTS="SMBusExitGateTest.cpp"

# Collect all headless build object files except the one holding main().
HEADLESS_OBJS=""
for obj in "$BUILD_DIR"/*.o; do
    [ -f "$obj" ] || continue
    base=$(basename -- "$obj")
    case "$base" in
        main_FreeBSD_Linux_MacOS.o|main_Windows.o) continue ;;
    esac
    HEADLESS_OBJS="$HEADLESS_OBJS $base"
done

run_test() {
    name="$1"
    shift
    RAN_TESTS="$RAN_TESTS ${name}.cpp"
    bin="$TMP_BIN_DIR/$name"
    build_log="$TMP_BIN_DIR/$name.build.log"
    run_log="$TMP_BIN_DIR/$name.run.log"

    # Build from BUILD_DIR so relative -I paths in INCPATH and *.o names resolve.
    if ! (cd "$BUILD_DIR" && "$@" -o "$bin") >"$build_log" 2>&1; then
        echo "FAIL $name (build failed)"
        sed 's/^/  /' "$build_log" >&2
        FAIL_COUNT=$((FAIL_COUNT + 1))
        return
    fi

    # Run from REPO_ROOT so relative fixture paths (e.g. tests/CorsairPeripheralV2GoldenBefore.txt) resolve.
    if ! (cd "$REPO_ROOT" && "$bin") >"$run_log" 2>&1; then
        echo "FAIL $name (test failed)"
        sed 's/^/  /' "$run_log" >&2
        FAIL_COUNT=$((FAIL_COUNT + 1))
        return
    fi

    echo "PASS $name"
    PASS_COUNT=$((PASS_COUNT + 1))
}

# 1. CorsairCommanderCoreCoolingTest (standalone)
run_test CorsairCommanderCoreCoolingTest \
    "$CXX" -std=c++17 \
    -I "$REPO_ROOT/Controllers/CorsairCommanderCoreController" \
    "$REPO_ROOT/tests/CorsairCommanderCoreCoolingTest.cpp"

# 2. MSIMotherboard761Test (standalone with fake hidapi)
run_test MSIMotherboard761Test \
    "$CXX" -std=c++17 -Wall -Wextra \
    -I "$REPO_ROOT" \
    -I "$REPO_ROOT/RGBController" \
    -I "$REPO_ROOT/dependencies/json" \
    -I "$REPO_ROOT/dependencies/hidapi-win/include" \
    -I "$REPO_ROOT/Controllers/MSIMotherboardController" \
    -I "$REPO_ROOT/Controllers/MSIMotherboardController/MSIMotherboard761Controller" \
    "$REPO_ROOT/tests/MSIMotherboard761Test.cpp" \
    "$REPO_ROOT/Controllers/MSIMotherboardController/MSIMotherboard761Controller/MSIMotherboard761Controller.cpp" \
    "$REPO_ROOT/StringUtils.cpp"

# 3. CorsairPeripheralV2ProbeTest (standalone with fake hidapi)
run_test CorsairPeripheralV2ProbeTest \
    "$CXX" -std=c++17 \
    -I "$REPO_ROOT" \
    -I "$REPO_ROOT/RGBController" \
    -I "$REPO_ROOT/KeyboardLayoutManager" \
    -I "$REPO_ROOT/Controllers/CorsairPeripheralV2Controller" \
    -I "$REPO_ROOT/dependencies/hidapi-win/include" \
    -I "$REPO_ROOT/dependencies/json" \
    "$REPO_ROOT/tests/CorsairPeripheralV2ProbeTest.cpp" \
    "$REPO_ROOT/Controllers/CorsairPeripheralV2Controller/CorsairPeripheralV2Controller.cpp" \
    "$REPO_ROOT/Controllers/CorsairPeripheralV2Controller/CorsairPeripheralV2HardwareController.cpp" \
    "$REPO_ROOT/Controllers/CorsairPeripheralV2Controller/CorsairPeripheralV2SoftwareController.cpp" \
    "$REPO_ROOT/Controllers/CorsairPeripheralV2Controller/CorsairPeripheralV2Devices.cpp" \
    "$REPO_ROOT/Controllers/CorsairPeripheralV2Controller/CorsairPeripheralV2Dpi.cpp" \
    "$REPO_ROOT/StringUtils.cpp" \
    "$REPO_ROOT/RGBController/RGBControllerKeyNames.cpp" \
    "$REPO_ROOT/KeyboardLayoutManager/KeyboardLayoutManager.cpp"

# 4. ReleaseOnExitTest (INCPATH + HeldDevices.cpp)
# shellcheck disable=SC2086
run_test ReleaseOnExitTest \
    "$CXX" -std=c++17 $INCPATH \
    "$REPO_ROOT/tests/ReleaseOnExitTest.cpp" \
    "$REPO_ROOT/HeldDevices.cpp"

# 5. CorsairCommanderCoreControllerSim (INCPATH + controller + device guard, fake hidapi)
# shellcheck disable=SC2086
run_test CorsairCommanderCoreControllerSim \
    "$CXX" -std=c++17 -pthread $INCPATH \
    "$REPO_ROOT/tests/CorsairCommanderCoreControllerSim.cpp" \
    "$REPO_ROOT/Controllers/CorsairCommanderCoreController/CorsairCommanderCoreController.cpp" \
    "$REPO_ROOT/Controllers/CorsairController/CorsairDeviceGuard.cpp" \
    "$REPO_ROOT/interop/DeviceGuard.cpp" \
    "$REPO_ROOT/interop/DeviceGuardLock.cpp" \
    "$REPO_ROOT/interop/DeviceGuardManager.cpp"

# Standalone Commander Duo with simulated HID and the real SDK zones.
# shellcheck disable=SC2086
run_test CorsairCommanderDuoTest \
    "$CXX" -std=c++17 -pthread $INCPATH \
    "$REPO_ROOT/tests/CorsairCommanderDuoTest.cpp" \
    $HEADLESS_OBJS $LIBS

# 6. ASRockGPUDirectTest (headless build objects minus main)
# shellcheck disable=SC2086
run_test ASRockGPUDirectTest \
    "$CXX" -std=c++17 -pthread $INCPATH \
    "$REPO_ROOT/tests/ASRockGPUDirectTest.cpp" \
    $HEADLESS_OBJS $LIBS

# 7. GracefulExitDrainTest (headless build objects minus main)
# shellcheck disable=SC2086
run_test GracefulExitDrainTest \
    "$CXX" -std=c++17 -pthread $INCPATH \
    "$REPO_ROOT/tests/GracefulExitDrainTest.cpp" \
    $HEADLESS_OBJS $LIBS

# 7b. SlowDeviceUpdateLogTest (headless build objects minus main)
# shellcheck disable=SC2086
run_test SlowDeviceUpdateLogTest \
    "$CXX" -std=c++17 -pthread $INCPATH \
    "$REPO_ROOT/tests/SlowDeviceUpdateLogTest.cpp" \
    $HEADLESS_OBJS $LIBS

# 8. PalitGPUv2DirectTest (headless build objects minus main)
# shellcheck disable=SC2086
run_test PalitGPUv2DirectTest \
    "$CXX" -std=c++17 -pthread $INCPATH \
    "$REPO_ROOT/tests/PalitGPUv2DirectTest.cpp" \
    $HEADLESS_OBJS $LIBS

# 9. CorsairPeripheralV2DpiTest (standalone)
run_test CorsairPeripheralV2DpiTest \
    "$CXX" -std=c++17 \
    -I "$REPO_ROOT/Controllers/CorsairPeripheralV2Controller" \
    "$REPO_ROOT/tests/CorsairPeripheralV2DpiTest.cpp" \
    "$REPO_ROOT/Controllers/CorsairPeripheralV2Controller/CorsairPeripheralV2Dpi.cpp"

# 10. GigabyteCastor3LightingTest (headless build objects minus main, hid_* stubbed in the test)
# shellcheck disable=SC2086
run_test GigabyteCastor3LightingTest \
    "$CXX" -std=c++17 -pthread $INCPATH \
    "$REPO_ROOT/tests/GigabyteCastor3LightingTest.cpp" \
    $HEADLESS_OBJS $LIBS

# 11. AsusAuraMainboardGen2Test (standalone, hid_* stubbed in the test)
run_test AsusAuraMainboardGen2Test \
    "$CXX" -std=c++17 -Wall -Wextra \
    -I "$REPO_ROOT" \
    -I "$REPO_ROOT/RGBController" \
    -I "$REPO_ROOT/dependencies/json" \
    -I "$REPO_ROOT/dependencies/hidapi-win/include" \
    -I "$REPO_ROOT/Controllers/AsusAuraUSBController/AsusAuraUSBController" \
    "$REPO_ROOT/tests/AsusAuraMainboardGen2Test.cpp" \
    "$REPO_ROOT/Controllers/AsusAuraUSBController/AsusAuraUSBController/AsusAuraUSBController.cpp" \
    "$REPO_ROOT/Controllers/AsusAuraUSBController/AsusAuraUSBController/AsusAuraMainboardController.cpp"

# 12. NetworkServerAuthTest (headless build objects minus main)
# shellcheck disable=SC2086
run_test NetworkServerAuthTest \
    "$CXX" -std=c++17 -pthread $INCPATH \
    "$REPO_ROOT/tests/NetworkServerAuthTest.cpp" \
    $HEADLESS_OBJS $LIBS

# 13. AsusAuraKeyboardOmniTest (headless build objects minus main, hid_* stubbed in the test)
# shellcheck disable=SC2086
run_test AsusAuraKeyboardOmniTest \
    "$CXX" -std=c++17 -pthread $INCPATH \
    "$REPO_ROOT/tests/AsusAuraKeyboardOmniTest.cpp" \
    $HEADLESS_OBJS $LIBS

# 14. CorsairPeripheralV2HandBackTest (headless build objects minus main, hid_* stubbed in the test)
# shellcheck disable=SC2086
run_test CorsairPeripheralV2HandBackTest \
    "$CXX" -std=c++17 -pthread $INCPATH \
    "$REPO_ROOT/tests/CorsairPeripheralV2HandBackTest.cpp" \
    $HEADLESS_OBJS $LIBS

# 15. IroncladV3KeyboardTest (standalone with fake hidapi and log manager)
# shellcheck disable=SC2086
run_test IroncladV3KeyboardTest \
    "$CXX" -std=c++17 -pthread \
    -I "$REPO_ROOT/tests" \
    -I "$REPO_ROOT/Controllers/EVisionKeyboardController/IroncladV3KeyboardController" \
    $INCPATH \
    "$REPO_ROOT/tests/IroncladV3KeyboardTest.cpp" \
    "$REPO_ROOT/Controllers/EVisionKeyboardController/IroncladV3KeyboardController/IroncladV3KeyboardController.cpp" \
    "$REPO_ROOT/Controllers/EVisionKeyboardController/IroncladV3KeyboardController/IroncladV3KeyboardControllerDetect.cpp" \
    "$REPO_ROOT/Controllers/EVisionKeyboardController/IroncladV3KeyboardController/RGBController_IroncladV3Keyboard.cpp" \
    "$REPO_ROOT/RGBController/RGBController.cpp" \
    "$REPO_ROOT/RGBController/RGBControllerKeyNames.cpp" \
    "$REPO_ROOT/StringUtils.cpp"

# 16. SysfsEepromPage0Test (standalone, Linux only: SPD page 0 after a sysfs EEPROM read)
run_test SysfsEepromPage0Test \
    "$CXX" -std=c++17 -Wall -Wextra \
    -I "$REPO_ROOT/SPDAccessor" \
    "$REPO_ROOT/tests/SysfsEepromPage0Test.cpp"

# 17. ColorfulMBoardStreamTest (standalone with fake hidapi, detection manager and log manager)
# shellcheck disable=SC2086
run_test ColorfulMBoardStreamTest \
    "$CXX" -std=c++17 -pthread $INCPATH \
    "$REPO_ROOT/tests/ColorfulMBoardStreamTest.cpp" \
    "$REPO_ROOT/Controllers/ColorfulMBoardController/ColorfulMBoardControllerDetect.cpp" \
    "$REPO_ROOT/Controllers/ColorfulMBoardController/ColorfulMBoardOwner.cpp" \
    "$REPO_ROOT/Controllers/ColorfulMBoardController/ColorfulMBoardStreamController.cpp" \
    "$REPO_ROOT/Controllers/ColorfulMBoardController/RGBController_ColorfulMBoardStream.cpp" \
    "$REPO_ROOT/Controllers/HIDLampArrayController/HIDLampArrayController.cpp" \
    "$REPO_ROOT/Controllers/HIDLampArrayController/HIDLampArrayControllerDetect.cpp" \
    "$REPO_ROOT/Controllers/HIDLampArrayController/RGBController_HIDLampArray.cpp" \
    "$REPO_ROOT/RGBController/RGBController.cpp" \
    "$REPO_ROOT/RGBController/RGBControllerKeyNames.cpp" \
    "$REPO_ROOT/StringUtils.cpp"

# 18. SPDPageResetTest (standalone with fake SMBus)
SPD_LINUX_SRCS=""
if [ "$(uname)" = "Linux" ]; then
    SPD_LINUX_SRCS="$REPO_ROOT/SPDAccessor/EE1004Accessor_Linux.cpp $REPO_ROOT/SPDAccessor/SPD5118Accessor_Linux.cpp"
fi
# shellcheck disable=SC2086
run_test SPDPageResetTest \
    "$CXX" -std=c++17 -pthread -DSPD_MUTEX_STANDALONE_TEST \
    -I "$REPO_ROOT" \
    -I "$REPO_ROOT/SPDAccessor" \
    -I "$REPO_ROOT/i2c_smbus" \
    -I "$REPO_ROOT/RGBController" \
    -I "$REPO_ROOT/dependencies/json" \
    "$REPO_ROOT/tests/SPDPageResetTest.cpp" \
    "$REPO_ROOT/SPDAccessor/SPDAccessor.cpp" \
    "$REPO_ROOT/SPDAccessor/DDR5DirectAccessor.cpp" \
    "$REPO_ROOT/SPDAccessor/DDR4DirectAccessor.cpp" \
    "$REPO_ROOT/SPDAccessor/SPDDetector.cpp" \
    "$REPO_ROOT/SPDAccessor/SPDWrapper.cpp" \
    "$REPO_ROOT/i2c_smbus/i2c_smbus.cpp" \
    $SPD_LINUX_SRCS

# 19. RoyuanK86DetectTest (standalone, hid_*, LogManager and DetectionManager stubbed in the test)
run_test RoyuanK86DetectTest \
    "$CXX" -std=c++17 -pthread -Wall -Wextra \
    -I "$REPO_ROOT" \
    -I "$REPO_ROOT/RGBController" \
    -I "$REPO_ROOT/i2c_smbus" \
    -I "$REPO_ROOT/pci_ids" \
    -I "$REPO_ROOT/hidapi_wrapper" \
    -I "$REPO_ROOT/SPDAccessor" \
    -I "$REPO_ROOT/serial_port" \
    -I "$REPO_ROOT/dependencies/json" \
    -I "$REPO_ROOT/dependencies/hidapi-win/include" \
    -I "$REPO_ROOT/Controllers/RoyuanKeyboardController" \
    -I "$REPO_ROOT/Controllers/RoyuanKeyboardController/AkkoKeyboardController" \
    -I "$REPO_ROOT/Controllers/RoyuanKeyboardController/EpomakerController" \
    -I "$REPO_ROOT/Controllers/RoyuanKeyboardController/SkyloongKeyboardController" \
    "$REPO_ROOT/tests/RoyuanK86DetectTest.cpp" \
    "$REPO_ROOT"/Controllers/RoyuanKeyboardController/*.cpp \
    "$REPO_ROOT"/Controllers/RoyuanKeyboardController/*/*.cpp \
    "$REPO_ROOT/RGBController/RGBController.cpp" \
    "$REPO_ROOT/RGBController/RGBControllerKeyNames.cpp" \
    "$REPO_ROOT/StringUtils.cpp"

# Ensure every tests/*.cpp file is either run above or explicitly listed in EXCLUDED_TESTS.
for test_src in "$REPO_ROOT"/tests/*.cpp; do
    [ -f "$test_src" ] || continue
    base=$(basename -- "$test_src")
    case " $RAN_TESTS $EXCLUDED_TESTS " in
        *" $base "*) ;;
        *)
            echo "FAIL $base (not wired into tests/run-tests.sh or EXCLUDED_TESTS)"
            FAIL_COUNT=$((FAIL_COUNT + 1))
            ;;
    esac
done

echo "Summary: $PASS_COUNT passed, $FAIL_COUNT failed"
if [ "$FAIL_COUNT" -ne 0 ]; then
    exit 1
fi
exit 0
