# R36H Camera Monitor – Fujifilm X-S20

**Ngày cập nhật:** 27/12/2026  
**Trạng thái:** `Fuji Monitor` (`r36h-fuji-monitor`) **v14** đã triển khai lên R36H và **đưa ra màn hình chính EmulationStation** (UI 100% tiếng Anh): Live View `640×480` full màn hình ở **24 FPS** khớp chuẩn `41 ms` (`S0/S1/S2` sharpen), **Smart Yield tự nhường CPU khi thân máy bận**, giảm 50% REC poll (chỉ giữ `0xD284`), dial sync `500 ms`, **chế độ thủ công bằng `START` (`FULL 24fps → ECO 12fps → PAUSE LV / CAM CTRL`)**, pin kép **R36H + Camera (`0xD36B`)**, Kelvin bước **100K** (`2500–10000K`) tự giữ nguyên **WB Shift**, **bảng ô màu 2D WB Shift điều khiển bằng Analog phải**, đồng bộ REC 2 chiều + **âm báo REC**, xoay layout HUD (`L1`) & flip hình (`R1`).

## 1. Mục tiêu

Tái sử dụng máy chơi game R36H thành một chiếc field monitor DIY cho Fujifilm X-S20, ưu tiên kết nối **chỉ bằng một sợi USB-C to USB-C**, không cần micro HDMI hay capture card. Nếu khả thi, mở rộng thành bộ điều khiển camera với các nút bấm vật lý.

Ứng dụng chính: quay sản phẩm, overhead rig, quay ở góc khó quan sát, kiểm tra bố cục và lấy nét.

## 2. Thiết bị hiện có

- Fujifilm X-S20.
- R36H: RK3326, ARM Cortex-A35 4 nhân, RAM khoảng 1 GB, LCD IPS 3,5 inch 640 × 480 (4:3), pin khoảng 3.000 mAh, 2 khe microSD, USB-C OTG và cổng sạc riêng.
- USB Wi-Fi dongle cho R36H.
- HDMI capture card nhỏ gọn, đầu USB-C; cần xác nhận hỗ trợ UVC.
- Một APK Android đã dùng để xem hình từ máy ảnh qua USB-C; cần xác định tên app và giao thức thực tế.
- Máy tính Windows để debug qua SSH và build phần mềm.
- Máy in 3D Bambu Lab để thiết kế giá gắn monitor sau khi prototype hoạt động.

> **Thông số thực tế đã xác nhận qua SSH trên máy R36H:**  
> - **OS / Firmware:** `dArkOSen (10152026)`, Debian GNU/Linux 13 (`trixie`), `aarch64`  
> - **Kernel:** `4.4.189 #1 SMP Thu Oct 1 02:03:12 UTC 2026 aarch64` (driver USB host `dwc2`, **không có** `uvcvideo` / `videodev` / `/dev/video*`)  
> - **Board / DTB:** `HL-R36H-V21 2024-11-18` (`/boot/rk3326-r36h-linux.dtb`)  
> - **CPU / RAM / Màn hình:** 4× Cortex-A35 (`1008–1512 MHz`), `895 MiB` RAM (`625 MiB` khả dụng), LCD `640×480` (4:3)  
> - **Lưu trữ:** `/` `11 GB` (còn trống `2.1 GB`), `/roms` `48 GB` (còn trống `47 GB`), `/roms2` `60 GB` (chứa `Ports`)  
> - **Thư viện sẵn có:** `libusb-1.0.so.0`, `libSDL2-2.0.so`, `libSDL2_image-2.0.so.0` (`2.8.8`), `libjpeg.so.8/62`, `libGLESv2/v3`, `libdrm`, `ffmpeg`/`ffplay`, `gcc`, `make`, `python3`  
> - **Wi-Fi dongle:** Realtek `RTL8188ETV` (`0bda:0179`)  
> - **HDMI Capture Card:** `MacroSilicon MS2109` (`534d:2109`, UVC `class=0e` + Audio + HID, `480 Mbps`, `500 mA`)  
> - **Cảnh báo:** `dmesg` có ghi nhận `BTRFS warning (device mmcblk0p2): csum failed` — cần **sao lưu thẻ microSD hệ thống** sớm.

