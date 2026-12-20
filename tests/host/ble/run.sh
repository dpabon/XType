#!/bin/sh
# Builds and runs the XType vendored BLE HID host tests:
# lib/BleKeyboardHost/src/BleKeyboardHost.cpp with FREEINK_CAP_BLE_HID_HOST=1
# against the fake NimBLE/FreeRTOS stack in stubs/.
set -e
cd "$(dirname "$0")"
BUILD_DIR="${TMPDIR:-/tmp}/xtype-ble-hid-host-tests"
mkdir -p "$BUILD_DIR"
c++ -std=c++17 -Wall -Wextra -Werror -Wno-unused-variable -pthread -Istubs \
  -I../../../lib/BleKeyboardHost/include -I../../../lib/BleKeyboardHost/src \
  test_ble_keyboard_host.cpp fake_ble.cpp \
  ../../../lib/BleKeyboardHost/src/BleKeyboardHost.cpp \
  ../../../lib/BleKeyboardHost/src/HidKeymap.cpp \
  -o "$BUILD_DIR/test_ble_keyboard_host"
"$BUILD_DIR/test_ble_keyboard_host"
