# DESIGN.md — Project 1: IoT Gateway SmartHome

**Học viên:** Đoàn Công Danh | **Ngày nộp:** 24/12/2026

> File này nộp **trước khi mở PR code**. Mục tiêu: trình bày rõ kiến trúc trước khi bắt tay viết, để mentor/reviewer phát hiện sớm các thiết kế sai hướng.
> Điền đầy đủ các mục bên dưới. Không cần văn hoa — càng cụ thể, càng dễ review.

---

## 1. Kiến trúc tổng thể

Vẽ sơ đồ khối (có thể dùng ASCII art hoặc mô tả bằng gạch đầu dòng) thể hiện:
- Các tiến trình/thread chính trong hệ thống (ví dụ: main process, thread đọc nút nhấn, thread điều khiển LED, webserver...).
- Cách chúng giao tiếp với nhau (biến chia sẻ + mutex? pipe? file?).

```
          +---------------------------------+          +---------------------------+
          | systemd (devlinux-gateway.svc)  |          |  Phone / Laptop Browser   |
          +----------------+----------------+          +-------------+-------------+
                           | start / SIGTERM                         | HTTP / TCP (:8080)
                           v                                         |
+====================================================================|=============+
|                         MAIN PROCESS (smarthome_gateway)           |             |
|                                                                    |             |
|  +-----------------------+    +----------------------------+       |             |
|  |      main thread      |    |        wifi_thread         |       |             |
|  | - Init mutex/cond/dev |    | - cond_wait(wifi_cond)     |       |             |
|  | - Spawn/Join threads  |    |   (timedwait 300s khi AP)  |       |             |
|  | - Bắt SIGINT/SIGTERM  |    | - Đọc/ghi wifi.conf        |       |             |
|  +-----------+-----------+    | - run_cmd() fork+execvp(): |       |             |
|              | init           |   hostapd, dnsmasq,        |       |             |
|              v                |   wpa_supplicant, dhclient |       |             |
|  +----------------------------+--------------+-------------+       |             |
|  |               Shared State (app_state_t struct)           |     |             |
|  |  - mode, prev_mode (INIT/OFFLINE/CONNECTING/STA/SOFT_AP)  |     |             |
|  |  - ssid, psk, ip_addr, ap_ssid, pending_cmd               |     |             |
|  |  - relay_state[4], running                                |     |             |
|  |  [Đồng bộ: state_mtx + wifi_cond + ui_cond]               |     |             |
|  +------+---------------+---------------+---------------+----+     |             |
|         ^               |               |               ^          |             |
| signal  |   cond_wait   |   cond_wait   | signal        |          |             |
| wifi_   |   (ui_cond)   |   (ui_cond)   | (wifi_cond)   |          |             |
| cond    |  <-broadcast  |  <-broadcast  | / đọc state   |          v             |
|  +------+-----+  +------+-----+  +------+-----+  +------+----------+-----------+ |
|  | btn_thread |  | led_thread |  | oled_thread|  |      webserver_thread       | |
|  |(giữ >= 5s) |  | (3 chế độ) |  |(SSID/IP/AP)|  |   (WiFi form + 4 Relays)    | |
|  +------+-----+  +------+-----+  +------+-----+  +--------------+--------------+ |
+=========|===============|===============|=======================|================+
          | read()        | ioctl/write   | I2C write             | ioctl/write
 Userspace| (blocking)    |               |                       |
----------+---------------+---------------+-----------------------+-----------------
 Kernel   |               |               |                       |
          v               v               v                       v
   +------------+  +------------+  +-------------+         +-------------+
   |/dev/gw_btn |  |/dev/gw_led |  | /dev/i2c-1  |         |/dev/gw_relay|
   |btn_driver.c|  |led_driver.c|  | I2C Driver  |         |relay_driver |
   +------+-----+  +------+-----+  +------+------+         +------+------+
          ^               |               |                       |
     GPIO IRQ        GPIO Output       I2C Bus               4x GPIO Out
   (DT Overlay)     (DT Overlay)     (0x3C/0x3D)            (DT Overlay)
          |               v               v                       v
     [ Button ]        [ LED ]     [ OLED SSD1306 ]         [ 4x Relays ]
```

**Thứ tự khởi tạo (Startup) và kết thúc (Shutdown):**
- *Startup:* `main` mở `/dev/gw_btn`, `/dev/gw_led`, `/dev/gw_relay`, `/dev/i2c-1` → khởi tạo `app_state_t`, `state_mtx`, `wifi_cond`, `ui_cond` → spawn theo thứ tự: `led_thread`, `oled_thread` (sẵn sàng hiển thị) → `wifi_thread` → `btn_thread` → `webserver_thread`.
- *Shutdown (`SIGINT`/`SIGTERM`):* `main` khóa `state_mtx`, đặt `running = false` → gọi `pthread_cond_broadcast(&wifi_cond)` và `pthread_cond_broadcast(&ui_cond)` → `unlock` → gọi `shutdown()`/`close()` listening socket webserver để thoát `accept()` và ngắt `read()` blocking của `btn_thread` (cancel/close fd) → `pthread_join()` lần lượt cả 5 worker thread → đóng toàn bộ fd thiết bị → gọi `pthread_mutex_destroy()` và `pthread_cond_destroy()`.

## 2. Danh sách Process/Thread (bắt buộc, liệt kê từng cái cụ thể)

Chương trình chạy dưới dạng **1 tiến trình chính** (`smarthome_gateway`) được quản lý bởi **`systemd`** (`devlinux-gateway.service` với `Restart=always`, `RestartSec=3`, `After=network.target`, `WantedBy=multi-user.target` để tự khởi động cùng hệ thống và tự restart khi crash/`kill -9`). Bên trong tiến trình gồm `main` và 5 worker thread:

