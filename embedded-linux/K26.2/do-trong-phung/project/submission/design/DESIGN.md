# DESIGN.md — Project 1: IoT Gateway SmartHome

**Học viên:** Đỗ Trọng Phụng | **Ngày nộp:** 06/12/2026

---

## 1. Kiến trúc tổng thể

Hệ thống được thiết kế theo mô hình **single-process multi-thread**. Một process chính `gateway_app` chạy trên Raspberry Pi 3B, gồm 5 worker thread hoạt động song song. Các thread giao tiếp thông qua cấu trúc dữ liệu dùng chung `SystemState`, được bảo vệ bởi `state_mutex` và `state_cond`.

### 1.1. Sơ đồ khối

```text
                         Raspberry Pi 3B
                                |
                         systemd service
                                |
                       gateway_app (C)
                                |
              +-----------------+------------------+
              |                                    |
       Shared SystemState                  Resource Manager
       state_mutex + state_cond             main thread
              |                                    |
     +--------+--------+--------+--------+         |
     |        |        |        |        |         |
     v        v        v        v        v         |
   btn     wifi      led     display   webserver   |
  thread  manager   thread   thread    thread      |
          thread                                    |
     |        |        |        |        |          |
     v        v        v        v        v          |
 /dev/gw_btn  Wi-Fi  /dev/gw_led SPI0   TCP:8080   |
 GPIO IRQ   services  GPIO27   ST7789      |       |
              |                            |       |
       +------+-------+             +------+------+
       |              |             |             |
   hostapd       wpa_supplicant  /wifi-config  /relay/N
   dnsmasq       DHCP client          |             |
       |              |              |             |
       +--------------+              |       relay_fd_mutex
              |                      |             |
           wlan0              state_mutex       /dev/gw_relay
              |                      |             |
        Wi-Fi network          state_cond     4 GPIO outputs
```

**Luồng dữ liệu giữa các thread:**

```text
1. BUTTON -> SOFT AP

GPIO17 IRQ
    |
/dev/gw_btn
    |
btn_thread
    |
Đo thời gian nhấn bằng monotonic timestamp
    |
softap_requested = true
    |
pthread_cond_signal(state_cond)
    |
wifi_manager_thread
    |
Chuyển Station -> Soft AP


2. WEB -> WIFI CONFIGURATION

HTTP POST /wifi-config
    |
Validate SSID/password
    |
state_mutex
    |
wifi_config_pending = true
    |
pthread_cond_signal(state_cond)
    |
wifi_manager_thread
    |
Lưu cấu hình Wi-Fi
    |
Chuyển Soft AP -> Station


3. WEB -> RELAY CONTROL

HTTP POST /relay/N
    |
Validate relay ID và state
    |
relay_fd_mutex
    |
ioctl(/dev/gw_relay)
    |
Nếu thành công
    |
state_mutex
    |
Update relay_state[N-1]


4. SYSTEM STATE -> LED / DISPLAY

wifi_manager_thread
    |
Update SystemState
    |
    +------------------+
    |                  |
 led_thread       display_thread
    |                  |
/dev/gw_led        SPI0 / ST7789
    |                  |
GPIO27             TFT display
```

### 1.2. Mô tả kiến trúc

- `gateway_app` là một tiến trình C duy nhất, được systemd khởi chạy khi Raspberry Pi boot.
- Chương trình gồm 1 main thread và 5 worker thread.
- Các thread chia sẻ dữ liệu thông qua cấu trúc `SystemState`.
- `state_mutex` bảo vệ toàn bộ dữ liệu dùng chung trong `SystemState`.
- `state_cond` thông báo khi có yêu cầu chuyển đổi Wi-Fi.
- `relay_fd_mutex` bảo vệ các thao tác ioctl trên file descriptor relay.
- `wifi_manager_thread` là thread duy nhất được phép thực hiện các lệnh hệ thống liên quan đến Wi-Fi.
- Webserver chỉ tiếp nhận request và gửi yêu cầu cho Wi-Fi manager, không trực tiếp thực hiện quá trình kết nối Wi-Fi.
- LED và màn hình chỉ đọc trạng thái hệ thống, không tự ý thay đổi trạng thái Wi-Fi.
- Các driver nút nhấn, LED và relay được truy cập thông qua character device trong `/dev`.
- Màn hình ST7789 sử dụng SPI0 thông qua `/dev/spidev0.0`.

**Nguyên tắc thiết kế:**

1. Mỗi thread đảm nhiệm một nhóm chức năng riêng biệt.
2. Không giữ mutex trong lúc thực hiện I/O có thể block.
3. Chỉ Wi-Fi manager được quyền chuyển đổi chế độ Wi-Fi.
4. Chỉ cập nhật trạng thái phần mềm sau khi thao tác phần cứng thành công.
5. Các thao tác I/O và chuyển đổi Wi-Fi phải có timeout.
6. Khi shutdown, các worker phải kết thúc trước khi main giải phóng tài nguyên.

### 1.3. Cấu trúc dữ liệu dùng chung

```c
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

typedef enum {
    WIFI_DISCONNECTED,
    WIFI_CONNECTING,
    WIFI_CONNECTED,
    WIFI_SOFT_AP
} wifi_state_t;

typedef struct {
    char ssid[33];
    char password[65];
} wifi_request_t;

typedef struct {
    wifi_state_t wifi_state;

    char ssid[33];
    char ip[16];
    char ap_ssid[33];

    int relay_state[4];

    wifi_request_t request_wifi;

    bool wifi_config_pending;
    bool softap_requested;
    bool running;

    struct timespec last_progress[5];

} system_state_t;
```

**Ý nghĩa các trường:**

| Trường | Chức năng |
|---|---|
| `wifi_state` | Trạng thái Wi-Fi hiện tại |
| `ssid` | SSID Wi-Fi Station |
| `ip` | Địa chỉ IPv4 hiện tại |
| `ap_ssid` | SSID của Soft AP |
| `relay_state[4]` | Trạng thái ON/OFF của 4 relay |
| `request_wifi` | Cấu hình Wi-Fi mới nhận từ webserver |
| `wifi_config_pending` | Đánh dấu có yêu cầu cấu hình Wi-Fi mới |
| `softap_requested` | Đánh dấu yêu cầu chuyển sang Soft AP |
| `running` | Điều khiển vòng đời các worker |
| `last_progress[5]` | Timestamp theo dõi tiến triển của từng worker |