## 3. Kiến trúc kết nối

### A. USB-C trực tiếp – USB Webcam / UVC

```text
Fujifilm X-S20 → USB-C data → USB OTG R36H → UVC/V4L2 → decoder → SDL2 → LCD
```

**Đây là phương án được thử đầu tiên:** tối giản phần cứng, không cần capture card. X-S20 có chế độ USB Webcam chính thức.

Thiết lập trên X-S20:

1. Network/USB Setting → USB Power Supply/Comm Setting → `POWER SUPPLY OFF/COMM ON`.
2. Connection Mode → `USB WEBCAM`.
3. Cắm cáp USB-C có truyền dữ liệu vào cổng OTG của R36H, không cắm cổng sạc.
4. Bật camera, kiểm tra Linux nhận thiết bị và định dạng video.

Nếu kết nối C-to-C không nhận, thử adapter OTG USB-A + cáp data để xác định vấn đề USB host/role.

**Giới hạn cần xác minh:** kernel R36H có UVC/V4L2 hay không, chế độ quay vào SD đồng thời, độ phân giải và FPS thực tế, độ trễ, khả năng cấp nguồn.

### B. USB-C trực tiếp – USB Tether Shooting / PTP

```text
Fujifilm X-S20 ⇄ USB-C data ⇄ R36H ⇄ libusb / PTP client ⇄ live view + camera controls
```

Thiết lập X-S20:

1. USB Power Supply/Comm Setting → `POWER SUPPLY OFF/COMM ON`.
2. Connection Mode → `USB TETHER SHOOTING AUTO`.
3. Kết nối vào R36H và thử nhận diện PTP.

Đây là hướng nâng cấp hấp dẫn vì có khả năng nhận live view và gửi lệnh điều khiển máy ảnh theo giao thức tương thích. `USB TETHER SHOOTING AUTO` được ưu tiên hơn `FIXED` khi thử nghiệm để máy ảnh có thể trở về hoạt động bình thường khi tháo thiết bị. Kiểm tra riêng việc ghi hình/ảnh vào SD khi tether.

**Lưu ý:** Chưa xác minh libgphoto2 hỗ trợ đầy đủ live view trên X-S20. Một số thao tác PTP được hỗ trợ trên các máy Fuji, nhưng không đồng nghĩa mọi chức năng của X-S20 đều hoạt động. USB tether shooting của Fujifilm khác với USB tethering chia sẻ mạng của Android.

### C. Micro HDMI → Capture Card UVC

```text
X-S20 → micro HDMI → HDMI capture card USB-C → OTG R36H → V4L2 → decoder → LCD
```

Đây là đường dự phòng và đối chứng, thuận lợi cho việc vừa quay nội bộ vừa theo dõi HDMI.

- Bật/tắt `HDMI OUTPUT INFO DISPLAY` tùy muốn clean feed hay có thông số camera.
- Tắt RAW HDMI nếu không cần; chọn chế độ output tương thích capture card.
- Ưu tiên nguồn tín hiệu 720p/1080p và chọn định dạng capture mà R36H có thể giải mã ổn định.
- R36H chỉ cần hiển thị, không cần ghi video vào microSD của R36H.

### D. Wireless monitor – mở rộng về sau

Có thể nghiên cứu live view qua Wi-Fi hoặc PC làm trung gian. Không mặc định XApp cung cấp URL video chuẩn mà Linux có thể mở ngay. Chưa phải mục tiêu của bản đầu.

## 4. So sánh phương án

| Tiêu chí | USB Webcam (UVC) | USB Tether (PTP) | HDMI Capture (UVC) |
|---|---|---|---|
| Phần cứng | 1 cáp C-to-C | 1 cáp C-to-C | Cáp HDMI + capture |
| Độ gọn | Rất cao | Rất cao | Trung bình |
| Điều khiển camera | Hạn chế/phụ thuộc | Tiềm năng cao | Không trực tiếp |
| Phần mềm | Driver UVC + video player | PTP client tương thích | Driver UVC + video player |
| Quay SD đồng thời | Chưa xác minh | Chưa xác minh | Có, ở chế độ HDMI phù hợp |
| Độ trễ/FPS thực tế | Chưa đo | Chưa đo | Chưa đo |
| Ưu tiên | 1 – thử ngay | 2 – nghiên cứu | 3 – phương án dự phòng |

