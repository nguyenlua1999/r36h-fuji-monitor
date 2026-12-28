#!/bin/bash
#
# Uninstaller for Fuji Monitor (R36H / dArkOSen / ArkOS)
# Usage: bash uninstall.sh [--keep-app]
#
set -euo pipefail

KEEP_APP=0
for arg in "$@"; do
    case "$arg" in
        --keep-app) KEEP_APP=1 ;;
    esac
done

if [ "$(id -u)" -eq 0 ]; then
    SUDO=""
    if [ -n "${SUDO_USER:-}" ] && id "$SUDO_USER" >/dev/null 2>&1; then
        TARGET_USER="$SUDO_USER"
    elif id ark >/dev/null 2>&1; then
        TARGET_USER="ark"
    else
        TARGET_USER="root"
    fi
else
    SUDO="sudo"
    TARGET_USER="$(id -un)"
fi

TARGET_HOME="$(eval echo "~${TARGET_USER}")"
APP_DIR="${TARGET_HOME}/fuji-monitor"

echo "=== Uninstalling Fuji Monitor ==="

for L in "/opt/system/Tools/Fuji Monitor.sh" "/roms2/ports/Fuji Monitor.sh" "/roms/ports/Fuji Monitor.sh"; do
    if [ -f "$L" ]; then
        $SUDO rm -f "$L"
        echo "  Removed $L"
    fi
done

if [ -f "/etc/udev/rules.d/99-fujifilm-ptp.rules" ]; then
    $SUDO rm -f /etc/udev/rules.d/99-fujifilm-ptp.rules
    if command -v udevadm >/dev/null 2>&1; then
        $SUDO udevadm control --reload-rules || true
    fi
    echo "  Removed /etc/udev/rules.d/99-fujifilm-ptp.rules"
fi

ES_CFG="/etc/emulationstation/es_systems.cfg"
if [ -f "$ES_CFG" ] && grep -q "<name>fujimonitor</name>" "$ES_CFG" && command -v python3 >/dev/null 2>&1; then
    TMP_CFG="/tmp/es_systems.unfuji.$$.cfg"
    python3 - "$ES_CFG" "$TMP_CFG" << 'PYEOF'
import re, sys, xml.etree.ElementTree as ET
src, dst = sys.argv[1], sys.argv[2]
with open(src, "r", encoding="utf-8") as f:
    text = f.read()
updated = re.sub(r"\s*<system>\s*<name>fujimonitor</name>.*?</system>\s*", "\n", text, flags=re.S)
ET.fromstring(updated)
with open(dst, "w", encoding="utf-8") as f:
    f.write(updated)
PYEOF
    $SUDO cp -f "$TMP_CFG" "$ES_CFG"
    rm -f "$TMP_CFG"
    echo "  Removed fujimonitor entry from ${ES_CFG}"
fi

THEME_DIR="/roms/themes/es-theme-RG3551V-RetroBenny-NesMini/fujimonitor"
if [ -d "$THEME_DIR" ]; then
    $SUDO rm -rf "$THEME_DIR"
    echo "  Removed ${THEME_DIR}"
fi

if [ "$KEEP_APP" -eq 0 ] && [ -d "$APP_DIR" ]; then
    rm -rf "$APP_DIR"
    echo "  Removed ${APP_DIR}"
fi

echo "Done! Restart EmulationStation (or reboot) to refresh the menu."