Mọi thao tác đọc/ghi các trường trong `SystemState` đều phải thực hiện khi đang giữ `state_mutex`.

`running` sử dụng kiểu `bool` thông thường. Signal handler chỉ đặt biến `volatile sig_atomic_t stop_requested`; main thread sẽ xử lý yêu cầu shutdown và cập nhật `running` dưới mutex.

Các buffer chứa password phải được xóa sau khi xử lý xong. Không ghi SSID/password vào syslog hoặc HTTP response.

---

## 2. Danh sách Process/Thread

| Tên | Loại (process/thread) | Vai trò | Tạo lúc nào | Kết thúc lúc nào | Giao tiếp với ai — qua kênh gì |
|---|---|---|---|---|---|
| `gateway_app` | Process | Khởi tạo tài nguyên, tạo và quản lý worker | systemd start | Sau khi toàn bộ worker join và cleanup | Các worker qua `SystemState`, mutex và condition variable |
| `btn_thread` | Thread | Đọc event GPIO, xác định nhấn giữ ≥5 giây | Sau khi mở `btn_fd` | Khi `running=false` | `wifi_manager_thread` qua `softap_requested` và `state_cond` |
| `wifi_manager_thread` | Thread | Quản lý Station/Soft AP, lưu cấu hình Wi-Fi | Sau khi khởi tạo tài nguyên | Sau khi dừng các tiến trình Wi-Fi con | Các thread qua `SystemState`, `state_mutex`, `state_cond` |
| `led_thread` | Thread | Điều khiển LED theo trạng thái Wi-Fi | Sau khi mở `led_fd` | Khi `running=false` | Đọc `wifi_state` qua `state_mutex`, điều khiển `/dev/gw_led` |
| `display_thread` | Thread | Hiển thị SSID/IP trên TFT | Sau khi SPI và GPIO sẵn sàng | Khi `running=false` | Đọc snapshot `SystemState`, ghi dữ liệu qua SPI0 |
| `webserver_thread` | Thread | Nhận HTTP request, cấu hình Wi-Fi và điều khiển relay | Sau khi socket listen thành công | Khi `running=false` | Wi-Fi manager qua `state_cond`; relay driver qua ioctl |

### 2.1. Dữ liệu dùng chung giữa các thread

| Thread | Dữ liệu đọc | Dữ liệu ghi |
|---|---|---|
| `btn_thread` | `running` | `softap_requested` |
| `wifi_manager_thread` | `softap_requested`, `wifi_config_pending`, `request_wifi`, `running` | `wifi_state`, `ssid`, `ip`, `ap_ssid` |
| `led_thread` | `wifi_state`, `running` | `last_progress` |
| `display_thread` | `wifi_state`, `ssid`, `ip`, `ap_ssid`, `relay_state`, `running` | `last_progress` |
| `webserver_thread` | `wifi_state`, `relay_state`, `running` | `request_wifi`, `wifi_config_pending`, `relay_state` sau ioctl thành công |

### 2.2. Khởi tạo tài nguyên

Main thread thực hiện theo thứ tự:

1. Cài đặt signal handling.
2. Khởi tạo `state_mutex`, `state_cond`, `relay_fd_mutex`.
3. Khởi tạo `SystemState`.
4. Đọc và kiểm tra file cấu hình Wi-Fi.
5. Mở `/dev/gw_btn`.
6. Mở `/dev/gw_led`.
7. Mở `/dev/gw_relay`.
8. Mở `/dev/spidev0.0` và cấu hình SPI.
9. Khởi tạo GPIO DC/RESET.
10. Tạo TCP socket, bind và listen port 8080.
11. Tạo lần lượt 5 worker thread.

Nếu các tài nguyên bắt buộc như button, LED, relay hoặc socket không khởi tạo được, main thực hiện cleanup và thoát với mã lỗi.

Nếu TFT không khởi tạo được sau 5 lần retry, chương trình tiếp tục hoạt động với LED và UART log.

### 2.3. Quản lý file descriptor

| File descriptor | Người mở | Thread sử dụng | Thời điểm đóng |
|---|---|---|---|
| `btn_fd` | Main | `btn_thread` | Sau khi join |
| `led_fd` | Main | `led_thread` | Sau khi join |
| `relay_fd` | Main | `webserver_thread` | Sau khi join webserver |
| `spi_fd` | Main | `display_thread` | Sau khi join |
| `listen_fd` | Main | `webserver_thread` | Sau khi join webserver |

Các FD chỉ được mở một lần lúc startup. Worker không tự ý mở hoặc đóng FD dùng chung. Main chỉ đóng FD sau khi các worker sử dụng FD đó đã kết thúc.

---

## 3. Resource Mapping — GPIO / I2C

Thiết kế sử dụng Raspberry Pi 3B, đánh số GPIO theo BCM và ghi kèm số chân vật lý trên đầu nối 40-pin.

**Lưu ý về phần cứng hiển thị:** Template có dòng OLED SSD1306/I2C làm ví dụ. Phần cứng được lựa chọn trong thiết kế này là TFT ST7789 2.8 inch, độ phân giải 240×320, giao tiếp SPI0; không sử dụng OLED SSD1306/I2C.

