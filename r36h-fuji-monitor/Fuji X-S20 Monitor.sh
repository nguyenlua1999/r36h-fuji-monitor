#!/bin/bash
#
# Fuji X-S20 Monitor (PTP USB Tether) for R36H / dArkOSen
#
APP_DIR="/home/ark/fuji-monitor"
cd "$APP_DIR" || exit 1
chmod +x "$APP_DIR/fuji-monitor"

export SDL_NOMOUSE=1
export SDL_GAMECONTROLLERCONFIG_FILE="/opt/system/Tools/PortMaster/gamecontrollerdb.txt"

"$APP_DIR/fuji-monitor" >> /home/ark/fuji_monitor.log 2>&1