| Tên | Loại (process/thread) | Vai trò | Tạo lúc nào | Kết thúc lúc nào | Giao tiếp với ai — qua kênh gì |
|---|---|---|---|---|---|
| `main` | process (main thread) | Khởi tạo `app_state_t`/mutex/cond, mở các device node, spawn 5 worker thread, chờ signal `SIGINT`/`SIGTERM` để shutdown an toàn | Khi `systemd` khởi chạy service lúc boot | Khi nhận `SIGTERM`/`SIGINT`, sau khi đặt `running = false`, đánh thức và `pthread_join()` hết các thread | Giao tiếp với `systemd` (signal); khởi tạo `app_state_t` dùng chung cho toàn bộ thread |
| `btn_thread` | thread | `read()` blocking từ `/dev/gw_btn` chờ sự kiện nhấn giữ nút ≥ 5s; khi có sự kiện thì kích hoạt chuyển sang Soft AP | Lúc `main` khởi tạo | Khi `running == false` (hoặc bị cancel/close fd khi shutdown) | Đọc từ `btn_driver` (`/dev/gw_btn`); ghi `pending_cmd.type = CMD_ENTER_AP` vào `app_state_t` (qua `state_mtx`) và signal `wifi_cond` tới `wifi_thread` |
| `wifi_thread` | thread | Quản lý state machine WiFi: lúc khởi động đọc file cấu hình để tự kết nối lại; nhận lệnh từ `wifi_cond` (hoặc `timedwait` 300s khi ở Soft AP) để chuyển đổi Soft AP ↔ Station qua `run_cmd()` (`fork()+execvp()` với timeout); theo dõi kết nối & fallback về Soft AP nếu sai password | Lúc `main` khởi tạo | Khi `running == false` và được đánh thức qua `wifi_cond` | Nhận `pending_cmd` từ `btn_thread` và `webserver_thread` qua `app_state_t` + `wifi_cond`; cập nhật `mode`/`ssid`/`ip_addr` và broadcast `ui_cond` tới `led_thread` & `oled_thread`; đọc/ghi file `/etc/gateway/wifi.conf` và `/etc/wpa_supplicant/wpa_supplicant.conf` |
| `led_thread` | thread | Theo dõi `mode` trong `app_state_t` (chờ `ui_cond`), gửi lệnh điều khiển chế độ LED (tắt / nháy 500ms / sáng liên tục) xuống `/dev/gw_led` ngay khi trạng thái thay đổi | Lúc `main` khởi tạo | Khi `running == false` và được đánh thức qua `ui_cond` | Đọc `mode` từ `app_state_t` (qua `state_mtx` + `ui_cond`); gửi `ioctl()`/`write()` tới `led_driver` (`/dev/gw_led`) |
| `oled_thread` | thread | Theo dõi `mode`, `ssid`, `ip_addr`, `ap_ssid` trong `app_state_t` (chờ `ui_cond`), vẽ lại màn hình OLED SSD1306 tương ứng 2 chế độ Station (SSID + IP) và Soft AP (AP SSID + IP AP) | Lúc `main` khởi tạo | Khi `running == false` và được đánh thức qua `ui_cond` | Đọc `mode`, `ssid`, `ip_addr`, `ap_ssid` từ `app_state_t` (qua `state_mtx` + `ui_cond`); ghi dữ liệu hiển thị qua `/dev/i2c-1` |
| `webserver_thread` | thread | Lắng nghe socket TCP (port `8080`, `accept` blocking); phục vụ trang nhập WiFi khi ở Soft AP và trang điều khiển 4 relay khi ở Station (không gọi lệnh hệ thống) | Lúc `main` khởi tạo | Khi `running == false` (đóng listening socket để thoát `accept`) | Đọc `mode`, `relay_state[4]` từ `app_state_t`; ghi `pending_cmd` (`CMD_CONNECT_STA`, `ssid`, `psk`) + signal `wifi_cond` tới `wifi_thread`; gọi `ioctl()` tới `relay_driver` (`/dev/gw_relay`) và cập nhật `relay_state[4]` |

**Chi tiết dữ liệu dùng chung mỗi thread đọc/ghi (đối chiếu Mục 7):**
- `main`: **Ghi** khởi tạo toàn bộ `app_state_t`, **Ghi** `running = false` khi shutdown.
- `btn_thread`: **Đọc** `running`, `mode`; **Ghi** `pending_cmd.type = CMD_ENTER_AP`.
- `wifi_thread`: **Đọc** `running`, `pending_cmd`, `prev_mode`; **Ghi** `mode`, `prev_mode`, `ssid`, `psk`, `ip_addr`, `ap_ssid`, `pending_cmd.type = CMD_NONE`.
- `led_thread`: **Đọc** `running`, `mode`.
- `oled_thread`: **Đọc** `running`, `mode`, `ssid`, `ip_addr`, `ap_ssid`.
- `webserver_thread`: **Đọc** `running`, `mode`, `ssid`, `ip_addr`, `relay_state[4]`; **Ghi** `pending_cmd` (`type = CMD_CONNECT_STA`, `ssid`, `psk`), `relay_state[4]`.

**Định nghĩa cấu trúc dữ liệu chia sẻ (IPC Structs):**
```c
typedef enum { MODE_INIT = 0, MODE_OFFLINE, MODE_CONNECTING, MODE_STATION, MODE_SOFT_AP } sys_mode_t;
typedef enum { CMD_NONE = 0, CMD_ENTER_AP, CMD_CONNECT_STA, CMD_AP_TIMEOUT } wifi_cmd_type_t;

typedef struct {
    wifi_cmd_type_t type;
    char ssid[33];    // tối đa 32 byte + '\0'
    char psk[64];     // tối đa 63 byte + '\0' (WPA2-PSK)
} wifi_cmd_t;

typedef struct {
    sys_mode_t mode;
    sys_mode_t prev_mode;
    char ssid[33];
    char psk[64];
    char ip_addr[16];
    char ap_ssid[33];
    wifi_cmd_t pending_cmd;
    uint8_t relay_state[4]; // 0 = OFF, 1 = ON
    bool running;
} app_state_t;
```