| Thiết bị | GPIO pin (dự kiến) | Cách khai báo | Ghi chú |
|---|---|---|---|
| Nút nhấn Smart Config | GPIO17, physical pin 11 | Device Tree overlay | Input, active-low, GPIO IRQ hai cạnh |
| LED trạng thái | GPIO27, physical pin 13 | Device Tree overlay | Output |
| Relay 1 | GPIO5, physical pin 29 | Device Tree overlay | Output, cấu hình polarity |
| Relay 2 | GPIO6, physical pin 31 | Device Tree overlay | Output, cấu hình polarity |
| Relay 3 | GPIO13, physical pin 33 | Device Tree overlay | Output, cấu hình polarity |
| Relay 4 | GPIO16, physical pin 36 | Device Tree overlay | Output, cấu hình polarity |
| TFT SCLK | GPIO11, physical pin 23 | SPI0 Device Tree | SPI clock |
| TFT MOSI | GPIO10, physical pin 19 | SPI0 Device Tree | SPI data |
| TFT CS | GPIO8, physical pin 24 | SPI0 Device Tree | SPI chip select |
| TFT DC | GPIO25, physical pin 22 | Device Tree overlay | Command/Data |
| TFT RESET | GPIO24, physical pin 18 | Device Tree overlay | Reset |
| TFT BLK | GPIO12, physical pin 32 | Device Tree overlay nếu cần | Backlight, tùy module thực tế |

### 3.1. Cấu hình TFT ST7789

- Loại màn hình: ST7789.
- Kích thước: 2.8 inch.
- Độ phân giải: 240×320.
- Giao tiếp: SPI 4-wire.
- SPI controller: SPI0.
- Device node: `/dev/spidev0.0`.
- Pixel format: RGB565.
- SPI mode: Mode 0.
- Bits per word: 8.
- Clock khởi đầu: 8MHz.

`display_thread` sử dụng ioctl để cấu hình SPI mode, tốc độ clock và bits-per-word.

GPIO25 điều khiển DC, GPIO24 điều khiển RESET. Khi gửi command, DC ở mức 0; khi gửi data/pixel, DC ở mức 1.

Dung lượng một frame RGB565:

\[
240 \times 320 \times 2 = 153600\text{ bytes}
\]

Dữ liệu được gửi theo từng chunk tối đa 4096 bytes. Không sử dụng framebuffer `/dev/fb*` trong phương án này.

### 3.2. Backlight BLK

- Nếu BLK trên module nối cố định 3.3V: không cần GPIO12, backlight luôn bật khi cấp nguồn.
- Nếu module đưa BLK ra chân điều khiển: có thể nối GPIO12 nếu mức điện áp và dòng phù hợp.
- Backlight phải hiển thị được ở cả Station và Soft AP vì người dùng cần nhìn SSID để cấu hình.
- Không tắt BLK khi gateway đang ở Soft AP.

### 3.3. Lưu ý điện áp

- GPIO Raspberry Pi sử dụng logic 3.3V.
- Không đưa trực tiếp tín hiệu 5V vào GPIO.
- Relay module phải hỗ trợ mức điều khiển 3.3V hoặc có mạch đệm phù hợp.
- Không cấp tải relay trực tiếp từ GPIO.
- Phải xác định relay active-high hay active-low trước khi cấu hình driver.

---

## 4. Thiết kế từng driver char device

### 4.1. Button Driver — `/dev/gw_btn` (P1-M1)

**Chức năng:** Phát hiện thao tác nhấn giữ nút ít nhất 5 giây để chuyển gateway sang Soft AP.

**Phần cứng:**

- GPIO17 cấu hình input.
- Nút nhấn active-low, có điện trở kéo lên 3.3V.
- GPIO được khai báo qua Device Tree overlay, không hardcode trực tiếp trong logic driver.

**Cơ chế hoạt động:**

- Driver đăng ký interrupt theo cả hai cạnh.
- Cạnh xuống: bắt đầu nhấn.
- Cạnh lên: kết thúc nhấn.
- Interrupt handler chỉ ghi nhận event và đánh thức wait queue.
- Không thực hiện xử lý nặng hoặc sleep trong interrupt handler.
- Userspace `btn_thread` tính thời gian giữ nút bằng timestamp monotonic từ hai event.

**Các thao tác:**

- `open()`: mở character device.
- `read()`: trả về event gồm mức GPIO, loại cạnh và timestamp monotonic.
- `write()`: không sử dụng.
- `ioctl()`: không bắt buộc trong phiên bản thiết kế này.

**Pseudocode userspace:**

```c
if (event.type == GPIO_FALLING_EDGE) {
    press_time = event.timestamp;
}

if (event.type == GPIO_RISING_EDGE) {
    release_time = event.timestamp;

    if (release_time - press_time >= 5 seconds) {
        pthread_mutex_lock(&state_mutex);

        state.softap_requested = true;

        pthread_cond_signal(&state_cond);

        pthread_mutex_unlock(&state_mutex);
    }
}
```

**Debounce:**

- Loại bỏ cạnh giả có khoảng cách dưới 20ms.
- Không sử dụng polling hoặc sleep để đo thời gian giữ.
- Timestamp của cạnh nhấn hợp lệ được giữ nguyên.

### 4.2. LED Driver — `/dev/gw_led` (P1-M2)

GPIO27 được cấu hình output và khai báo qua Device Tree overlay.

Driver hỗ trợ 3 trạng thái:

| Mode | Hoạt động |
|---|---|
| `LED_OFF` | Tắt LED |
| `LED_ON` | Sáng liên tục |
| `LED_BLINK` | Nháy chu kỳ 500ms |

Trong chế độ BLINK:

- ON: 250ms.
- OFF: 250ms.

Driver sử dụng delayed work/workqueue hoặc timer để tạo nhịp nháy, không sử dụng busy-wait.

**Các thao tác:**

- `open()`: mở character device.
- `write()`: nhận mode `LED_OFF`, `LED_ON`, `LED_BLINK`.
- `read()`: không bắt buộc.
- `ioctl()`: không bắt buộc trong phiên bản thiết kế này.

Khi nhận mode mới, driver phải hủy lịch nháy cũ trước khi áp dụng trạng thái mới.

**Ánh xạ trạng thái Wi-Fi sang LED:**

| Wi-Fi state | LED mode |
|---|---|
| `WIFI_CONNECTING` | `LED_BLINK` |
| `WIFI_CONNECTED` | `LED_ON` |
| `WIFI_DISCONNECTED` | `LED_OFF` |
| `WIFI_SOFT_AP` | `LED_OFF` |

`led_thread` kiểm tra trạng thái mỗi 100ms và chỉ gửi lệnh xuống driver khi mode thay đổi.

