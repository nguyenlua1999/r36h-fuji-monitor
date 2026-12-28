# Fuji Monitor for R36H (`r36h-fuji-monitor`)

A lightweight native **C99 + `libusb-1.0` + `SDL2`** field monitor and USB PTP tether controller that turns an **R36H** handheld (`dArkOSen` / RK3326, `640×480` IPS LCD) into a compact monitor and remote controller for **Fujifilm** cameras over a single USB data connection.

No custom Linux kernel or HDMI capture card is required — it communicates directly with the camera using Fujifilm's **PTP (`04cb`, `USB TETHER SHOOTING AUTO`)** protocol.

> Detailed Vietnamese build logs and R36H hardware notes are available in [R36H-Camera-Monitor.md](./R36H-Camera-Monitor.md).

## Features (v14)

- **Full-screen Live View (`640×480` JPEG):** native 1:1 resolution on the R36H LCD at **~24 FPS** (`fetch 4–9 ms`, `decode 8–10 ms`, `LV_SIZE=3`), with `FILL ↔ FIT` toggle (`SELECT`) and optional display sharpening (`R2`: `S0 / S1 / S2`).
- **Two-way Exposure & White Balance Control:** Aperture (`0xD240`), Shutter Speed (`0xD241`, displayed cleanly as `1/50`, `1/60`, `1/80`), ISO (`0xD242`), and WB Mode (`0xD26C`).
- **Kelvin (`±100K`) & 2D WB Shift Grid:**
  - Press `B` on the `WB` card to open the visual WB sub-menu.
  - When in Kelvin mode (`K`, `0x8007`), adjust color temperature strictly in **`±100K`** steps (`2500K–10000K`) via D-Pad while automatically preserving your WB Shift `(R, B)` (works around X-S20 firmware resetting shift on `0xD26F` writes).
  - Move the **`19×19` 2D WB Shift** cursor (`R/C` and `B/A`, `-9..+9`) using the **Right Stick** (1 step per flick, gentle hold repeat). Press `Y` to reset to `(R0, B0)`.
- **Two-way REC Sync + Audio Chimes:** trigger recording with `A` (`0xD208` + `0x100E`), sync body-triggered REC via `0xD284` (with `0xD285` fallback for other bodies), and hear synthesized start/stop chimes through the R36H speaker.
- **Dual Battery Indicator:** top-right readout shows `R36:xx%` (voltage-calibrated `/tmp/battery.percent`, fallback sysfs) and `CAM:xx%` (`0x5001`, fallback Fujifilm `0xD36B`).
- **HUD Layout Rotation (`L1`) & Video Flip (`R1`):**
  - `L1` rotates **only the OSD/HUD** (`0° BOTTOM → 90° LEFT → 180° TOP → 270° RIGHT`) via offscreen target textures while keeping live video upright.
  - `R1` flips the live video (`NORMAL → MIRROR H → VERTICAL V → H+V 180°`) for selfie or inverted rig mounting.