## 3. Resource Mapping — GPIO / I2C

Mapping chân dự kiến trên **Raspberry Pi 3 Model B (BCM2837, header 40-pin J8)** — tránh xung đột I2C1 `GPIO2/3`, UART `GPIO14/15`, SPI0 `GPIO7-11`. Toàn bộ chân GPIO không hardcode trong driver mà lấy qua Device Tree overlay (`compatible = "brcm,bcm2837", "brcm,bcm2835"`) thông qua `gpiod` API (`devm_gpiod_get*`):

| Thiết bị | GPIO pin (dự kiến) | Cách khai báo | Ghi chú |
|---|---|---|---|
| Nút nhấn Smart Config | BCM `GPIO5` (Pin 29) | Device Tree overlay (`devicetree/gw-devices-overlay.dts`) | Input, pull-up nội (`GPIO_ACTIVE_LOW`), kích hoạt ngắt 2 cạnh (rising/falling) |
| LED trạng thái | BCM `GPIO6` (Pin 31) | Device Tree overlay (`devicetree/gw-devices-overlay.dts`) | Output (`GPIO_ACTIVE_HIGH`), mắc nối tiếp điện trở hạn dòng 220Ω–330Ω |
| Relay 1 | BCM `GPIO17` (Pin 11) | Device Tree overlay (`devicetree/gw-devices-overlay.dts`) | Output (`relay-gpios` index 0), khởi tạo mặc định OFF |
| Relay 2 | BCM `GPIO27` (Pin 13) | Device Tree overlay (`devicetree/gw-devices-overlay.dts`) | Output (`relay-gpios` index 1), khởi tạo mặc định OFF |
| Relay 3 | BCM `GPIO22` (Pin 15) | Device Tree overlay (`devicetree/gw-devices-overlay.dts`) | Output (`relay-gpios` index 2), khởi tạo mặc định OFF |
| Relay 4 | BCM `GPIO23` (Pin 16) | Device Tree overlay (`devicetree/gw-devices-overlay.dts`) | Output (`relay-gpios` index 3), khởi tạo mặc định OFF |
| OLED SSD1306 | I2C1: `GPIO2` (SDA, Pin 3), `GPIO3` (SCL, Pin 5) — địa chỉ `0x3C` | Bật `i2c1` qua `dtparam=i2c_arm=on` / Device Tree overlay | Giao tiếp userspace qua `/dev/i2c-1` (`I2C_SLAVE`, 128×64) |

## 4. Thiết kế từng driver char device

Tất cả 3 driver đều là **Platform Driver + Character Device** (`cdev` / `miscdevice`), nhận tài nguyên GPIO từ Device Tree overlay trong `probe()` và giải phóng sạch trong `remove()`.

```
1. Driver nút nhấn Smart Config — btn_driver.c (/dev/gw_btn)
- Cơ chế đo thời gian giữ ≥ 5 giây (xử lý tại tầng driver, KHÔNG polling/sleep):
  + Đăng ký GPIO interrupt cho cả cạnh xuống và cạnh lên
    (IRQF_TRIGGER_FALLING | IRQF_TRIGGER_RISING) với nút nhấn active-low (pull-up).
  + Chống dội phím (debounce 40ms) bằng kernel timer `debounce_timer` để lọc nhiễu cơ khí.
  + Khi xác nhận cạnh xuống (nhấn nút):
      * Ghi lại timestamp `press_ts = ktime_get_boottime_ns()`.
      * Đặt kernel timer `hold_timer` trễ 5000ms (`mod_timer(&hold_timer, jiffies + msecs_to_jiffies(5000))`).
  + Khi xác nhận cạnh lên (nhả nút):
      * Hủy `hold_timer` (`del_timer(&hold_timer)`).
      * Nếu `(ktime_get_boottime_ns() - press_ts) < 5s` -> nhấn ngắn, bỏ qua (không đánh thức userspace).
  + Khi `hold_timer` hết hạn (đủ 5000ms):
      * Kiểm tra lại chân GPIO vẫn đang ở trạng thái nhấn (`gpiod_get_value(btn_gpiod) == 1` với ACTIVE_LOW).
      * Nếu đúng -> đặt cờ `long_press_event = 1` và gọi `wake_up_interruptible(&btn_wq)` để đánh thức
        `btn_thread` ngay lập tức (không cần chờ người dùng nhả tay).
- File operations:
  + open() / release(): cho phép mở thiết bị, lưu private data.
  + read(): chặn bằng `wait_event_interruptible(btn_wq, long_press_event != 0)`. Khi có sự kiện,
    reset cờ và trả về userspace 1 byte/event code (VD: `BTN_EVENT_SMARTCONFIG = 1`).
  + write() / ioctl(): không cần thiết (trả về -EINVAL / hoặc `ioctl` đọc trạng thái hiện tại để test).

2. Driver LED trạng thái — led_driver.c (/dev/gw_led)
- Cơ chế nháy 500ms: dùng kernel `timer_list` (`blink_timer`) trong driver để đảo mức LED mỗi 250ms
  (chu kỳ 500ms: 250ms ON / 250ms OFF), giúp nhịp nháy chính xác và userspace không phải loop sleep.
- Hỗ trợ 3 chế độ (enum): `LED_OFF = 0`, `LED_ON = 1`, `LED_BLINK_500MS = 2`.
- File operations:
  + open() / release(): cấp quyền truy cập device, bảo vệ bằng `mutex` nội bộ trong driver.
  + ioctl():
      * `LED_IOC_SET_MODE`: nhận mode (0/1/2).
        - `LED_OFF`: hủy `blink_timer`, `gpiod_set_value(led_gpiod, 0)`.
        - `LED_ON`: hủy `blink_timer`, `gpiod_set_value(led_gpiod, 1)`.
        - `LED_BLINK_500MS`: bật `blink_timer` chu kỳ 250ms/nửa chu kỳ.
      * `LED_IOC_GET_MODE`: trả về mode hiện tại của LED.
  + write(): hỗ trợ ghi chuỗi `"0"`, `"1"`, `"2"` (tiện test nhanh bằng `echo` từ shell).
  + read(): trả về chuỗi mode hiện tại (`"0\n"`, `"1\n"`, `"2\n"`).

3. Driver 4 Relay — relay_driver.c (/dev/gw_relay)
- Lấy mảng 4 chân GPIO từ Device Tree bằng `devm_gpiod_get_array(dev, "relay", GPIOD_OUT_LOW)`
  (tất cả relay mặc định OFF khi nạp module). Bảo vệ thao tác đọc/ghi bằng `mutex` trong driver.
- Struct trao đổi ioctl: `struct relay_cmd { uint8_t id; uint8_t state; };` (`id`: 1..4, `state`: 0=OFF, 1=ON).
- File operations:
  + open() / release(): mở/đóng thiết bị.
  + ioctl():
      * `RELAY_IOC_SET`: kiểm tra `id` hợp lệ (1..4) và `state` (0/1), nếu sai trả `-EINVAL`;
        điều khiển đúng chân `relays->desc[id - 1]` độc lập với 3 relay còn lại.
      * `RELAY_IOC_GET`: đọc trạng thái hiện tại của relay `id` (1..4) trả về userspace.
      * `RELAY_IOC_GET_ALL`: trả về bitmask trạng thái cả 4 relay.
  + write(): hỗ trợ định dạng `"<id> <state>"` (VD: `"2 1"` bật relay 2) để test độc lập bằng shell.
  + read(): trả về chuỗi trạng thái 4 relay (VD: `"0 1 0 0\n"`).
```