### 4.3. Relay Driver — `/dev/gw_relay` (P1-M3)

Driver quản lý độc lập 4 GPIO:

- GPIO5: Relay 1.
- GPIO6: Relay 2.
- GPIO13: Relay 3.
- GPIO16: Relay 4.

Các GPIO được khai báo qua Device Tree overlay, không hardcode trong logic driver.

Driver cung cấp ioctl API:

```c
#define GW_RELAY_IOC_SET \
    _IOW('R', 1, struct relay_ioctl_data)

#define GW_RELAY_IOC_GET \
    _IOWR('R', 2, struct relay_ioctl_data)

struct relay_ioctl_data {
    __u32 id;
    __u32 state;
};
```

Quy ước:

| Parameter | Giá trị |
|---|---|
| Relay ID | 1–4 |
| OFF | 0 |
| ON | 1 |

**Các thao tác:**

- `open()`: mở character device.
- `release()`: đóng character device.
- `read()`: không bắt buộc.
- `write()`: không sử dụng.
- `ioctl()`: nhận lệnh SET/GET trạng thái relay.

**Xử lý ioctl:**

1. Nhận ioctl request.
2. Kiểm tra relay ID.
3. Kiểm tra state.
4. Ánh xạ ID tới GPIO tương ứng.
5. Chuyển logical ON/OFF thành mức điện vật lý theo polarity.
6. Cập nhật GPIO.
7. Trả kết quả cho userspace.

Nếu ID hoặc state không hợp lệ, trả về `-EINVAL`.

**Yêu cầu an toàn:**

- Mỗi relay có trạng thái độc lập.
- Không làm thay đổi trạng thái relay khác.
- Khởi tạo tất cả relay ở trạng thái logical OFF.
- Polarity được cấu hình theo module relay thực tế.
- Webserver chỉ cập nhật `relay_state[]` sau khi ioctl thành công.

### 4.4. Display — TFT ST7789 2.8 inch (P1-M7)

- Màn hình sử dụng độ phân giải 240×320, giao tiếp SPI 4-wire.
- Sử dụng SPI0 của Raspberry Pi: SCLK = GPIO11, MOSI = GPIO10, CS = GPIO8.
- GPIO25 điều khiển DC; GPIO24 điều khiển RESET.
- GPIO12 có thể điều khiển BLK nếu module hỗ trợ và yêu cầu mức logic 3.3V.
- Userspace `display_thread` mở `/dev/spidev0.0`, cấu hình SPI bằng ioctl.
- Khi gửi command, kéo DC xuống mức 0; khi gửi dữ liệu hoặc pixel, kéo DC lên mức 1.
- RESET được điều khiển theo trình tự khởi tạo của ST7789.
- Sau khi khởi tạo controller, thiết lập vùng ghi và gửi dữ liệu pixel RGB565.
- Không sử dụng framebuffer `/dev/fb*` trong phương án này.

**Nội dung hiển thị:**

Station:

```text
Wi-Fi Connected
SSID: <wifi_ssid>
IP: 192.168.x.x
```

Soft AP:

```text
Smart Config
Connect to:
<ap_ssid>
192.168.4.1:8080
```

- Font bitmap 16px cho tiêu đề.
- Font bitmap 12px cho SSID/IP.
- Snapshot trạng thái mỗi 200ms.
- Chỉ redraw khi nội dung thay đổi để giảm SPI traffic.
- Nếu màn hình lỗi, ghi log và tiếp tục vận hành gateway bằng LED/UART.

---

## 5. Luồng Smart Config (Soft AP)

### 5.1. Khởi động gateway

1. systemd khởi chạy `gateway_app`.
2. Main khởi tạo mutex, condition variable và các file descriptor.
3. Đọc file cấu hình Wi-Fi đã lưu.
4. Kiểm tra magic, version, độ dài trường và CRC32.
5. Nếu cấu hình hợp lệ, đặt trạng thái `WIFI_CONNECTING`.
6. Nếu chưa có cấu hình hoặc cấu hình lỗi, yêu cầu khởi động Soft AP.
7. `wifi_manager_thread` thực hiện bootstrap Wi-Fi.
8. Nếu kết nối Station thành công, cập nhật SSID/IP và `WIFI_CONNECTED`.
9. Nếu kết nối thất bại, chuyển sang Soft AP.

LED và màn hình được cập nhật theo trạng thái thực tế:

- Connecting: LED nháy 500ms.
- Connected: LED sáng liên tục.
- Disconnected/Soft AP: LED tắt.

### 5.2. Chuyển Station → Soft AP

Khi người dùng giữ nút ít nhất 5 giây:

1. GPIO17 phát sinh interrupt.
2. Driver `/dev/gw_btn` ghi nhận cạnh nhấn và cạnh thả.
3. `btn_thread` tính thời gian giữ bằng monotonic timestamp.
4. Nếu thời gian giữ ≥5 giây, đặt `softap_requested = true`.
5. Gửi tín hiệu qua `state_cond`.
6. `wifi_manager_thread` thức dậy và xử lý yêu cầu.
7. Dừng `wpa_supplicant@wlan0`.
8. Xác nhận service đã dừng.
9. Xóa cấu hình IP Station cũ nếu cần.
10. Gán địa chỉ `192.168.4.1/24` cho `wlan0`.
11. Khởi động `hostapd`.
12. Kiểm tra `hostapd` active.
13. Khởi động `dnsmasq`.
14. Kiểm tra `dnsmasq` active.
15. Cập nhật `wifi_state = WIFI_SOFT_AP`.

SSID được tạo theo device ID, lấy từ 4 byte cuối của MAC address wlan0.

Ví dụ:

```text
DevLinux_GW_a1b2c3d4
```

Mẫu cấu hình hostapd:

```ini
interface=wlan0
driver=nl80211
ssid=DevLinux_GW_<device_id>
hw_mode=g
channel=6
auth_algs=1
wpa=0
```

Mẫu cấu hình dnsmasq:

```ini
interface=wlan0
dhcp-range=192.168.4.2,192.168.4.20,255.255.255.0,24h
```