Không thể kết luận USB-C chắc chắn ít trễ hơn HDMI capture chỉ dựa vào số lượng kết nối. Cần đo toàn bộ pipeline camera → dữ liệu → giải mã → LCD.

## 5. Dự án mã nguồn mở tham khảo

### R36S-Camera

- GitHub: https://github.com/therooftopprinz/R36S-Camera
- Dự án C/SDL2 cho RK3326, sử dụng V4L2 để nhận webcam UVC, giải mã MJPEG, hiển thị live preview và có khả năng ghi H.264 bằng Rockchip MPP.
- Tác giả có báo cáo thử nghiệm khoảng 30 FPS ở 1080p với pipeline tối ưu. Đây không phải kết quả đo trên R36H + X-S20.
- Dự án cho biết kernel dArkOS mặc định thiếu UVC/V4L2 và cung cấp cấu hình, hướng dẫn xây dựng kernel hỗ trợ USB camera.
- Không mặc định mã nguồn chạy ngay trên mọi phiên bản R36H; cần kiểm tra ABI, thư viện, DTB/panel và input mapping.
- Có thể dùng làm nền để bỏ chức năng recording, tập trung giảm độ trễ và bổ sung công cụ monitor.

Các tài liệu liên quan:

- ArkOS R3XS: https://github.com/AeolusUX/ArkOS-R3XS
- R36S Programming (SDL): https://github.com/dov/r36s-programming
- libgphoto2 supported cameras: https://gphoto.sourceforge.io/proj/libgphoto2/support.php
- R36H hardware/firmware: https://handhelds.wiki/R36H

## 6. Kiểm tra APK Android (`XControl`)

Đã kéo bộ 4 split APK của **XControl** (`vn.tuanden.xcontrol` v2.5, `versionCode=11`, `minSdk=26`, `targetSdk=36`, `arm64-v8a`) từ điện thoại Redmi 8A về cục bộ (không đưa vào repo GitHub) và phân tích manifest, thư viện native, bytecode `classes.dex`.

- **Có chạy trực tiếp APK trên R36H được không?** **Không.** App viết bằng Kotlin/Jetpack Compose, phụ thuộc Android `UsbManager` / `BitmapFactory` / `GLSurfaceView` (GLES 3.0 bắt buộc) và có `com.pairip.licensecheck` + Google Play Billing (`vn.tuanden.xcontrol.pro`). Thư viện `.so` duy nhất là `libandroidx.graphics.path.so` (`10 KB`, phục vụ vẽ path của Compose) — không có `libusb`/`libuvc`/SDK độc quyền Fujifilm.
- **Giao thức XControl thực tế dùng:** **PTP chuẩn (ISO 15740) qua USB Host `class=06`** (vendor filter `1227` = `0x04CB` FUJIFILM), **không dùng UVC**. Ngoài ra có Wi-Fi Tether (`DISCOVERY * HTTP/1.1` / `SERVICE: PCSS/1.0`, UDP broadcast `51562`, TCP listen `51560`).
- **Chế độ X-S20:** **`USB TETHER SHOOTING AUTO`**. Trong bảng model (`LP2/D0`), `"XS20"` thuộc nhóm máy đời mới hỗ trợ điều khiển quay phim qua USB.
- **Các lệnh & property chính đã xác minh:**
  - Live View: `0x101C` (`InitiateOpenCapture`), `0x1018` (`TerminateOpenCapture`), `0x1009` (`GetObject` handle `0x80000001`, fallback `0x1008` + `0x1009`), quét marker JPEG `0xFF 0xD8`.
  - Session / Priority: `0x1002` (`OpenSession`), `0xD207` (`PriorityMode = 2` khi điều khiển, trả về `1` khi thoát).
  - Phơi sáng / WB: `0x5007`/`0xD240`/`0xD218` (Khẩu), `0x500D`/`0xD241` (Tốc), `0x500F`/`0xD242`/`0xD02B` (ISO), `0x5005`/`0xD26C` (WB).
  - Quay phim: `0xD208` (`0x0804` / `0x0800` bắt đầu, `0x0080` dừng) kết hợp `0x100E` (`InitiateCapture`), hoặc `0x9020`/`0x9021` nếu firmware hỗ trợ.