## 5. Luồng Smart Config (Soft AP)

**Sơ đồ chuyển trạng thái (State Machine của `wifi_thread`):**
```text
                  +-----------+
                  | MODE_INIT |
                  +-----+-----+
                        |
    +-------------------+---------------------+
    | wlan0 đã có IP    | có wifi.conf        | chưa có wifi.conf
    v                   v                     v
+--------------+  +-----------------+   +--------------+
| MODE_STATION |<-| MODE_CONNECTING |<--| MODE_OFFLINE |
+------+-------+  +--------+--------+   +------+-------+
       |    ^              |                   |   ^
       |    | ok (COMPLETED| fail/timeout 20s  |   | timeout 300s &
       |    |   + có IP)   |                   |   | không có wifi.conf
       |    +--------------+                   |   |
       |                   v                   |   |
       | CMD_ENTER_AP  +--------+ CMD_ENTER_AP |   |
       +-------------->|SOFT_AP |<-------------+   |
                       +---+----+------------------+
                           |
                           | CMD_CONNECT_STA (từ webserver_thread)
                           +---> MODE_CONNECTING
                           |
                           | timeout 300s (P1-N1) & có wifi.conf cũ
                           +---> MODE_CONNECTING (khôi phục WiFi cũ)
```

> **Phân tách trách nhiệm:** **chỉ duy nhất `wifi_thread` gọi lệnh hệ thống (`run_cmd`)**. `webserver_thread` **tuyệt đối không gọi `fork()+execvp()`** hay chờ WiFi connect, nên webserver không bao giờ bị block dù `dhclient` mất 20 giây.

**Trình tự thực tế khi chạy:**
1. **Khởi động gateway (`MODE_INIT`):**
   - `wifi_thread` kiểm tra xem đã có kết nối WiFi sẵn trên `wlan0` chưa (`wpa_cli -i wlan0 status` có `wpa_state=COMPLETED` và có IPv4). Nếu có sẵn → đặt `mode = MODE_STATION`, cập nhật `ssid`/`ip_addr`, broadcast `ui_cond` (LED sáng ngay, OLED hiển thị SSID + IP).
   - Nếu chưa có kết nối nhưng tồn tại file cấu hình đã lưu (`/etc/gateway/wifi.conf`) → chuyển sang bước kết nối Station (bước 6) ngay mà không cần vào Soft AP.
   - Nếu chưa có file cấu hình → đặt `mode = MODE_OFFLINE`, broadcast `ui_cond` (LED tắt).
2. **Kích hoạt Smart Config (`Station/Offline → Soft AP`):**
   - Người dùng nhấn giữ nút Smart Config ≥ 5 giây → `btn_driver` đánh thức `btn_thread`.
   - `btn_thread` khóa `state_mtx`, đặt `pending_cmd.type = CMD_ENTER_AP`, signal `wifi_cond`.
3. **Chuyển `wlan0` sang chế độ Soft AP:**
   - `wifi_thread` nhận `CMD_ENTER_AP`, lưu `prev_mode = mode`, đặt `mode = MODE_SOFT_AP`, broadcast `ui_cond` (LED tắt, OLED hiển thị tên mạng `DevLinux_GW_<device_id>` và IP `192.168.4.1:8080`).
   - Dừng WiFi client và bật AP + DHCP theo đúng thứ tự (bên dưới).
4. **Người dùng nhập thông tin WiFi:**
   - Điện thoại/laptop kết nối vào SSID `DevLinux_GW_<device_id>` (nhận IP từ `dnsmasq` dải `192.168.4.2–192.168.4.20`), mở trình duyệt truy cập `http://192.168.4.1:8080/`.
   - `webserver_thread` thấy `mode == MODE_SOFT_AP` nên trả về trang HTML form gồm ô SSID, Password và nút OK.
   - Người dùng bấm OK → gửi `POST /wifi-config` với body `ssid=...&password=...`.