Người dùng kết nối vào Soft AP và truy cập:

```text
http://192.168.4.1:8080
```

### 5.3. Chuyển Soft AP → Station

Khi nhận `POST /wifi-config`:

1. Webserver kiểm tra SSID/password.
2. Gửi request vào `SystemState`.
3. Đánh thức `wifi_manager_thread`.
4. Dừng `hostapd`.
5. Dừng `dnsmasq`.
6. Xác nhận hai service đã dừng.
7. Lưu cấu hình Wi-Fi.
8. Khởi động `wpa_supplicant@wlan0`.
9. Yêu cầu DHCP client lấy IPv4.
10. Kiểm tra trạng thái kết nối.
11. Nếu thành công, cập nhật `WIFI_CONNECTED`.
12. Nếu thất bại, cleanup Station và quay lại Soft AP.

Điều kiện xác nhận Station thành công:

- `wpa_state=COMPLETED`.
- Interface `wlan0` có IPv4 hợp lệ.
- DHCP hoàn thành.

Không chỉ dựa vào `wpa_state=COMPLETED`, vì thiết bị có thể đã association nhưng chưa nhận được IP.

### 5.4. Timeout và xử lý lỗi Wi-Fi

Sử dụng `CLOCK_MONOTONIC` kết hợp `timerfd` và `poll()` để kiểm soát timeout.

| Hoạt động | Timeout |
|---|---:|
| Khởi động hostapd | 10 giây |
| Khởi động dnsmasq | 10 giây |
| Kết nối Station và lấy DHCP | 20 giây |
| Chờ tiến trình con dừng | 2 giây |
| Chu kỳ kiểm tra shutdown | Tối đa 500ms |

**Cơ chế xử lý:**

- Nếu hostapd/dnsmasq không active đúng hạn, cleanup và retry tối đa 2 lần.
- Nếu Station không có kết nối hoặc IP trước deadline 20 giây, dừng Station và chuyển lại Soft AP.
- Không để hostapd và wpa_supplicant cùng hoạt động trên wlan0.
- Mọi tiến trình con được quản lý bằng `fork()` + `execvp()`.
- Dùng `waitpid()` để kiểm tra exit status và reap tiến trình con.
- Không sử dụng `system()` trong các thao tác cần kiểm tra kết quả.

Khi shutdown:

- Gửi SIGTERM cho tiến trình con.
- Chờ tối đa 2 giây.
- Nếu chưa dừng, gửi SIGKILL.
- Gọi `waitpid()` để thu hồi tiến trình.

### 5.5. Vòng lặp xử lý request của Wi-Fi manager

Wi-Fi manager thực hiện bootstrap một lần khi khởi động, sau đó đi vào vòng chờ request.

```c
/* Bootstrap */
if (load_wifi_config(&boot_cfg) == 0) {
    set_wifi_state(WIFI_CONNECTING);

    if (connect_station_with_deadline(&boot_cfg, 20) != 0) {
        switch_to_softap_with_deadline();
    }
} else {
    switch_to_softap_with_deadline();
}

secure_zero(&boot_cfg, sizeof(boot_cfg));

/* Runtime request loop */
for (;;) {
    wifi_request_t req = {0};
    bool do_softap = false;
    bool do_wifi_config = false;

    pthread_mutex_lock(&state_mutex);

    while (state.running &&
           !state.softap_requested &&
           !state.wifi_config_pending) {
        pthread_cond_wait(&state_cond, &state_mutex);
    }

    if (!state.running) {
        pthread_mutex_unlock(&state_mutex);
        break;
    }

    do_softap = state.softap_requested;
    state.softap_requested = false;

    if (state.wifi_config_pending) {
        req = state.request_wifi;

        secure_zero(&state.request_wifi,
                    sizeof(state.request_wifi));

        state.wifi_config_pending = false;
        do_wifi_config = true;
    }

    pthread_mutex_unlock(&state_mutex);

    if (do_softap) {
        switch_to_softap_with_deadline();
    } else if (do_wifi_config) {
        switch_to_station_with_deadline(&req);

        secure_zero(&req, sizeof(req));
    }
}
```

**Chính sách ưu tiên request:**

- Nếu đồng thời có yêu cầu Soft AP và Wi-Fi config, ưu tiên Soft AP.
- Yêu cầu Wi-Fi config được giữ lại cho vòng xử lý kế tiếp.
- Nếu có nhiều POST `/wifi-config` trước khi manager lấy request, sử dụng chính sách last request wins.
- Không xóa request chưa được xử lý.
- Không giữ `state_mutex` trong lúc thực hiện các lệnh hệ thống hoặc chờ Wi-Fi.

### 5.6. Lưu và tự kết nối lại Wi-Fi (P1-M6)

File cấu hình:

```text
/etc/devlinux/wifi.conf
```

Quyền truy cập:

```text
0600
```

Cấu trúc dữ liệu:

```c
struct wifi_config_file {
    uint32_t magic;
    uint16_t version;
    uint16_t data_len;

    char ssid[33];
    char password[65];

    uint32_t crc32;
};
```

| Trường | Chức năng |
|---|---|
| `magic` | Nhận diện file cấu hình hợp lệ |
| `version` | Phiên bản định dạng |
| `data_len` | Độ dài dữ liệu |
| `ssid` | Tên Wi-Fi |
| `password` | Mật khẩu Wi-Fi |
| `crc32` | Kiểm tra corruption |

Giá trị magic:

```c
#define WIFI_CONFIG_MAGIC 0x47575431
```

**Quy trình ghi file:**

1. So sánh cấu hình mới với cấu hình cũ.
2. Nếu không thay đổi, không ghi lại để giảm write wear trên SD card.
3. Tạo file tạm cùng filesystem.
4. Đặt permission 0600.
5. Ghi đầy đủ cấu trúc dữ liệu.
6. Gọi `fsync(temp_fd)`.
7. Đóng file tạm.
8. `rename()` file tạm thành file chính.
9. Mở thư mục cha và gọi `fsync(dir_fd)`.
10. Chỉ xác nhận lưu thành công khi các bước trên hoàn tất.