Checklist:

- [x] Tên app + phiên bản: `XControl` (`vn.tuanden.xcontrol`) v2.5 (`versionCode=11`).
- [x] Chế độ X-S20 khi app hoạt động: `USB TETHER SHOOTING AUTO` (hoặc Wi-Fi Tether).
- [x] Tính năng: Live View + điều khiển tốc, khẩu, ISO, WB, giả lập phim, AF/chụp/quay, peaking, zebra, false color, histogram/waveform/vectorscope/parade, LUT `.cube`, RTMP/RTMPS livestream.
- [x] Bật monitor trên R36H và bấm REC trên R36H: đã xác nhận bắt đầu/dừng quay mượt (`0xD208` + `0x100E`), Live View chạy liên tục **23–24.5 FPS**.
- [ ] Kiểm thử v4: đồng bộ REC khi bấm trực tiếp trên thân máy X-S20 (`0xD284` / `0xD285`) và chỉnh Kelvin / WB Shift R-B (`0xD26F`, `0xD26D`, `0xD26E`).
- [x] Giao thức xác định: **PTP (ISO 15740) qua `libusb`**.
- [x] Triển khai client Linux riêng: **`r36h-fuji-monitor`** (C99 + `libusb-1.0` + `SDL2` + `SDL2_image`).

## 7. Kiểm tra R36H qua SSH

Sao lưu toàn bộ thẻ hệ thống gốc trước khi chỉnh firmware/kernel. Nếu có thể, sử dụng microSD riêng cho bản thử nghiệm. Không cập nhật toàn bộ hệ điều hành hoặc flash kernel khi chưa xác định đúng board/panel.

Nếu đang chạy ArkOS: kết nối Wi-Fi, bật Remote Services từ Options, xem Network Info để lấy IP, sau đó kết nối từ PowerShell:

```bash
ssh ark@<IP_R36H>
```

Thông tin đăng nhập tùy firmware. ArkOS tiêu chuẩn thường dùng `ark` mặc định; nên đổi mật khẩu mặc định và chỉ dùng SSH trên mạng tin cậy.

Kiểm tra hệ thống:

```bash
uname -a
uname -m
cat /etc/os-release
free -h
lsusb
ls -l /dev/video* 2>/dev/null
ls -l /dev/input/
ls -l /dev/fb* 2>/dev/null
```

Kiểm tra cấu hình kernel (nếu firmware có `/proc/config.gz`):

```bash
zcat /proc/config.gz | grep -E 'CONFIG_USB_VIDEO_CLASS|CONFIG_VIDEO_DEV|CONFIG_MEDIA_SUPPORT'
```

Nếu `/proc/config.gz` không tồn tại, chưa thể kết luận driver không được hỗ trợ. Kiểm tra tiếp kernel/modules và nhật ký USB.

Cắm từng nguồn video rồi kiểm tra:

```bash
lsusb
ls -l /dev/video* 2>/dev/null
sudo dmesg | tail -n 60
```

Nếu firmware có `v4l2-ctl`, xác minh thiết bị video và format thực tế:

```bash
v4l2-ctl --list-devices
v4l2-ctl --list-formats-ext -d /dev/video0
```

Dùng đúng node video từ kết quả `--list-devices`, không mặc định luôn là `/dev/video0`.

Đối với PTP, nếu đã có `gphoto2`:

```bash
gphoto2 --auto-detect
gphoto2 --summary
```

Không có nhận diện PTP không đồng nghĩa camera hỏng; có thể do phiên bản thư viện, chế độ kết nối hoặc USB role.

**Giải pháp debug:** Wi-Fi dongle và capture/camera cùng dùng cổng OTG dữ liệu. Nếu cần dùng đồng thời, thử USB hub có khả năng hoạt động với R36H, ưu tiên hub cấp nguồn riêng khi cần. Nếu không có hub, dùng script ghi kết quả vào microSD rồi cắm thiết bị và đọc lại log sau.

