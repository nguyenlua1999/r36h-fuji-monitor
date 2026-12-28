#!/bin/bash
#
# One-step installer for Fuji Monitor (R36H / dArkOSen / ArkOS, aarch64)
# Usage: bash install.sh [--no-home] [--restart-es]
#
set -euo pipefail

ADD_HOME=1
RESTART_ES=0
for arg in "$@"; do
    case "$arg" in
        --no-home)    ADD_HOME=0 ;;
        --restart-es) RESTART_ES=1 ;;
        -h|--help)
            echo "Usage: bash install.sh [--no-home] [--restart-es]"
            echo "  --no-home     Install to Tools/Ports only (do not edit es_systems.cfg)"
            echo "  --restart-es  Restart EmulationStation after installing"
            exit 0
            ;;
    esac
done

SRC_ROOT="$(cd "$(dirname "$0")" && pwd)"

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

echo "=== Installing Fuji Monitor ==="
echo "  User   : ${TARGET_USER}"
echo "  Target : ${APP_DIR}"

mkdir -p "${APP_DIR}/app" "${APP_DIR}/src"

# 1. Install prebuilt binary + source fallback
if [ -f "${SRC_ROOT}/fuji-monitor" ]; then
    cp -f "${SRC_ROOT}/fuji-monitor" "${APP_DIR}/fuji-monitor"
    chmod +x "${APP_DIR}/fuji-monitor"
fi
if [ -d "${SRC_ROOT}/src" ]; then
    cp -f "${SRC_ROOT}/src/"* "${APP_DIR}/src/"
fi

# 2. Verify prebuilt binary works on this OS/glibc; rebuild from bundled src if needed
NEEDS_BUILD=0
if [ -x "${APP_DIR}/fuji-monitor" ]; then
    echo "--- Checking prebuilt binary ---"
    if ! "${APP_DIR}/fuji-monitor" --self-test; then
        echo "Prebuilt binary self-test failed; attempting local build from bundled source..."
        NEEDS_BUILD=1
    fi
else
    echo "No prebuilt binary found; building from bundled source..."
    NEEDS_BUILD=1
fi

if [ "$NEEDS_BUILD" -eq 1 ]; then
    if command -v gcc >/dev/null 2>&1 && command -v make >/dev/null 2>&1 && [ -f "${APP_DIR}/src/Makefile" ]; then
        (cd "${APP_DIR}/src" && make clean && make)
        cp -f "${APP_DIR}/src/fuji-monitor" "${APP_DIR}/fuji-monitor"
        chmod +x "${APP_DIR}/fuji-monitor"
        "${APP_DIR}/fuji-monitor" --self-test
    else
        echo "ERROR: Cannot run prebuilt binary and gcc/make are not installed."
        echo "Please install build-essential and libsdl2-dev, then re-run install.sh."
        exit 1
    fi
fi

# 3. Install launcher & metadata
LAUNCHER_SRC="${SRC_ROOT}/Fuji Monitor.sh"
sed "s|^APP_DIR=.*|APP_DIR=\"${APP_DIR}\"|" "$LAUNCHER_SRC" > "${APP_DIR}/app/Fuji Monitor.sh"
chmod +x "${APP_DIR}/app/Fuji Monitor.sh"
[ -f "${SRC_ROOT}/gamelist.xml" ] && cp -f "${SRC_ROOT}/gamelist.xml" "${APP_DIR}/app/gamelist.xml"
[ -f "${SRC_ROOT}/theme/cover.png" ] && cp -f "${SRC_ROOT}/theme/cover.png" "${APP_DIR}/app/cover.png"

# Install to Options -> Tools if present
if [ -d "/opt/system/Tools" ]; then
    $SUDO cp -f "${APP_DIR}/app/Fuji Monitor.sh" "/opt/system/Tools/Fuji Monitor.sh"
    $SUDO chmod +x "/opt/system/Tools/Fuji Monitor.sh"
    echo "  Launcher -> /opt/system/Tools/Fuji Monitor.sh"
fi

# Install to Ports if present
for PORTS_DIR in /roms2/ports /roms/ports; do
    if [ -d "$PORTS_DIR" ]; then
        $SUDO cp -f "${APP_DIR}/app/Fuji Monitor.sh" "${PORTS_DIR}/Fuji Monitor.sh"
        $SUDO chmod +x "${PORTS_DIR}/Fuji Monitor.sh"
        echo "  Launcher -> ${PORTS_DIR}/Fuji Monitor.sh"
        break
    fi
done