**Quy trình kiểm tra lúc boot:**

1. Đọc file cấu hình.
2. Kiểm tra magic.
3. Kiểm tra version.
4. Kiểm tra data length.
5. Kiểm tra null terminator.
6. Tính và kiểm tra CRC32.
7. Nếu hợp lệ, sử dụng cấu hình.
8. Nếu không hợp lệ, backup file lỗi và chuyển sang Soft AP.

File backup:

```text
/etc/devlinux/wifi.conf.bak
```

Nếu backup cũ tồn tại, đổi tên thành `.bak.1` trước khi lưu bản mới nhất.

CRC32 chỉ phát hiện corruption ngoài ý muốn, không phải phương pháp mã hóa password. File vẫn cần permission 0600 và quyền truy cập root.

---

## 6. Thiết kế Webserver

### 6.1. Giao thức và cách triển khai

- HTTP thô trên TCP socket bằng C.
- Không sử dụng Flask, Express hoặc framework web.
- Bind port `8080`.
- Listen và accept tuần tự.
- Bind `0.0.0.0:8080` để truy cập qua Soft AP và Station.
- Mỗi response gồm status line, header và body.
- Có `Content-Length` và `Connection: close`.

Webserver sử dụng `poll()` để kiểm tra listen socket, timeout 500ms nhằm đảm bảo thread có thể thoát khi shutdown.

**Giới hạn request:**

| Thành phần | Giới hạn |
|---|---:|
| HTTP header | 2048 bytes |
| HTTP body | 4096 bytes |
| SSID | 1–32 bytes |
| Password | Tối đa 64 bytes |
| Timeout mỗi lần đọc | 2 giây |
| Tổng thời gian request | 5 giây |

### 6.2. HTTP parser

Parser thực hiện:

1. Đọc request line.
2. Tách METHOD và PATH.
3. Đọc header.
4. Xác định `Content-Length`.
5. Đọc đủ body qua nhiều lần `recv()`.
6. Decode URL-encoded form.
7. Validate dữ liệu.
8. Trả response phù hợp.

Đối với `application/x-www-form-urlencoded`:

- Tách các trường bằng `&`.
- Tách key/value bằng `=`.
- Decode `%XX`.
- Decode `+` thành khoảng trắng.

Các mã HTTP:

| Status | Ý nghĩa |
|---|---|
| `200 OK` | Request thành công |
| `400 Bad Request` | Request sai định dạng |
| `404 Not Found` | Endpoint không tồn tại |
| `413 Payload Too Large` | Body vượt giới hạn |
| `500 Internal Server Error` | Lỗi thao tác driver hoặc xử lý nội bộ |

### 6.3. Danh sách endpoint

| Method | Endpoint | Chế độ | Chức năng |
|---|---|---|---|
| GET | `/` | Soft AP | Hiển thị form cấu hình Wi-Fi |
| POST | `/wifi-config` | Soft AP | Gửi cấu hình Wi-Fi mới |
| GET | `/` | Station | Hiển thị trạng thái 4 relay |
| POST | `/relay/1` | Station | Điều khiển relay 1 |
| POST | `/relay/2` | Station | Điều khiển relay 2 |
| POST | `/relay/3` | Station | Điều khiển relay 3 |
| POST | `/relay/4` | Station | Điều khiển relay 4 |

Body relay:

```text
state=on
```

hoặc:

```text
state=off
```

### 6.4. Giao tiếp với Wi-Fi manager

Khi nhận `POST /wifi-config`:

1. Validate SSID/password.
2. Khóa `state_mutex`.
3. Copy dữ liệu vào `state.request_wifi`.
4. Đặt `wifi_config_pending = true`.
5. Gọi `pthread_cond_signal()`.
6. Unlock mutex.
7. Trả HTTP response thông báo đang xử lý.

Webserver không gọi `systemctl`, không tự khởi động wpa_supplicant và không chờ quá trình kết nối Wi-Fi.

### 6.5. Giao tiếp với relay driver

Main mở `/dev/gw_relay` đúng một lần lúc startup và giữ FD trong suốt vòng đời ứng dụng.

Khi có request:

```text
HTTP POST /relay/N
        |
Validate ID và state
        |
pthread_mutex_lock(relay_fd_mutex)
        |
ioctl(relay_fd, GW_RELAY_IOC_SET, ...)
        |
pthread_mutex_unlock(relay_fd_mutex)
        |
Nếu ioctl thành công
        |
pthread_mutex_lock(state_mutex)
        |
Update relay_state[N-1]
        |
pthread_mutex_unlock(state_mutex)
```

Nếu ioctl thất bại:

- Không cập nhật `relay_state[]`.
- Trả HTTP 500.
- Giữ nguyên trạng thái hiển thị trước đó.

### 6.6. HTML giao diện

**Soft AP — Form cấu hình Wi-Fi**

```html
<form method="POST" action="/wifi-config">
  <label>Wi-Fi SSID</label>
  <input name="ssid" maxlength="32" required>

  <label>Password</label>
  <input name="password" type="password" maxlength="64">

  <button type="submit">OK</button>
</form>
```

**Station — Điều khiển relay**

```html
<form method="POST" action="/relay/1">
  <select name="state">
    <option value="on">ON</option>
    <option value="off">OFF</option>
  </select>

  <button type="submit">Relay 1</button>
</form>
```

Tạo tương tự cho relay 2, 3 và 4.

HTML được nhúng dưới dạng hằng chuỗi C, không cần file HTML riêng hoặc template engine.

Không phản hồi password về trình duyệt và không ghi password vào log.

---

## 7. Đồng bộ hoá & Race Condition

### 7.1. Bảng dữ liệu dùng chung

