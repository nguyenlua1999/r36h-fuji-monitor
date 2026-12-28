#!/bin/bash
#
# Fuji Monitor — Drop-in Port for R36H / dArkOSen / ArkOS
# Just copy "Fuji Monitor.sh" and the "fujimonitor/" folder into your SD card's ports/ folder!
#
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PORT_DIR="${SCRIPT_DIR}/fujimonitor"
LOG_FILE="${HOME:-/tmp}/fuji_monitor.log"

if [ ! -d "$PORT_DIR" ]; then
    echo "ERROR: Missing folder: $PORT_DIR" >> "$LOG_FILE"
    exit 1
fi

# First-run: auto-install udev rule for non-root Fujifilm USB PTP access (0x04cb)
UDEV_DST="/etc/udev/rules.d/99-fujifilm-ptp.rules"
UDEV_SRC="${PORT_DIR}/99-fujifilm-ptp.rules"
if [ ! -f "$UDEV_DST" ] && [ -f "$UDEV_SRC" ]; then
    if [ "$(id -u)" -eq 0 ]; then
        cp -f "$UDEV_SRC" "$UDEV_DST" 2>>"$LOG_FILE" || true
        chmod 644 "$UDEV_DST" 2>/dev/null || true
        udevadm control --reload-rules 2>/dev/null || true
        udevadm trigger --attr-match=idVendor=04cb 2>/dev/null || udevadm trigger 2>/dev/null || true
    elif command -v sudo >/dev/null 2>&1 && sudo -n true 2>/dev/null; then
        sudo -n cp -f "$UDEV_SRC" "$UDEV_DST" 2>>"$LOG_FILE" || true
        sudo -n chmod 644 "$UDEV_DST" 2>/dev/null || true
        sudo -n udevadm control --reload-rules 2>/dev/null || true
        sudo -n udevadm trigger --attr-match=idVendor=04cb 2>/dev/null || sudo -n udevadm trigger 2>/dev/null || true
    fi
fi

# Copy binary to /tmp (RAM) so it always executes even on FAT32/exFAT/noexec SD mounts
RUN_BIN="/tmp/fuji-monitor-bin"
CACHE_BIN="${HOME:-/tmp}/fuji-monitor/fuji-monitor"
SRC_BIN="${PORT_DIR}/fuji-monitor"

if [ -f "$CACHE_BIN" ] && [ "$CACHE_BIN" -nt "$SRC_BIN" ]; then
    cp -f "$CACHE_BIN" "$RUN_BIN" 2>/dev/null || true
elif [ -f "$SRC_BIN" ]; then
    cp -f "$SRC_BIN" "$RUN_BIN" 2>/dev/null || true
fi
chmod +x "$RUN_BIN" 2>/dev/null || true

# Fallback: auto-compile from bundled src/ if prebuilt binary cannot run on this OS
if [ ! -x "$RUN_BIN" ] || ! "$RUN_BIN" --self-test >>"$LOG_FILE" 2>&1; then
    if [ -f "${PORT_DIR}/src/Makefile" ] && command -v gcc >/dev/null 2>&1 && command -v make >/dev/null 2>&1; then
        BUILD_DIR="/tmp/fuji-monitor-build"
        rm -rf "$BUILD_DIR"
        mkdir -p "$BUILD_DIR" "$(dirname "$CACHE_BIN")"
        cp -f "${PORT_DIR}/src/"* "$BUILD_DIR/"
        if (cd "$BUILD_DIR" && make clean && make) >>"$LOG_FILE" 2>&1; then
            cp -f "${BUILD_DIR}/fuji-monitor" "$CACHE_BIN"
            cp -f "${BUILD_DIR}/fuji-monitor" "$RUN_BIN"
            chmod +x "$RUN_BIN" "$CACHE_BIN"
        fi
        rm -rf "$BUILD_DIR"
    fi
fi

export SDL_NOMOUSE=1
if [ -f "/opt/system/Tools/PortMaster/gamecontrollerdb.txt" ]; then
    export SDL_GAMECONTROLLERCONFIG_FILE="/opt/system/Tools/PortMaster/gamecontrollerdb.txt"
fi

# Fall back to sudo -n only if udev rule could not be installed and device lacks permissions
if [ ! -f "$UDEV_DST" ] && command -v sudo >/dev/null 2>&1 && sudo -n true 2>/dev/null; then
    sudo -n env SDL_NOMOUSE="$SDL_NOMOUSE" SDL_GAMECONTROLLERCONFIG_FILE="${SDL_GAMECONTROLLERCONFIG_FILE:-}" \
        "$RUN_BIN" >> "$LOG_FILE" 2>&1
else
    "$RUN_BIN" >> "$LOG_FILE" 2>&1
fi
