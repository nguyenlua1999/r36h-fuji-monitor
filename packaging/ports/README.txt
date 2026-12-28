Fuji Monitor — SD Card Drop-in Port for R36H (dArkOSen / ArkOS)
================================================================

HOW TO INSTALL (NO SSH REQUIRED)
--------------------------------
1. Extract this ZIP directly into your SD card's "ports/" folder
   (for example: EASYROMS/ports/ or ROMS/ports/ or /roms2/ports/).
   You should end up with:
       ports/Fuji Monitor.sh
       ports/fujimonitor/fuji-monitor
       ports/fujimonitor/99-fujifilm-ptp.rules
       ports/fujimonitor/cover.png
       ports/fujimonitor/src/...
2. Put the SD card back in your R36H and power it on.
3. Open "Ports" -> launch "Fuji Monitor".
   (On first run, the script automatically installs the USB udev rule for
    Fujifilm cameras and sets execute permissions via RAM.)

CAMERA SETUP
------------
1. Network/USB Setting -> USB Power Supply/Comm Setting -> POWER SUPPLY OFF / COMM ON
2. Connection Mode -> USB TETHER SHOOTING AUTO
3. Connect: R36H OTG port -> USB-C-to-A OTG adapter -> USB-A-to-C data cable

QUICK CONTROLS
--------------
- D-Pad L/R      : Select F / SS / ISO / WB
- D-Pad U/D      : Change value
- A              : Start / Stop REC
- B              : On WB card -> open Kelvin (+-100K) & 2D WB Shift menu
- Right Stick    : Move WB Shift grid (1 step per flick)
- X              : Focus Peaking
- Y              : Frame Guides (or reset WB Shift inside WB menu)
- L1             : Rotate HUD layout (0 / 90 / 180 / 270)
- R1             : Flip video (Normal / H / V / H+V)
- L2             : Zoom (1x / 2x / 3x) + Left Stick pan
- R2             : Toggle LV_QUAL / Display Sharpen (S0 / S1 / S2)
- START (tap)    : Cycle FULL (24fps) -> ECO (12fps) -> LV PAUSED (CAM CTRL)
- SELECT (tap)   : Toggle FILL / FIT
- SELECT + START : Exit