| Dữ liệu/tài nguyên dùng chung | Thread truy cập | Cách đồng bộ |
|---|---|---|
| `wifi_state` | `wifi_manager_thread` ghi; LED/display/web đọc | `state_mutex` |
| `ssid`, `ip`, `ap_ssid` | `wifi_manager_thread` ghi; display/web đọc | `state_mutex`; đọc bằng snapshot |
| `relay_state[4]` | Web ghi sau ioctl thành công; display đọc | `state_mutex` |
| `softap_requested` | Button ghi; Wi-Fi manager đọc | `state_mutex` + `state_cond` |
| `wifi_config_pending` | Web ghi; Wi-Fi manager đọc | `state_mutex` + `state_cond` |
| `request_wifi` | Web ghi; Wi-Fi manager đọc | `state_mutex` |
| `running` | Main ghi; worker đọc | `state_mutex` |
| `relay_fd` | Main mở; web sử dụng | `relay_fd_mutex` |
| Wi-Fi services | Wi-Fi manager | Single-thread ownership |

### 7.2. Quy tắc đồng bộ

1. Không đọc hoặc ghi dữ liệu dùng chung nếu chưa khóa `state_mutex`.
2. Khi cần hiển thị hoặc gửi HTTP response, copy snapshot vào biến cục bộ rồi unlock mutex.
3. Không giữ mutex khi gọi lệnh hệ thống, chờ Wi-Fi, đọc/ghi socket hoặc thao tác phần cứng có thể block.
4. Tất cả `pthread_cond_wait()` phải nằm trong vòng `while` kiểm tra predicate để xử lý spurious wakeup.
5. Không gọi mutex, cấp phát bộ nhớ hoặc hàm có thể block trong interrupt handler.
6. Mọi ioctl trên `relay_fd` được bảo vệ bởi `relay_fd_mutex`.
7. Không cập nhật `relay_state[]` trước khi ioctl thành công.
8. Không đóng FD khi worker còn sử dụng.

### 7.3. Sử dụng condition variable

```c
pthread_mutex_lock(&state_mutex);

while (state.running &&
       !state.softap_requested &&
       !state.wifi_config_pending) {

    pthread_cond_wait(&state_cond, &state_mutex);
}

if (!state.running) {
    pthread_mutex_unlock(&state_mutex);
    return NULL;
}

/* Copy request vào biến local */

pthread_mutex_unlock(&state_mutex);

/* Xử lý request sau khi unlock */
```

`pthread_cond_wait()` tự động nhả mutex khi chờ và khóa lại mutex trước khi trả về.

Do đó, luôn kiểm tra lại điều kiện trong `while`, không sử dụng `if` đơn lẻ.

### 7.4. Bảo vệ relay file descriptor

- `relay_fd` chỉ mở một lần lúc startup.
- Mọi ioctl được tuần tự hóa bởi `relay_fd_mutex`.
- Main chỉ đóng FD sau khi `webserver_thread` đã join.
- Không cho phép thread khác tự mở hoặc đóng FD.
- Driver kernel vẫn phải có cơ chế bảo vệ GPIO nội bộ; mutex userspace không thay thế việc đồng bộ bên trong driver.

Không giữ đồng thời `state_mutex` và `relay_fd_mutex` trong luồng xử lý relay thông thường. Hai critical section được thực hiện riêng biệt để tránh deadlock.

### 7.5. Watchdog

Main thread đóng vai trò supervisor, không cần tạo thêm watchdog thread thứ sáu.

Mỗi worker cập nhật timestamp `last_progress[i]` theo `CLOCK_MONOTONIC` dưới `state_mutex` khi hoàn thành một bước tiến triển thực sự.

- Main kiểm tra mỗi 5 giây.
- Ngưỡng stale mặc định: 30 giây.
- Loại trừ các khoảng chờ có deadline đã được thiết kế.
- Nếu worker không tiến triển vượt ngưỡng, ghi `LOG_ERR` qua syslog.
- Đặt `fatal_worker_stall = true`.
- Yêu cầu shutdown hợp tác.
- Thoát với mã lỗi khác 0 để systemd restart service.

Không tự ý `pthread_cancel()` hoặc restart thread vì thread có thể đang giữ mutex hoặc FD.

---

## 8. Edge Case / Failure Handling dự kiến

| Tình huống | Cách xử lý dự kiến |
|---|---|
| Sai password Wi-Fi khi Smart Config | Station timeout 20 giây, cleanup và fallback Soft AP |
| Mất điện giữa lúc đang ghi file cấu hình Wi-Fi | Ghi file tạm, `fsync()` file, `rename()` nguyên tử và `fsync()` thư mục cha; kiểm tra CRC32 lúc boot |
| Webserver nhận request không hợp lệ | Validate METHOD/PATH/body; trả 400, 404 hoặc 413 phù hợp |
| Nhấn giữ nút trong lúc relay đang bật | Chỉ gửi yêu cầu chuyển Soft AP; không thay đổi trạng thái relay. Relay giữ trạng thái hiện tại cho đến khi có lệnh điều khiển mới hoặc hệ thống shutdown |
| GPIO button bounce | Debounce 20ms, không phát sinh request giả |
| Nhấn nút dưới 5 giây | Không chuyển Soft AP |
| Nhấn giữ nút ≥5 giây | Đặt `softap_requested` và đánh thức Wi-Fi manager |
| hostapd không khởi động | Timeout 10 giây, cleanup và retry tối đa 2 lần |
| dnsmasq không khởi động | Cleanup service, retry có giới hạn |
| hostapd và wpa_supplicant xung đột | Wi-Fi manager dừng service cũ trước khi khởi động service mới |
| DHCP không cấp IP | Timeout 20 giây, fallback Soft AP |
| ioctl relay thất bại | Không update `relay_state[]`, trả HTTP 500 |
| Relay ID không hợp lệ | Driver trả `-EINVAL` |
| Hai request relay đồng thời | Serialize ioctl bằng `relay_fd_mutex` |
| Relay active-low | Cấu hình polarity theo phần cứng thực tế |
| SPI không tồn tại lúc boot | Retry 5 lần, sau đó fallback sang LED/UART |
| TFT không phản hồi | Ghi log, disable display và tiếp tục vận hành gateway |
| HTTP body vượt 4096 bytes | Trả HTTP 413 |
| HTTP request sai định dạng | Trả HTTP 400 |
| Endpoint không tồn tại | Trả HTTP 404 |
| Client gửi dữ liệu quá chậm | Timeout socket |
| Nhiều cấu hình Wi-Fi liên tiếp | Last request wins |
| File config sai magic/version/CRC | Không sử dụng cấu hình, backup file lỗi và vào Soft AP |
| SIGTERM khi đang chuyển Wi-Fi | Dừng tiến trình con, kết thúc worker, join rồi cleanup |
| Worker không tiến triển | Watchdog ghi log, shutdown có kiểm soát và để systemd restart |
| BLK không có GPIO điều khiển | Nối theo thiết kế module, không cần GPIO12 |