## 8. Thiết kế phần mềm monitor

### v14 (`Fuji Monitor` — `r36h-fuji-monitor`)

Mã nguồn lưu tại [r36h-fuji-monitor](./r36h-fuji-monitor) và biên dịch trực tiếp trên R36H tại `/home/ark/fuji-monitor/fuji-monitor` (UI 100% tiếng Anh):

- [x] **Tối ưu chế độ `FULL` v14 (giảm lag thân máy mà vẫn 24 FPS):**
  - Nhịp khung `FULL`: **`41 ms`** (`1000/24`, khớp tốc độ thực tế của X-S20 và XControl, thay vì `30 ms` gây spam `empty`).
  - **Smart Yield tự động:** khi `lv_empty_streak >= 2`, `fetch_ms >= 35 ms`, hoặc 2 lần `fetch_ms >= 22 ms`, tự giãn nhịp xuống `68 ms` (~14.5 FPS) + backoff `24→36 ms` trong `1.5 s` rồi tự hồi về `24 FPS`.
  - **Cắt 50% REC poll:** sau lần đầu xác nhận `0xD284` hoạt động, bỏ poll `0xD285` (giữ làm fallback cho dòng máy khác), giãn `750 ms → 1200 ms`, bắt dừng tức thì nếu `0xD284` quay về nhỏ hơn.
  - **Giãn Dial sync:** `300 ms → 500 ms` khi đóng menu WB (giữ `300 ms` khi đang mở menu WB), hoãn battery poll trong lúc Smart Yield.

- [x] **App riêng ngay ngoài màn hình chính EmulationStation** (`fujimonitor` / **`Fuji Monitor`**, launcher `Fuji Monitor.sh` kèm bộ theme art đồng bộ `es-theme-RG3551V-RetroBenny-NesMini`).
- [x] Kết nối tự động `04cb:02f7` qua `libusb-1.0` (không cần `sudo` nhờ udev rule `/etc/udev/rules.d/99-fujifilm-ptp.rules`).
- [x] Live View JPEG **640×480 full màn hình (`FILL ↔ FIT` bằng `SELECT`)**, đạt **23–24.5 FPS** (`fetch 4–9 ms`, `decode 8–10 ms`, `LV_SIZE=3`, `LV_QUAL=2`), kèm **bộ lọc tăng nét nhẹ (`R2`: `S0 / S1 / S2`)** — tự tránh lỗi `0xA002` khi X-S20 MOVIE mode khóa `LV_QUAL=2`.
- [x] **Giảm lag thân máy ảnh bằng nút `START` (nhấn ngắn):** xoay vòng **`FULL (24 FPS)` → `ECO (12 FPS, giảm ~50% tải USB/JPEG)` → `LV PAUSED / CAM CTRL` (gửi `0x1018` và ngưng toàn bộ polling PTP để thân máy X-S20 mượt 100%)**.
- [x] **Hiển thị pin kép góc trên phải:** `R36:xx% | CAM:xx%` — R36H đọc `/tmp/battery.percent` (`BatteryPlus`, khớp màn hình chính dArkOSen), Camera đọc `0x5001` fallback **`0xD36B` (`PTP_DTC_STR`, ví dụ `'72,0,0'` → `72%`)**.
- [x] Đồng bộ 2 chiều **Khẩu (`0xD240`)**, **Tốc (`0xD241`, số nguyên `1/50`, `1/60`, `1/80`)**, **ISO (`0xD242`)**, **WB (`0xD26C`)** (pacing `300 ms`, chỉ poll khi cần để giảm tải CPU camera).
- [x] **Menu WB nâng cao kiểu Fujifilm** (chọn ô `WB` + bấm `B`):
  - Nếu đang ở chế độ `K` (`0x8007`): hiện thanh **Kelvin (`2500K – 10000K`, bước đúng `±100K` bằng D-Pad)** + **bảng ô màu 2D WB Shift**; tự lưu và ghi trả lại `(R, B)` ngay sau khi đổi Kelvin để chống firmware X-S20 tự reset Shift về `0`.
  - Nếu ở mode WB khác: mở thẳng **bảng ô màu 2D WB Shift (`19×19`, `R/C` và `B/A`)**.
  - Điều khiển chấm WB Shift bằng **Analog phải** (gạt 1 cái = 1 bước, giữ >450 ms lặp mỗi 220 ms, không bật lại về `0`); bấm `Y` reset về `(R0, B0)`, `B` lưu & đóng.