- **Focus & Framing Tools:** Focus Peaking (`X`), Frame Guides (`Y`: `3x3`, `9:16`, `4:5`, `2.39:1`), and `1x / 2x / 3x` Zoom (`L2`) + Left Stick pan.
- **Camera CPU Relief & Smart Yield (`v14`):**
  - `FULL` mode paces at **`41 ms`** (`1000/24`, matching Fujifilm's native 24 FPS cadence) and uses **Smart Yield** to briefly ease down to ~14.5 FPS when the camera reports busy/slow frames, then automatically resumes 24 FPS.
  - Short-tap **`START`** manually cycles `FULL (24 FPS) → ECO (12 FPS) → LV PAUSED (CAM CTRL)` (pauses live view and halts PTP polling so camera body menus run at native speed).

## Tested & Compatible Cameras

Compatibility based on Fujifilm USB Tether PTP video support:

- **Full support:** `X-S20` *(hardware-tested on R36H)*, `X-H2S`, `X-H2`, `X-T5`, `X-M5`, `GFX100 II`, `GFX100S II`, `GFX100RF`, `GFX ETERNA`, `GFX ETERNA 55`.
- **Basic support:** `X-H1`, `X-T2/3/4`, `X-Pro2/3`, `X-S10`, `GFX100/100S/50SII/50R/50S`.
- **Untested:** `X-T1`.
- **Not supported (no USB tether movie control):** `X-T50`, `X-T30/II/III`, `X-T20/10/200/100`, `X-E1..5`, `X100/S/T/F/V/VI`, `X-A3/5/7`, `X-Pro1`, `XF10`, `X-S1`, `XQ2`, `X half`.

## Hardware & Camera Setup

### Wiring
- **R36H OTG port** (do not use the charging port) → **USB-C to USB-A OTG adapter** → **USB-A to USB-C data cable** → **Fujifilm camera**.  
  *(Direct C-to-C cabling did not enumerate as USB host on the tested R36H hardware.)*

### Fujifilm Camera Settings
1. `Network/USB Setting → USB Power Supply/Comm Setting` → **`POWER SUPPLY OFF / COMM ON`**
2. `Connection Mode` → **`USB TETHER SHOOTING AUTO`**

## Quick Install (Prebuilt Release for R36H)

Download from [GitHub Releases](https://github.com/nguyenlua1999/r36h-fuji-monitor/releases/latest):

### Option 1 — Copy Straight to SD Card `ports/` (No SSH)
1. Download **`fuji-monitor-v1.4.1-r36h-ports.zip`**.
2. Extract it straight into the **`ports/`** folder on your microSD card (`EASYROMS/ports/` or `ROMS/ports/`):
   ```text
   ports/
   ├── Fuji Monitor.sh
   └── fujimonitor/
   ```
3. Insert the SD card into your R36H, open **Ports**, and launch **Fuji Monitor**.  
   *(First launch automatically installs the Fujifilm USB udev rule and executes the binary from RAM so it works cleanly on FAT32/exFAT SD cards.)*

### Option 2 — Full Installer via SSH (Adds Home Screen Carousel Icon)
```bash
wget -O /tmp/fuji-monitor.tar.gz https://github.com/nguyenlua1999/r36h-fuji-monitor/releases/download/v1.4.1/fuji-monitor-v1.4.1-r36h-aarch64.tar.gz
tar -xzf /tmp/fuji-monitor.tar.gz -C /tmp
bash /tmp/fuji-monitor-v1.4.1-r36h-aarch64/install.sh --restart-es
```

Pass `--no-home` to skip editing `es_systems.cfg`. To uninstall: `bash /tmp/fuji-monitor-v1.4.1-r36h-aarch64/uninstall.sh`.

## Build & Install Manually on R36H (`dArkOSen`)

Dependencies already present on standard `dArkOSen` images: `gcc`, `make`, `pkg-config`, `libusb-1.0.so.0`, `libSDL2-2.0.so`, `libSDL2_image-2.0.so.0` (`libusb` and `libSDL2_image` are loaded dynamically at runtime via `dlopen`).

1. **Allow non-root USB access to Fujifilm PTP devices** (`/etc/udev/rules.d/99-fujifilm-ptp.rules`):
   ```udev
   SUBSYSTEM=="usb", ATTR{idVendor}=="04cb", MODE="0666"
   ```
   Reload rules:
   ```bash
   sudo udevadm control --reload-rules && sudo udevadm trigger
   ```

2. **Build & self-test:**
   ```bash
   cd r36h-fuji-monitor
   make
   ./fuji-monitor --self-test
   ```

3. **Run (or deploy via launcher script):**
   Copy the binary to `/home/ark/fuji-monitor/fuji-monitor` and run [Fuji X-S20 Monitor.sh](./r36h-fuji-monitor/Fuji%20X-S20%20Monitor.sh) (logs are written to `/home/ark/fuji_monitor.log`).

## Button Mapping

| R36H Control | Main View | WB Sub-menu (`K` / 2D Shift Grid) |
|---|---|---|
| `D-Pad Left / Right` | Select `F / SS / ISO / WB` | If mode is `K`: step `±100K` |
| `D-Pad Up / Down` | Increase / decrease value | If mode is `K`: step `±100K` |
| `Right Stick` | — | Move **WB Shift (`R/C`, `B/A`)** 1 step per flick |
| `L1` | Rotate **HUD layout** (`0° → 90° → 180° → 270°`) | Rotate **HUD layout** |
| `R1` | **Flip video** (`NORMAL → H → V → H+V`) | **Flip video** |
| `A` | **Start / Stop REC** | **REC** |
| `B` | On `WB`: open WB menu; otherwise: sync props | **Save & close WB menu** |
| `X` | Toggle **Focus Peaking** | Focus Peaking |
| `Y` | Cycle **Frame Guides** (`OFF / 3x3 / 9:16 / 4:5 / 2.39`) | **Reset Shift to `(R0, B0)`** |
| `L2` | Zoom `1x → 2x → 3x` | Zoom |
| `R2` | Toggle `LV_QUAL` / Display Sharpen (`S0 / S1 / S2`) | Sharpen |
| `START` (tap) | Cycle `FULL (24 FPS) → ECO (12 FPS) → LV PAUSED (CAM CTRL)` | Cycle LV mode |
| `SELECT` (tap) | Toggle `FILL ↔ FIT` | `FILL ↔ FIT` |
| `Left Stick` | Pan when zoomed | Pan when zoomed |
| `SELECT + START` | Quit safely | Quit safely |

## Project Structure

```text
.
├── r36h-fuji-monitor/
│   ├── main.c                  # SDL2 UI, HUD rotation, audio chimes, Smart Yield worker
│   ├── ptp_fuji.c              # Fujifilm USB PTP protocol client (libusb dlopen)
│   ├── ptp_fuji.h              # Public camera/property structs and API
│   ├── font8x8.h               # Embedded 8x8 ASCII bitmap font
│   ├── Makefile                # C99 build configuration
│   └── Fuji X-S20 Monitor.sh   # Handheld launcher script
├── R36H-Camera-Monitor.md      # Detailed engineering notes (Vietnamese)
└── README.md
```

## Notes

- Built for hobbyist field monitoring; USB Tether Live View is limited to ~24 FPS `640×480` JPEG by camera firmware.
- For zero camera CPU overhead and 1080p/60 FPS preview, an HDMI capture card path requires a kernel with `uvcvideo` enabled (and forfeits USB camera control).