# 4. Install udev rule for non-root Fujifilm USB PTP access (04cb)
if [ -f "${SRC_ROOT}/99-fujifilm-ptp.rules" ] && [ -d "/etc/udev/rules.d" ]; then
    $SUDO cp -f "${SRC_ROOT}/99-fujifilm-ptp.rules" /etc/udev/rules.d/99-fujifilm-ptp.rules
    $SUDO chmod 644 /etc/udev/rules.d/99-fujifilm-ptp.rules
    if command -v udevadm >/dev/null 2>&1; then
        $SUDO udevadm control --reload-rules || true
        $SUDO udevadm trigger || true
    fi
    echo "  udev rule -> /etc/udev/rules.d/99-fujifilm-ptp.rules"
fi

# 5. Optional EmulationStation home-screen carousel entry + matching theme art
ES_CFG="/etc/emulationstation/es_systems.cfg"
if [ "$ADD_HOME" -eq 1 ] && [ -f "$ES_CFG" ] && command -v python3 >/dev/null 2>&1; then
    if ! grep -q "<name>fujimonitor</name>" "$ES_CFG"; then
        if [ ! -f "${ES_CFG}.pre-fuji.bak" ]; then
            $SUDO cp -f "$ES_CFG" "${ES_CFG}.pre-fuji.bak"
            echo "  Backup   -> ${ES_CFG}.pre-fuji.bak"
        fi
        TMP_CFG="/tmp/es_systems.fuji.$$.cfg"
        python3 - "$ES_CFG" "$TMP_CFG" "${APP_DIR}/app/" << 'PYEOF'
import sys, xml.etree.ElementTree as ET
src, dst, app_path = sys.argv[1], sys.argv[2], sys.argv[3]
with open(src, "r", encoding="utf-8") as f:
    text = f.read()
entry = f"""\t<system>
\t\t<name>fujimonitor</name>
\t\t<fullname>Fuji Monitor</fullname>
\t\t<path>{app_path}</path>
\t\t<extension>.sh .SH</extension>
\t\t<command>bash %ROM%</command>
\t\t<platform>fujimonitor</platform>
\t\t<theme>fujimonitor</theme>
\t\t<manufacturer>Fujifilm</manufacturer>
\t\t<release>2026</release>
\t\t<hardware>utility</hardware>
\t</system>
"""
if "</systemList>" not in text:
    raise SystemExit("Invalid es_systems.cfg: missing </systemList>")
updated = text.replace("</systemList>", entry + "</systemList>", 1)
ET.fromstring(updated)
with open(dst, "w", encoding="utf-8") as f:
    f.write(updated)
PYEOF
        $SUDO cp -f "$TMP_CFG" "$ES_CFG"
        rm -f "$TMP_CFG"
        echo "  Home app -> added <name>fujimonitor</name> to ${ES_CFG}"
    else
        echo "  Home app -> already present in ${ES_CFG}"
    fi

    # Install matching theme art if RetroBenny theme is present
    THEME_DIR="/roms/themes/es-theme-RG3551V-RetroBenny-NesMini/fujimonitor"
    if [ -d "/roms/themes/es-theme-RG3551V-RetroBenny-NesMini" ] && [ -d "${SRC_ROOT}/theme" ]; then
        $SUDO mkdir -p "$THEME_DIR"
        for f in carousel_logo.png logo.png system_art.png menu_background.png style.xml; do
            [ -f "${SRC_ROOT}/theme/${f}" ] && $SUDO cp -f "${SRC_ROOT}/theme/${f}" "${THEME_DIR}/${f}"
        done
        echo "  Theme    -> ${THEME_DIR}"
    fi
fi

# Ensure ownership belongs to target user
if [ "$(id -u)" -eq 0 ] && [ "$TARGET_USER" != "root" ]; then
    chown -R "${TARGET_USER}:${TARGET_USER}" "${APP_DIR}" || true
fi

if [ "$RESTART_ES" -eq 1 ]; then
    ES_PID="$(pgrep -f '^/usr/bin/emulationstation/emulationstation$' || true)"
    if [ -n "$ES_PID" ]; then
        touch /tmp/es-restart
        kill -TERM $ES_PID || true
        echo "  EmulationStation restart requested."
    fi
fi

echo ""
echo "=== Fuji Monitor installed successfully! ==="
echo "Camera setup: POWER SUPPLY OFF / COMM ON  +  USB TETHER SHOOTING AUTO"
echo "Cable setup : R36H OTG port -> C-to-A OTG adapter -> A-to-C data cable"
echo "Launch from : Home Screen (Fuji Monitor), Options -> Tools, or Ports."
if [ "$RESTART_ES" -eq 0 ] && [ "$ADD_HOME" -eq 1 ]; then
    echo "Tip: Restart EmulationStation (or reboot) to see Fuji Monitor on the home carousel."
fi