- [x] **Đồng bộ REC 2 chiều** (`0xD208` + `0x100E` phát lệnh; `0xD284` elapsed & `0xD285` remaining đồng bộ bấm trên thân máy, grace period `5.5 s` tránh báo dừng giả) + **âm báo REC tổng hợp bằng SDL2 Audio** (bắt đầu: đi lên `1046→1568 Hz`, dừng: đi xuống `1318→880 Hz`).
- [x] **Xoay layout HUD (`L1`)**: chỉ xoay bộ thẻ thông số/thanh dưới/overlay (`BOTTOM 0° → LEFT 90° → TOP 180° → RIGHT 270°`) qua offscreen target texture (`640×480` / `480×640`), giữ nguyên hình live view thẳng.
- [x] **Flip màn hình (`R1`)**: xoay chiều hình live view (`NORMAL → MIRROR H → VERTICAL V → H+V 180°`) cho quay selfie / rig ngược.
- [x] Zoom `1x`/`2x`/`3x` (`L2`) + Analog trái pan, Focus peaking (`X`), Frame guide (`Y`), tự kết nối lại, ghi log `/home/ark/fuji_monitor.log`.

**Dòng máy Fujifilm tương thích (theo bảng `LP2/D0;` của XControl):**
- **Đầy đủ (FULL):** `X-S20` *(đã kiểm thử thực tế)*, `X-H2S`, `X-H2`, `X-T5`, `X-M5`, `GFX100 II`, `GFX100S II`, `GFX100RF`, `GFX ETERNA`, `GFX ETERNA 55`.
- **Cơ bản (BASIC):** `X-H1`, `X-T2/3/4`, `X-Pro2/3`, `X-S10`, `GFX100/100S/50SII/50R/50S`.
- **Chưa kiểm thử:** `X-T1`.
- **Không hỗ trợ Tether PTP quay phim:** `X-T50`, `X-T30/II/III`, `X-T20/10/200/100`, `X-E1..5`, `X100/S/T/F/V/VI`, `X-A3/5/7`, `X-Pro1`, `XF10`, `X-S1`, `XQ2`, `X half`.

Launcher có mặt ở **màn hình chính (`Fuji Monitor`)**, **`/opt/system/Tools/Fuji Monitor.sh`**, và **`/roms2/ports/Fuji Monitor.sh`**.

### Mapping nút thực tế (v13)

| Nút R36H | Màn hình chính | Menu WB (`K` / `Bảng ô 2D Shift`) |
|---|---|---|
| `D-Pad Trái/Phải` | Chọn ô **F / SS / ISO / WB** | Nếu mode `K`: chỉnh **±100K** |
| `D-Pad Lên/Xuống` | Tăng / giảm giá trị | Nếu mode `K`: chỉnh **±100K** |
| `Analog phải` | — | Di chuyển chấm **WB Shift (`R/C`, `B/A`)** 1 bước/gạt |
| `L1` | Xoay **layout HUD** (`0° → 90° → 180° → 270°`) | Xoay **layout HUD** |
| `R1` | **Flip video** (`NORMAL → H → V → H+V`) | **Flip video** |
| `A` | **Bắt đầu / Dừng quay (REC)** | **REC** |
| `B` | Trên `WB`: **Mở menu WB**; ô khác: **Sync** | **Lưu & đóng menu WB** |
| `X` | Bật/tắt **Focus peaking** | Focus peaking |
| `Y` | Đổi **Frame guide** (`OFF / 3x3 / 9:16 / 4:5 / 2.39`) | **Reset Shift về `(R0, B0)`** |
| `L2` | Zoom `1x → 2x → 3x` | Zoom |
| `R2` | Đổi **LV_QUAL hợp lệ** / độ nét (`S0 / S1 / S2`) | Độ nét |
| `START` (nhấn ngắn) | **Giảm tải camera:** `FULL (24fps) → ECO (12fps) → PAUSE LV (CAM CTRL)` | Chuyển chế độ Live View |
| `SELECT` (nhấn ngắn) | Đổi **FILL ↔ FIT** | FILL ↔ FIT |
| `Analog trái` | Di chuyển vùng xem khi zoom | Pan zoom |
| `Select + Start` | Thoát an toàn | Thoát an toàn |