5. **Tiếp nhận cấu hình (không block webserver):**
   - `webserver_thread` parse và URL-decode `ssid`, `password`, kiểm tra hợp lệ theo quy tắc ở Mục 6.
   - Khóa `state_mtx`, ghi `pending_cmd.type = CMD_CONNECT_STA`, copy `pending_cmd.ssid` và `pending_cmd.psk`, gọi `pthread_cond_signal(&wifi_cond)`, unlock, rồi trả về HTTP `200 OK` (thông báo "Đang kết nối WiFi...") ngay lập tức và đóng kết nối client.
6. **Chuyển `wlan0` sang Station (`Soft AP → Station`) và xác minh kết nối:**
   - `wifi_thread` copy `pending_cmd` sang biến local rồi unlock, đặt `mode = MODE_CONNECTING`, broadcast `ui_cond` (**LED bắt đầu nháy 500ms**).
   - Thực thi luồng tắt AP, ghi file cấu hình an toàn (atomic write + `fsync` + `rename`), bật `wpa_supplicant@wlan0` và xin IP DHCP.
   - Kiểm tra định kỳ mỗi 1 giây trong tối đa **20 giây**: gọi `wpa_cli -i wlan0 status` kiểm tra `wpa_state=COMPLETED` và đọc IPv4 trên `wlan0` (qua `getifaddrs()`).
   - **Nếu thành công:** lưu chính thức vào `/etc/gateway/wifi.conf`, cập nhật `ssid`/`ip_addr`, đặt `mode = MODE_STATION`, broadcast `ui_cond` (**LED sáng liên tục**, **OLED hiển thị SSID + IP mới**).

**Cách chuyển đổi `hostapd` ↔ `wpa_supplicant` & hàm wrapper `run_cmd()`:**
Mọi lệnh hệ thống đều do `wifi_thread` gọi qua hàm wrapper **`int run_cmd(char *const argv[], int timeout_sec)`** sử dụng `fork()` + `execvp()` (không dùng `system()` để kiểm soát chính xác exit code và tránh lỗi shell injection khi SSID/password chứa ký tự đặc biệt):
- `fork()`: tiến trình con gọi `execvp(argv[0], argv)`; nếu `execvp` thất bại gọi `_exit(127)`.
- Tiến trình cha theo dõi bằng vòng lặp `waitpid(pid, &status, WNOHANG)` kết hợp đồng hồ đơn điệu `clock_gettime(CLOCK_MONOTONIC)` (ngủ ngắn 50ms mỗi vòng) đến tối đa `timeout_sec` (`10s` cho `systemctl`/`ip`, `20s` cho `dhclient`).
- Nếu quá `timeout_sec`: gửi `kill(pid, SIGTERM)`, chờ 1 giây; nếu tiến trình con vẫn chưa thoát thì gửi `kill(pid, SIGKILL)`; cuối cùng gọi `waitpid(pid, &status, 0)` để thu dọn triệt để → **không bao giờ treo vô hạn và không để lại zombie process** (không cài `SIGCHLD` handler chung để tránh tranh chấp với `waitpid`).
- Kiểm tra exit code chính xác: `WIFEXITED(status) ? WEXITSTATUS(status) : -1`.

Luôn dừng hẳn service cũ trước khi bật service mới để không xung đột `wlan0`:
- **Station → Soft AP:**
  1. `systemctl stop wpa_supplicant@wlan0`
  2. `dhclient -r wlan0` (xả lease cũ nếu có) và `ip addr flush dev wlan0`
  3. `ip link set wlan0 up` và `ip addr add 192.168.4.1/24 dev wlan0`
  4. `systemctl start hostapd` (dùng `/etc/hostapd/hostapd.conf` với `ssid=DevLinux_GW_<device_id>`)
  5. `systemctl start dnsmasq` (cấp DHCP `192.168.4.2–192.168.4.20`)
- **Soft AP → Station:**
  1. `systemctl stop dnsmasq`
  2. `systemctl stop hostapd`
  3. `ip addr flush dev wlan0`
  4. Ghi cấu hình mới vào `/etc/wpa_supplicant/wpa_supplicant.conf` (atomic write)
  5. `systemctl start wpa_supplicant@wlan0`
  6. `dhclient wlan0` (`timeout_sec = 20`)

**Xử lý khi kết nối wifi thất bại (sai password / AP không tồn tại):**
- Nếu sau **20 giây** `wpa_cli status` không đạt `wpa_state=COMPLETED` (hoặc thấy `WRONG_KEY`/không nhận được IP):
  1. Dừng `wpa_supplicant@wlan0`, không ghi đè file cấu hình WiFi hợp lệ cũ (nếu đang test cấu hình mới).
  2. Tự động chuyển ngược lại chế độ **Soft AP** (gọi lại quy trình Station → Soft AP), đặt `mode = MODE_SOFT_AP`, broadcast `ui_cond` (LED tắt, OLED hiện lại SSID Soft AP) để người dùng kết nối lại và nhập lại mật khẩu.
  3. Ghi log lỗi chi tiết (lý do timeout/sai mật khẩu) ra `stderr`/journald.

**Timeout tự thoát Soft AP (`P1-N1`, 5 phút = 300s):**
- Khi ở `MODE_SOFT_AP`, `wifi_thread` chờ lệnh qua `pthread_cond_timedwait(&wifi_cond, &state_mtx, &deadline)` với `deadline = now + 300s` (reset lại deadline khi người dùng tương tác HTTP nếu cần).
- Nếu hết 5 phút mà không nhận được `POST /wifi-config` (`ETIMEDOUT` → xử lý như `CMD_AP_TIMEOUT`), `wifi_thread` tự động tắt `dnsmasq`/`hostapd` và khôi phục trạng thái trước đó: nếu tồn tại `/etc/gateway/wifi.conf` hợp lệ thì chuyển sang `MODE_CONNECTING` để kết nối lại WiFi cũ, ngược lại chuyển về `MODE_OFFLINE`.