### 8.1. Shutdown sequence

Signal handler chỉ đặt:

```c
volatile sig_atomic_t stop_requested = 1;
```

Không gọi mutex, printf, close hoặc hàm không async-signal-safe trong signal handler.

Main thread xử lý yêu cầu shutdown theo trình tự:

**Bước 1 — Yêu cầu dừng worker**

```c
pthread_mutex_lock(&state_mutex);

state.running = false;
state.wifi_config_pending = false;
state.softap_requested = false;

secure_zero(&state.request_wifi,
            sizeof(state.request_wifi));

pthread_cond_broadcast(&state_cond);

pthread_mutex_unlock(&state_mutex);
```

**Bước 2 — Đánh thức các thread đang chờ**

| Thread | Cơ chế thoát |
|---|---|
| `btn_thread` | `poll()` timeout tối đa 500ms |
| `wifi_manager_thread` | `pthread_cond_broadcast()` và kiểm tra running giữa các bước |
| `led_thread` | Kiểm tra running mỗi 100ms |
| `display_thread` | Kiểm tra running giữa các chunk SPI |
| `webserver_thread` | `poll()` listen socket tối đa 500ms, client socket có timeout |

**Bước 3 — Dừng tiến trình con**

`wifi_manager_thread` chịu trách nhiệm:

1. Gửi SIGTERM cho các tiến trình con.
2. Chờ tối đa 2 giây.
3. Gửi SIGKILL nếu cần.
4. Gọi `waitpid()` để reap.
5. Không để lại tiến trình con do ứng dụng tạo ra.

**Bước 4 — Join toàn bộ worker**

```c
pthread_join(btn_tid, NULL);
pthread_join(wifi_tid, NULL);
pthread_join(led_tid, NULL);
pthread_join(display_tid, NULL);
pthread_join(web_tid, NULL);
```

**Bước 5 — Giải phóng tài nguyên**

Chỉ sau khi toàn bộ worker đã join:

```c
close(btn_fd);
close(led_fd);
close(relay_fd);
close(spi_fd);
close(listen_fd);

free(display_buffer); /* Nếu có cấp phát */

pthread_mutex_destroy(&relay_fd_mutex);
pthread_cond_destroy(&state_cond);
pthread_mutex_destroy(&state_mutex);
```

**Nguyên tắc:**

- Không đóng FD trước khi thread sử dụng nó kết thúc.
- Không giải phóng buffer khi display thread vẫn đang render.
- Không destroy mutex khi vẫn có thread đang sử dụng.
- Không dùng `pthread_cancel()` làm cơ chế shutdown chính.
- Ưu tiên shutdown hợp tác và I/O có timeout.

`spidev` là syscall đồng bộ; userspace không thể đảm bảo ngắt cưỡng bức mọi trường hợp syscall bị kẹt trong kernel. `TimeoutStopSec=15` của systemd là giới hạn bảo vệ bên ngoài nếu quá trình shutdown không hoàn thành.

---

## 9. Bảng đối chiếu Requirement Coverage

| Requirement ID | Mô tả ngắn | Đề cập ở mục | Ghi chú |
|---|---|---|---|
| P1-M1 | Driver nút nhấn, GPIO interrupt, giữ ≥5s | 2, 3, 4.1, 5.2 | GPIO17 IRQ hai cạnh; userspace đo thời gian bằng monotonic timestamp; debounce 20ms |
| P1-M2 | Driver LED 3 trạng thái | 2, 3, 4.2, 5.1 | OFF / ON / BLINK 500ms; timer/workqueue |
| P1-M3 | Driver 4 relay | 2, 3, 4.3, 6.5 | GPIO5/6/13/16; ioctl điều khiển độc lập; kiểm tra ID |
| P1-M4 | Chuyển đổi Soft AP ↔ Station | 1, 2, 5.1–5.5 | Wi-Fi manager quản lý hostapd, dnsmasq, wpa_supplicant; timeout và fallback |
| P1-M5 | Webserver (config Wi-Fi + điều khiển relay) | 1, 2, 6 | HTTP thô qua TCP socket; form Wi-Fi và 4 endpoint relay |
| P1-M6 | Lưu Wi-Fi, tự kết nối lại | 5.1, 5.3, 5.6, 8 | Atomic rename, fsync, magic, version, CRC32; tự kết nối khi boot |
| P1-M7 | Màn hình hiển thị đúng 2 trạng thái | 1, 2, 3, 4.4 | TFT ST7789 SPI0: Station hiển thị SSID/IP; Soft AP hiển thị SSID AP và địa chỉ cấu hình |
| P1-M8 | LED phản ánh đúng trạng thái realtime | 2, 4.2, 5.1 | Connecting: nháy; Connected: sáng; Disconnected/Soft AP: tắt |
| P1-M9 | systemd service | 1, 2, 8 | Tự khởi động, xử lý SIGTERM, join worker, cleanup và restart khi lỗi |

---

## 10. Rủi ro em thấy khó nhất trong project này

Rủi ro lớn nhất là chuyển đổi ổn định giữa Soft AP và Station, đặc biệt khi Wi-Fi sai mật khẩu hoặc DHCP không cấp được IP; cần kiểm soát timeout, dừng đúng các service và fallback về Soft AP. Phần driver GPIO interrupt và đồng bộ trạng thái giữa các thread cũng cần kiểm thử kỹ để tránh race condition. Với màn hình ST7789, cần kiểm tra đúng trình tự khởi tạo, SPI mode, tốc độ clock, định dạng RGB565 và timing của các chân DC/RESET để tránh màn hình trắng hoặc hiển thị sai màu.