### Bản nâng cấp

- Focus peaking, zebra, histogram, waveform, false color.
- LUT preview F-Log/F-Log2 (chỉ nếu pipeline xử lý màu và hiệu năng đáp ứng).
- Anamorphic desqueeze.
- Frame guide 9:16, 4:5, 1:1, 2.39:1.
- Freeze frame, onion-skin/reference overlay để lặp bố cục khi quay.
- Tùy chỉnh shortcut.
- Điều khiển camera và đọc thông số nếu PTP hỗ trợ.

### Mapping nút dự kiến

| Nút | Chức năng |
|---|---|
| A | Focus peaking on/off |
| B | Zebra on/off |
| X | False color |
| Y | LUT preview |
| Analog trái | Di chuyển vùng zoom |
| Analog phải | Thay đổi mức zoom |
| L1/R1 | Chọn frame guide |
| L2/R2 | Độ sáng màn hình |
| Select | Freeze frame |
| Start | Menu |

Dùng SDL2/C hoặc thư viện giải mã phù hợp để giảm overhead. Ưu tiên pipeline preview-only và queue ngắn để tránh hình ảnh bị trễ tăng dần. Không thêm tính năng nặng trước khi benchmark phiên bản cơ bản.

## 9. Màn hình, chất lượng và hiệu năng

- LCD 640 × 480 (4:3). Hình 16:9 giữ tỷ lệ sẽ là 640 × 360, với 60 pixel viền đen ở trên và dưới.
- Đường chéo vùng hình 16:9 khoảng 3,21 inch trên LCD 3,5 inch.
- Mục tiêu thử nghiệm ban đầu: 720p/1080p input, 30 FPS preview khi phần cứng và định dạng nguồn đáp ứng. Có thể giảm độ phân giải/FPS nếu cần.
- Preview không phải video gốc; chất lượng hình bị giới hạn bởi tín hiệu truyền, LCD và pipeline giải mã.
- Không dùng để đánh giá màu chuyên nghiệp hoặc lấy nét chuyển động nhanh cho đến khi đo độ trễ và kiểm chứng chất lượng hiển thị.
- Đo độ trễ bằng cách quay đồng thời màn hình X-S20 và R36H với một đồng hồ hoặc sự kiện hình ảnh thay đổi nhanh, rồi đếm số frame chênh lệch.

## 10. Bảng test thực tế

| Test | USB Webcam (`04cb:02f6`) | USB Tether PTP (`04cb:02f7`) | HDMI Capture MS2109 (`534d:2109`) |
|---|---|---|---|
| Nhận thiết bị USB | ✅ `480M`, `124mA` Self-Powered | ✅ `480M`, `100mA` Self-Powered | ✅ `480M`, `500mA` Bus-Powered |
| Driver / Giao thức | ⚠️ UVC (`class=0e`) — thiếu `uvcvideo` trong kernel | ✅ PTP (`class=06`) — `GetDeviceInfo (0x1001)` OK (`789B`, `0x2001`), 23 ops, ≥256 props | ⚠️ UVC (`class=0e`) — thiếu `uvcvideo` trong kernel |
| Định dạng nguồn | MJPEG `1080p` / `4K` (24–60fps, UVC Bulk) + Audio 48kHz/24-bit | JPEG Live View (`0x101C` + `0x1009` handle `0x80000001`) | UVC Video + Audio + HID |
| Kết nối vật lý | Qua adapter OTG C→A + cáp A→C data | Qua adapter OTG C→A + cáp A→C data *(cắm thẳng C-to-C không nhận)* | Cắm trực tiếp |
| Live view thực tế | Chưa có driver UVC | ✅ Đã chạy ổn định (`640×480` full màn hình, `0x1009+0x100B`) | Chưa có driver UVC |
| FPS preview | — | ✅ **23–24.5 FPS** (`Q=2 Normal`, `16–31 KB`, `fetch 4–9 ms`, `decode 8–10 ms`) | — |
| Độ trễ (ms) | — | Fetch `4–9 ms` + Decode `8–10 ms` (~15 ms pipeline R36H) | — |
| Quay nội bộ vào SD | — | ✅ Nút `A` quay/dừng OK; v4 bổ sung đồng bộ REC khi bấm trên thân máy (`0xD284`/`0xD285`) | — |
| Ổn định 30 phút | — | Chờ test | — |