## 6. Thiết kế Webserver

- **Giao thức:** Tự viết **HTTP/1.1 thô qua TCP socket thuần** (`socket`, `setsockopt(SO_REUSEADDR)`, `bind`, `listen`, `accept`, `recv`, `send`, `close`), lắng nghe trên `0.0.0.0:8080`, đặt `SO_RCVTIMEO` (5 giây) tránh client treo socket mãi. Không dùng framework web ngoài; HTML của 2 trang được nhúng trực tiếp dạng hằng chuỗi C.
- **Parser HTTP & validate URL-decode chặt chẽ:**
  - Tách request line lấy `METHOD` và `PATH`.
  - Với `POST`: tìm header `Content-Length` (không phân biệt hoa/thường), parse số nguyên nghiêm ngặt: nếu `Content-Length > 4096` trả về **`413 Payload Too Large`**; nếu âm hoặc sai định dạng trả về **`400 Bad Request`**. Đọc vòng lặp cho đủ số byte body; parse `application/x-www-form-urlencoded` (tách `&`, `=`, decode `+` và `%XX`).
  - Trong `url_decode()`: khi gặp ký tự `%`, bắt buộc còn ít nhất 2 ký tự tiếp theo và cả 2 đều thỏa `isxdigit()`; nếu gặp `%GG`, `%0` cụt ở cuối chuỗi, hoặc byte sau decode là ký tự điều khiển (`\0`, `\r`, `\n`) → từ chối ngay với **`400 Bad Request`**.
  - Validate độ dài field sau khi decode: `1 <= strlen(ssid) <= 32`; `psk` rỗng (WiFi mở) hoặc `8 <= strlen(psk) <= 63` (chuẩn WPA/WPA2-PSK); sai quy tắc trả về **`400 Bad Request`**.
  - Mọi response đều trả đủ status line, `Content-Type`, `Content-Length` chính xác và `Connection: close`.
- **Route / Endpoint dự kiến:**
  - `GET /`:
    - Nếu `mode == MODE_SOFT_AP`: trả HTML form nhập `ssid` và `password` (`action="/wifi-config"`, `method="POST"`).
    - Nếu `mode == MODE_STATION`: trả HTML trang điều khiển 4 nút ON/OFF hiển thị trạng thái hiện tại của Relay 1–4.
    - Nếu `mode == MODE_CONNECTING`: trả trang thông báo đang kết nối WiFi.
  - `POST /wifi-config` (chỉ hợp lệ khi `mode == MODE_SOFT_AP`):
    - Nhận `ssid` & `password`, validate chặt theo quy tắc trên, **chỉ ghi `pending_cmd` vào `app_state_t` + gọi `pthread_cond_signal(&wifi_cond)`** (tuyệt đối không gọi `fork()+execvp()` trong `webserver_thread`), rồi trả về `200 OK` (trang xác nhận đã nhận cấu hình) ngay lập tức.
  - `POST /relay` (hoặc `POST /relay/<id>` với `id` từ `1..4`, body `state=on|off` hoặc `state=1|0`; chỉ hợp lệ khi `mode == MODE_STATION`):
    - Validate `id` và `state`, điều khiển relay tương ứng, trả về `303 See Other` redirect về `/` (hoặc `200 OK` JSON/HTML cho AJAX).
  - Route/method khác: trả về `404 Not Found` hoặc `405 Method Not Allowed`.
- **Giao tiếp Webserver ↔ Driver Relay:**
  - `webserver_thread` **gọi trực tiếp `ioctl(relay_fd, RELAY_IOC_SET, &cmd)`** xuống `/dev/gw_relay` vì thao tác GPIO trong kernel cực nhanh (micro giây, không gây block), sau khi `ioctl` thành công mới khóa `state_mtx` để cập nhật `app_state_t.relay_state[id - 1]` (chỉ có `webserver_thread` ghi relay sau bước init ở `main`, không cần hàng đợi phức tạp).
- **Định hướng mở rộng bảo mật (`P1-N2`, Nice-to-have):** sau khi hoàn thành toàn bộ Must-have, có thể bật xác thực đơn giản cho trang điều khiển relay bằng mật khẩu quản trị kèm session token ngẫu nhiên 16 byte hex sinh từ `/dev/urandom` kiểm tra ở mỗi `POST /relay`.

## 7. Đồng bộ hoá & Race Condition

Toàn bộ dữ liệu chia sẻ giữa các thread được gom vào 1 struct duy nhất `app_state_t` (định nghĩa ở Mục 2) để tránh lock rời rạc gây deadlock:

