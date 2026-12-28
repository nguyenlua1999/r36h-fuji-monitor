#!/bin/bash
#
# Fuji Monitor (PTP USB Tether) for R36H / dArkOSen / ArkOS
#
APP_DIR="/home/ark/fuji-monitor"
if [ ! -x "$APP_DIR/fuji-monitor" ]; then
    APP_DIR="$(cd "$(dirname "$0")" && pwd)"
    if [ ! -x "$APP_DIR/fuji-monitor" ] && [ -x "$APP_DIR/../fuji-monitor" ]; then
        APP_DIR="$(cd "$APP_DIR/.." && pwd)"
    fi
fi

cd "$APP_DIR" || exit 1
chmod +x "$APP_DIR/fuji-monitor" 2>/dev/null || true

export SDL_NOMOUSE=1
if [ -f "/opt/system/Tools/PortMaster/gamecontrollerdb.txt" ]; then
    export SDL_GAMECONTROLLERCONFIG_FILE="/opt/system/Tools/PortMaster/gamecontrollerdb.txt"
fi

LOG_FILE="$HOME/fuji_monitor.log"
"$APP_DIR/fuji-monitor" >> "$LOG_FILE" 2>&1