## 11. Thiết kế cơ khí sau khi prototype chạy ổn

Tự thiết kế và in 3D cradle cho R36H với cold shoe hoặc NATO rail tùy rig; chừa cổng OTG, cổng sạc, khe thẻ, phím vật lý và thoát nhiệt. Có thể thêm strain relief giữ cáp để giảm lực tác động lên cổng camera. Đo kích thước và xác nhận vị trí lắp thực tế trước khi thiết kế CAD.

## 12. Các bước tiếp theo

1. **Sao lưu thẻ microSD hệ thống của R36H** (do `dmesg` có cảnh báo `BTRFS csum failed` trên `/dev/mmcblk0p2`) và sạc pin R36H đầy hơn.
2. Mở **`Fuji X-S20 Monitor`** từ **Options → Tools** (hoặc **Ports**) trên R36H.
3. Cắm X-S20 (`POWER SUPPLY OFF / COMM ON`, **`USB TETHER SHOOTING AUTO`**) qua **adapter OTG USB-C→A + cáp A→C có data**.
4. Kiểm tra thực tế: Live View FPS/độ trễ, chỉnh **Aperture / Shutter / ISO / WB**, bấm **`A` (REC Start/Stop)** ở cả chế độ **STILL** và **MOVIE**, xác nhận video lưu vào SD của X-S20.
5. Cắm lại Wi-Fi dongle và đọc `/home/ark/fuji_monitor.log` để tinh chỉnh các mã property/REC thực tế (nếu có khác biệt giữa firmware X-S20) và tối ưu tốc độ (ví dụ chuyển sang `libjpeg-turbo` / GLES shader zebra, false color, 3D LUT F-Log).
6. Thiết kế giá lắp in 3D Bambu Lab sau khi prototype hoạt động ổn định.

**Quyết định hiện tại:** chọn **Phương án B — `USB TETHER SHOOTING AUTO` (PTP qua `libusb-1.0` + `SDL2`)** làm đường chính vì đã thông suốt trên dArkOSen gốc, không cần build kernel, rút rất ít nguồn (`100 mA`), và điều khiển trực tiếp được Khẩu/Tốc/ISO/WB/REC từ nút bấm vật lý R36H.

## 13. Nguồn kỹ thuật

- Fujifilm X-S20 – USB Webcam: https://fujifilm-dsc.com/en-int/manual/x-s20/connections/webcam/
- Fujifilm X-S20 – Network/USB Setting: https://fujifilm-dsc.com/en-int/manual/x-s20/connections/network_usb_menu/
- Fujifilm X-S20 – Tethered Photography: https://app.fujifilm-dsc.com/en/manual/x-s20/connections/tethere/index.html
- Fujifilm X-S20 – HDMI Output: https://fujifilm-dsc.com/en-int/manual/x-s20/basic_photo/photo_view/index.html
- Fujifilm X-S20 – Movie Settings: https://fujifilm-dsc.com/en-int/manual/x-s20/menu_shooting/movie_setting/
- R36S-Camera (source + kernel/build notes): https://github.com/therooftopprinz/R36S-Camera
- libgphoto2 supported camera list: https://gphoto.sourceforge.io/proj/libgphoto2/support.php

---
Tài liệu lưu ý tưởng, nghiên cứu và kế hoạch triển khai. Chưa có firmware, app, hoặc kết quả benchmark riêng đã được cài đặt và kiểm chứng trên R36H của người dùng.