| Dữ liệu dùng chung (`app_state_t`) | Các thread truy cập (R/W) | Cơ chế bảo vệ & đồng bộ |
|---|---|---|
| `mode`, `prev_mode` (`INIT`, `OFFLINE`, `CONNECTING`, `STATION`, `SOFT_AP`) | `wifi_thread` (W), `main` (W), `btn_thread` (R), `led_thread` (R), `oled_thread` (R), `webserver_thread` (R) | `pthread_mutex_t state_mtx` + `pthread_cond_t ui_cond` (broadcast khi `mode` đổi) |
| `ssid`, `psk`, `ip_addr`, `ap_ssid` | `wifi_thread` (W), `oled_thread` (R), `webserver_thread` (R) | `state_mtx` + `ui_cond` (broadcast khi `ssid`/`ip_addr` đổi); `oled_thread` copy bản sao local trong vùng khóa rồi mới unlock và vẽ I2C |
| `pending_cmd` (`type`, `ssid[33]`, `psk[64]`) | `btn_thread` (W), `webserver_thread` (W), `wifi_thread` (R/W) | `state_mtx` + `pthread_cond_t wifi_cond` (signal để đánh thức `wifi_thread`); `wifi_thread` copy sang biến local, reset `type = CMD_NONE` rồi unlock ngay trước khi chạy `run_cmd()` |
| `relay_state[4]` | `main` (W lúc init), `webserver_thread` (R/W) | `state_mtx` (bảo vệ nhất quán nếu mở rộng OLED hiển thị thêm trạng thái relay) |
| `running` (cờ thoát chương trình) | `main` (W khi nhận `SIGINT`/`SIGTERM`), tất cả worker thread (R) | `state_mtx` + broadcast cả `wifi_cond` và `ui_cond` khi `running = false` |
| Trạng thái phần cứng bên trong kernel (`btn_driver`, `led_driver`, `relay_driver`) | Interrupt handler / Kernel timer vs `read`/`write`/`ioctl` | `spinlock_t` (cho phần chia sẻ với IRQ/timer ở `btn_driver`, `led_driver`) và `struct mutex` (cho `ioctl`/`write` ở `relay_driver`, `led_driver`) |

**Quy tắc tránh Deadlock & giữ lock ngắn:**
- Chỉ có **1 mutex chính (`state_mtx`)** ở userspace → không tồn tại vòng chờ lock (lock ordering violation).
- **Tuyệt đối không giữ `state_mtx` khi thực hiện I/O chậm** (`run_cmd()`, `accept()`, `recv()`, ghi I2C OLED, `read()` blocking `/dev/gw_btn`): luôn **lock → copy/cập nhật dữ liệu nhanh → unlock → rồi mới thực thi I/O**.

**Pseudo-code mẫu thứ tự Lock / Unlock:**
```c
/* 1. btn_thread (producer): không giữ lock khi read() blocking /dev/gw_btn */
if (read(btn_fd, &ev, sizeof(ev)) == sizeof(ev) && ev == BTN_EVENT_SMARTCONFIG) {
    pthread_mutex_lock(&state_mtx);
    if (g_state.mode != MODE_SOFT_AP) {
        g_state.pending_cmd.type = CMD_ENTER_AP;
        pthread_cond_signal(&wifi_cond);
    }
    pthread_mutex_unlock(&state_mtx);
}

/* 2. oled_thread (consumer copy-then-I/O): copy ra biến stack trước khi ghi I2C */
pthread_mutex_lock(&state_mtx);
while (g_state.running && !is_oled_dirty(&g_state, &last_drawn)) {
    pthread_cond_wait(&ui_cond, &state_mtx);
}
if (!g_state.running) { pthread_mutex_unlock(&state_mtx); break; }
sys_mode_t local_mode = g_state.mode;
char local_ssid[33], local_ip[16], local_ap_ssid[33];
memcpy(local_ssid, g_state.ssid, sizeof(local_ssid));
memcpy(local_ip, g_state.ip_addr, sizeof(local_ip));
memcpy(local_ap_ssid, g_state.ap_ssid, sizeof(local_ap_ssid));
pthread_mutex_unlock(&state_mtx);
oled_render(i2c_fd, local_mode, local_ssid, local_ip, local_ap_ssid);

/* 3. wifi_thread (consumer copy-then-exec): gọi run_cmd() ngoài vùng khóa */
pthread_mutex_lock(&state_mtx);
while (g_state.running && g_state.pending_cmd.type == CMD_NONE) {
    if (g_state.mode == MODE_SOFT_AP) {
        if (pthread_cond_timedwait(&wifi_cond, &state_mtx, &deadline) == ETIMEDOUT) {
            g_state.pending_cmd.type = CMD_AP_TIMEOUT;
            break;
        }
    } else {
        pthread_cond_wait(&wifi_cond, &state_mtx);
    }
}
if (!g_state.running) { pthread_mutex_unlock(&state_mtx); break; }
wifi_cmd_t local_cmd = g_state.pending_cmd;
g_state.pending_cmd.type = CMD_NONE;
pthread_mutex_unlock(&state_mtx);
handle_wifi_cmd(&local_cmd); // gọi run_cmd(argv, timeout_sec) ngoài lock
```

## 8. Edge Case / Failure Handling dự kiến

| Tình huống | Cách xử lý dự kiến |
|---|---|
| Sai password wifi khi Smart Config | `wifi_thread` chờ tối đa 20s kiểm tra `wpa_cli status`; nếu không đạt `COMPLETED`/không có IP → dừng `wpa_supplicant@wlan0`, không lưu cấu hình sai, tự quay lại chế độ **Soft AP** (LED tắt, OLED hiện lại AP SSID) để người dùng nhập lại |
| Mất điện giữa lúc đang ghi file cấu hình wifi | Dùng kỹ thuật **atomic write**: ghi dữ liệu ra file tạm (`/etc/gateway/wifi.conf.tmp`), gọi `fflush()` + `fsync(fd)` + `close(fd)`, sau đó gọi `rename()` đè lên file chính và `fsync()` thư mục chứa file; tránh file bị cắt cụt (corrupt) khi sập nguồn đột ngột |
| Webserver nhận request không hợp lệ | Kiểm tra `Content-Length > 4096` trả **`413 Payload Too Large`**, đặt `SO_RCVTIMEO = 5s` chống slowloris/client treo; từ chối URL-decode lỗi (`%GG`, `%0` cụt ở cuối), ký tự `\r\n`/`\0` injection, `SSID` rỗng hoặc `> 32` byte, `PSK` sai độ dài (khác rỗng và ngoài `8..63` byte), hoặc `relay id` ngoài `1..4` bằng **`400 Bad Request`**; sai path/method trả `404`/`405`, đóng `client_fd` và tiếp tục phục vụ request kế tiếp không crash |
| Ở chế độ Soft AP quá lâu không ai cấu hình (5 phút) | `pthread_cond_timedwait` hết hạn (300s) → tự động tắt `dnsmasq`/`hostapd`, khôi phục kết nối từ `/etc/gateway/wifi.conf` nếu có hoặc chuyển về `MODE_OFFLINE` (`P1-N1`) |
| Lệnh hệ thống (`dhclient`, `systemctl`) bị treo lâu | `run_cmd(argv, timeout_sec)` theo dõi bằng `waitpid(..., WNOHANG)` và tự ngắt tiến trình con sau timeout (`SIGTERM` → chờ 1s → `SIGKILL` → `waitpid`), giúp tránh treo `wifi_thread` và không sinh zombie process |
| Nhấn giữ nút trong lúc relay đang bật | Nút nhấn chỉ kích hoạt chuyển chế độ WiFi (`CMD_ENTER_AP`), **không tự reset hay làm sai lệch trạng thái 4 relay đang bật** (driver nút nhấn và driver relay độc lập nhau; trong lúc ở Soft AP web không hiện trang relay, khi kết nối lại Station web hiển thị đúng trạng thái thực tế đọc từ `relay_state`/driver) |
| Nhấn giữ nút khi đã ở chế độ Soft AP hoặc đang kết nối WiFi | Nếu đang ở `MODE_SOFT_AP` thì bỏ qua `CMD_ENTER_AP` (tránh restart `hostapd`/`dnsmasq` vô ích). Nếu đang ở `MODE_CONNECTING`, cho phép hủy quá trình kết nối đang treo và chuyển ngay về Soft AP |
| SSID/Password chứa ký tự đặc biệt (`&`, `%`, `=`, `"`, `\`, khoảng trắng) | Webserver URL-decode đúng `%XX` và `+`; khi ghi `wpa_supplicant.conf` escape ký tự `"` và `\` (hoặc dùng `wpa_passphrase` qua `fork()+execvp()`, tuyệt đối không ghép chuỗi đưa vào `system()`) |
| Tiến trình bị `kill -9` hoặc crash bất ngờ | `devlinux-gateway.service` cấu hình `Restart=always`, `RestartSec=3` để `systemd` tự khởi động lại; khi khởi động lại, chương trình dọn trạng thái dịch vụ WiFi sạch sẽ và tự khôi phục kết nối từ file cấu hình đã lưu |
| Màn hình OLED I2C bị lỏng/mất kết nối tạm thời | `oled_thread` kiểm tra giá trị trả về của `write()` trên `/dev/i2c-1`; nếu lỗi chỉ ghi log cảnh báo và bỏ qua khung hình đó, không làm crash toàn bộ gateway |

## 9. Bảng đối chiếu Requirement Coverage

Đánh dấu mỗi Must-have đã được đề cập ở mục nào trong thiết kế trên.

| Requirement ID | Mô tả ngắn | Đề cập ở mục | Ghi chú |
|---|---|---|---|
| P1-M1 | Driver nút nhấn, GPIO interrupt, giữ ≥5s | Mục 1, 2, 3, 4 | `btn_driver.c`, GPIO5 qua DT overlay, IRQ 2 cạnh + debounce + kernel timer 5s + wait queue |
| P1-M2 | Driver LED 3 trạng thái | Mục 1, 2, 3, 4 | `led_driver.c`, GPIO6 qua DT overlay, 3 mode OFF / ON / BLINK 500ms bằng kernel timer |
| P1-M3 | Driver 4 relay | Mục 1, 2, 3, 4, 6 | `relay_driver.c`, GPIO 17/27/22/23 qua DT overlay, điều khiển độc lập qua `ioctl`/`write` |
| P1-M4 | Chuyển đổi Soft AP ↔ Station | Mục 1, 2, 5, 8 | `wifi_thread` điều khiển `hostapd`, `dnsmasq`, `wpa_supplicant@wlan0`, `ip`, `dhclient` bằng `fork()+execvp()` |
| P1-M5 | Webserver (config wifi + điều khiển relay) | Mục 1, 2, 5, 6, 8 | `webserver_thread` tự viết bằng TCP socket thuần port 8080, phục vụ form WiFi (Soft AP) và 4 nút relay (Station) |
| P1-M6 | Lưu wifi, tự kết nối lại | Mục 1, 2, 5, 8 | Lưu cấu hình WiFi bằng atomic write (`tmp` + `fsync` + `rename`), tự đọc và kết nối lại khi boot |
| P1-M7 | OLED hiển thị đúng 2 trạng thái | Mục 1, 2, 3, 5, 7 | `oled_thread` giao tiếp `/dev/i2c-1` (`0x3C`), hiển thị SSID + IP (Station) và AP SSID (Soft AP) |
| P1-M8 | LED phản ánh đúng trạng thái realtime | Mục 1, 2, 4, 5, 7 | `led_thread` chờ `ui_cond` (broadcast mỗi khi `mode` đổi) → cập nhật LED ngay lập tức |
| P1-M9 | systemd service | Mục 1, 2, 8 | `systemd/devlinux-gateway.service` cấu hình tự chạy lúc boot và `Restart=always` khi bị `kill -9` |

## 10. Rủi ro em thấy khó nhất trong project này

```
1. Chuyển đổi trạng thái wlan0 giữa hostapd/dnsmasq (Soft AP) và wpa_supplicant/dhclient (Station)
   dễ bị xung đột interface, kẹt IP cũ hoặc treo khi sai password nếu thứ tự stop/start và timeout
   không được kiểm soát chặt.
2. Đảm bảo độ ổn định khi xử lý ngắt GPIO nút nhấn (chống dội phím + kernel timer 5s + đồng bộ spinlock)
   cùng với việc đồng bộ trạng thái giữa nhiều thread để không xảy ra race condition hay deadlock.
```
