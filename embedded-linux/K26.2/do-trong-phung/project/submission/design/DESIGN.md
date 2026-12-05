# DESIGN.md — Project 1: IoT Gateway SmartHome

**Học viên:** Đỗ Trọng Phụng | **Ngày nộp:** 03/12/2026

> Thiết kế sử dụng màn hình **TFT LCD 2.8 inch ST7789, độ phân giải 240×320, giao tiếp SPI**; dựa trên `P1_PROBLEM_STATEMENT.md`, `P1_DESIGN_TEMPLATE.md` và sơ đồ chân Raspberry Pi 3B `RP2_Pinout.webp`.
> Các chân GPIO trong tài liệu sử dụng cách đánh số **BCM GPIO**, đồng thời ghi kèm số chân vật lý 40-pin.

---

## 0. Assumptions / Hardware Prerequisites

Thiết kế này được chốt theo phần cứng thực tế của project. Trước khi triển khai driver và mở PR, cần xác nhận các điều kiện sau:

| Hạng mục | Giả định phần cứng / cấu hình | Điều kiện cần xác nhận |
|---|---|---|
| Board | Raspberry Pi 3 Model B | Đúng phiên bản board và sơ đồ chân 40-pin |
| Wi-Fi | Interface `wlan0` | Chip/driver hỗ trợ AP mode (`nl80211`); kiểm tra bằng `iw list` trước khi triển khai Soft AP |
| LCD | TFT LCD 2.8 inch, 240×320, controller ST7789, SPI 4-wire | Đây là phần cứng thực tế đang sử dụng; không phải OLED SSD1306/I2C. Xác nhận pinout module, mức logic 3.3V, thứ tự màu RGB/BGR và hướng quét |
| LCD SPI | SPI0: SCLK GPIO11, MOSI GPIO10, CS GPIO8; DC GPIO25; RESET GPIO24 | Module phải có các chân tương ứng. ST7789 không cần MISO trong luồng ghi pixel thông thường |
| LCD Backlight | BL/BLK có thể luôn nối nguồn hoặc đưa ra chân điều khiển | Chỉ dùng GPIO12 nếu module thực sự có chân BLK điều khiển được và dòng/mức logic phù hợp |
| Button | GPIO17, active-low | Nhấn nối GPIO xuống GND; xác nhận pull-up và debounce |
| LED | GPIO27 | Xác nhận LED rời/module và điện trở hạn dòng, polarity |
| Relay | GPIO5, GPIO6, GPIO13, GPIO16 | Xác nhận từng kênh active-high hay active-low theo datasheet và đo thực tế; GPIO chỉ điều khiển input module, không cấp tải relay trực tiếp |
| Logic level | GPIO Raspberry Pi là 3.3V | Không đưa tín hiệu 5V vào GPIO; relay module phải nhận được mức điều khiển 3.3V hoặc cần mạch đệm |

**Design gate phần LCD:** Problem statement có dòng mô tả LCD TFT 240×320 (I2C), trong khi controller ST7789 trên module thực tế giao tiếp SPI. Thiết kế này chọn SPI theo đúng phần cứng đang có. Cần thông báo mentor xác nhận thay đổi giao tiếp/phần cứng trước khi mở PR code; không mô tả ST7789 là thiết bị I2C.

---

## 1. Kiến trúc tổng thể

### 1.1. Sơ đồ khối

```text
                         Raspberry Pi 3B
                                |
                         systemd service
                                |
                         main process (C)
                                |
              +-----------------+------------------+
              |                 |                  |
         Shared System State + mutex + condvar     |
              |                 |                  |
      +-------+------+----------+---------+--------+
      |              |                    |        |
 btn_thread    wifi_manager_thread   led_thread  display_thread
      |              |                    |        |
 /dev/gw_btn    hostapd / dnsmasq     /dev/gw_led  /dev/spidev0.0
 (GPIO IRQ)     wpa_supplicant        (char dev)   ST7789 (SPI0)
      |
      +--------------------+
                           |
                    webserver_thread
                           |
                     TCP socket :8080
                           |
                 +---------+----------+
                 |                    |
          POST /wifi-config      POST /relay/<id>
                 |                    |
     state_mutex + state_cond   relay_fd_mutex
                 |                    |
          wifi_manager_thread    /dev/gw_relay
                                      |
                              4 GPIO relay outputs
```

Luồng dữ liệu/yêu cầu:
```text
BTN: IRQ falling/rising -> /dev/gw_btn -> btn_thread
    -> lock(state_mutex), set softap_requested=1
    -> pthread_cond_signal(state_cond), unlock
    -> wifi_manager_thread thức dậy, copy request, unlock
    -> stop wpa_supplicant -> configure wlan0 -> start hostapd/dnsmasq

WEB: POST /wifi-config -> validate -> lock(state_mutex)
    -> copy request_wifi.ssid/password -> wifi_config_pending=1
    -> pthread_cond_signal(state_cond), unlock
    -> wifi_manager_thread thức dậy, copy request, unlock
    -> stop hostapd/dnsmasq -> create candidate config -> start wpa_supplicant + DHCP
    -> success: atomic commit persistent config; failure: delete candidate + Soft AP

WEB: POST /relay/N -> lock(relay_fd_mutex) -> ioctl(SET_RELAY)
    -> unlock(relay_fd_mutex) -> nếu ioctl thành công:
    -> lock(state_mutex), update relay_state[N-1], unlock
```
`wifi_manager_thread` chỉ kiểm tra các request tại vòng lặp chính, ngay sau khi `pthread_cond_wait()` trả về hoặc sau khi hoàn tất một thao tác Wi-Fi có deadline. Các request đến trong lúc thread đang chuyển mode được giữ trong `SystemState` để xử lý ở vòng lặp kế tiếp. Nếu đồng thời có `softap_requested` và `wifi_config_pending`, manager ưu tiên xử lý yêu cầu cấu hình Wi-Fi mới nhất khi đang ở Soft AP; yêu cầu nhấn nút được xử lý trước nếu hệ thống đang ở Station. Sau khi lấy request, manager copy payload và clear flag dưới cùng mutex để producer có thể gửi request tiếp theo.

### 1.2. Mô tả kiến trúc

- Chương trình `gateway_app` là một tiến trình C duy nhất, được systemd khởi chạy khi hệ thống boot.
- Các thread không tự ý điều khiển chéo phần cứng. Mỗi thread đảm nhiệm một chức năng và cập nhật/đọc `SystemState`.
- `SystemState` lưu mode Wi-Fi, trạng thái kết nối, SSID, IP, SSID Soft AP và trạng thái 4 relay.
- `state_mutex` bảo vệ toàn bộ dữ liệu dùng chung trong `SystemState`.
- `state_cond` thông báo khi có yêu cầu chuyển chế độ Wi-Fi hoặc thay đổi trạng thái cần xử lý.
- `wifi_manager_thread` là nơi duy nhất thực hiện chuyển đổi `hostapd` ↔ `wpa_supplicant`, tránh hai thread cùng thao tác dịch vụ mạng.
- Webserver chỉ tiếp nhận request và gửi yêu cầu cho Wi-Fi manager; không chờ kết nối Wi-Fi ngay trong lúc xử lý HTTP.
- Các driver nút nhấn, LED và relay được truy cập qua character device trong `/dev`. Màn hình ST7789 sử dụng SPI0 qua `/dev/spidev0.0`; chân DC/RESET (và BLK nếu cần) được điều khiển qua GPIO.

### 1.3. Cấu trúc dữ liệu trạng thái dùng chung

```c
typedef enum {
    WIFI_DISCONNECTED,
    WIFI_CONNECTING,
    WIFI_CONNECTED,
    WIFI_SOFT_AP
} wifi_state_t;

typedef struct {
    char ssid[33];       // SSID mới từ POST /wifi-config, tối đa 32 byte
    char password[65];   // PSK/passphrase, tối đa 64 byte
} wifi_request_t;

typedef struct {
    wifi_state_t wifi_state;
    char ssid[33];       // SSID đang kết nối Station
    char ip[16];         // IPv4 dạng dotted-decimal, ví dụ 192.168.1.20
    char ap_ssid[33];    // SSID Soft AP hiện tại
    int relay_state[4];  // 0: OFF, 1: ON
    wifi_request_t request_wifi;
    int wifi_config_pending;
    int softap_requested;
    bool running;        // Chỉ đọc/ghi khi giữ state_mutex
} system_state_t;
```

Định nghĩa C cần `#include <stdbool.h>` và `#include <stdint.h>` cho `bool`/kiểu số nguyên.

`SystemState` là vùng dữ liệu dùng chung giữa các thread trong cùng một tiến trình (shared state nội bộ), không phải IPC giữa các process độc lập. Mọi thao tác đọc/ghi các trường trên phải thực hiện khi đã khóa `state_mutex`. `running` là `bool` thông thường, không phải `volatile`; mọi thread đọc/ghi nó dưới `state_mutex`. Signal handler không đụng vào `SystemState`: handler chỉ ghi `volatile sig_atomic_t stop_requested`, sau đó main thread chuyển yêu cầu đó thành `state.running=false` dưới mutex.

---

## 2. Danh sách Process/Thread

| Tên | Loại (process/thread) | Vai trò | Tạo lúc nào | Kết thúc lúc nào | Giao tiếp với ai — qua kênh gì |
|---|---|---|---|---|---|
| `gateway_app` / `main` | Process / main thread | Khởi tạo tài nguyên, đọc cấu hình Wi-Fi, tạo thread, quản lý vòng đời chương trình | systemd start service; khởi tạo mutex/condvar → mở FD driver → mở SPI → tạo listen socket → tạo 5 worker theo thứ tự bên dưới | Sau khi nhận SIGTERM/SIGINT, yêu cầu dừng, join đủ 5 worker và cleanup | Tạo các thread; chia sẻ `SystemState`, mutex và condition variable |
| `btn_thread` | Thread | Đọc event nhấn/thả từ `/dev/gw_btn`; xác định nhấn giữ từ 5 giây | Worker thứ nhất, sau khi `btn_fd` mở thành công | Khi `running=false`; `read()` phải được đánh thức khi shutdown hoặc có timeout | Ghi `softap_requested` dưới `state_mutex`; báo `state_cond` |
| `wifi_manager_thread` | Thread | Quản lý Station/Soft AP, lưu cấu hình Wi-Fi, kiểm tra kết nối | Worker thứ hai; tạo sau khi các FD nền tảng sẵn sàng | Khi `running=false`; child process được dừng/reap trước khi return | Đọc `request_wifi`, flags trong `SystemState`; gọi `fork()` + `execvp()`; cập nhật trạng thái dưới mutex |
| `led_thread` | Thread | Điều khiển LED theo trạng thái Wi-Fi | Worker thứ ba, sau khi `led_fd` mở thành công | Khi `running=false` | Đọc `wifi_state` dưới mutex mỗi 100ms; gửi lệnh tới character device LED |
| `display_thread` | Thread | Hiển thị SSID/IP hoặc SSID Soft AP lên TFT | Worker thứ tư, sau khi `spi_fd` và GPIO DC/RESET sẵn sàng | Khi `running=false`; mỗi chu kỳ render/SPI có deadline hữu hạn | Đọc snapshot `SystemState` dưới mutex; render buffer RGB565 và ghi SPI |
| `webserver_thread` | Thread | Nhận HTTP request, hiển thị trang cấu hình Wi-Fi và điều khiển relay | Worker thứ năm, sau khi `listen_fd` đã bind/listen | Khi `running=false`; poll tối đa 500ms, client đang xử lý có timeout 2s | Đọc/ghi `SystemState`; gửi yêu cầu Wi-Fi qua mutex/condition variable; điều khiển relay qua FD dùng chung và `relay_fd_mutex` |

**Thứ tự startup cố định:** (1) `main` cài signal handling (ưu tiên `sigwait()` ở main thread) và khởi tạo `state_mutex`, `state_cond`, `relay_fd_mutex`; (2) mở `btn_fd`, `led_fd`, `relay_fd`; (3) mở `spi_fd`, cấu hình DC/RESET; (4) tạo socket, bind/listen; (5) tạo `btn_thread`; (6) tạo `wifi_manager_thread`; (7) tạo `led_thread`; (8) tạo `display_thread`; (9) tạo `webserver_thread`. Chỉ tạo worker sau khi các tài nguyên bắt buộc đã sẵn sàng. Nếu một bước `pthread_create()` thất bại, main đặt `running=false`, broadcast condition variable, đánh thức các worker đã tạo, join đúng các thread đã tạo rồi mới cleanup. Nếu resource bắt buộc không mở được (btn/LED/relay/listen socket), main cleanup các resource đã mở và thoát lỗi. Nếu TFT không sẵn sàng, đặt `display_available=false` và bỏ qua bước `pthread_create(display_thread)`; các chức năng gateway còn lại vẫn chạy. Khi đó danh sách thread thực tế chỉ có 4 worker; shutdown chỉ join những thread đã tạo thành công.

**Phân loại FD và chính sách khi mở thất bại:**

| FD / resource | Bắt buộc? | Nếu `open()`/khởi tạo thất bại |
|---|---|---|
| `btn_fd` (`/dev/gw_btn`) | Có | Không thể thực hiện Smart Config bằng nút vật lý; main ghi `LOG_ERR`, đóng các FD đã mở, destroy mutex/condvar đã khởi tạo và thoát mã lỗi khác 0 |
| `led_fd` (`/dev/gw_led`) | Có | Không đáp ứng yêu cầu LED trạng thái; main cleanup và thoát mã lỗi khác 0 |
| `relay_fd` (`/dev/gw_relay`) | Có | Không thể điều khiển 4 relay; main cleanup và thoát mã lỗi khác 0 |
| `listen_fd` (TCP socket :8080) | Có | Không có giao diện cấu hình/điều khiển; main cleanup và thoát mã lỗi khác 0 |
| `spi_fd` (`/dev/spidev0.0`) | Không | Retry tối đa 5 lần, mỗi lần cách 1 giây; nếu vẫn lỗi thì đặt `display_available=false`, không tạo `display_thread`, ghi syslog và tiếp tục chạy gateway không có LCD |
| GPIO DC/RESET/BLK | DC/RESET: có nếu dùng SPI userspace; BLK: tùy module | Nếu không lấy được DC hoặc RESET thì xem display unavailable và bỏ qua display; BLK không có/không điều khiển được thì giữ backlight theo mạch module |

Nếu một FD bắt buộc mở thất bại, không tạo bất kỳ worker nào. Cleanup chỉ đóng những FD có giá trị hợp lệ (`fd >= 0`) và chỉ destroy những mutex/condition variable đã khởi tạo thành công. Khi SPI không sẵn sàng, `spi_fd=-1` và không tạo display worker; không gọi `close(-1)` hoặc `pthread_join()` với thread chưa được tạo. Nếu `pthread_create()` thất bại sau khi đã tạo một số worker, main đặt `running=false`, broadcast, join đúng các worker đã tạo, rồi mới cleanup.

**Quyền sở hữu tài nguyên và buffer:** main là owner của tất cả FD; worker chỉ mượn và không `close()`. `relay_fd_mutex` chỉ serialize các lệnh `ioctl()` của webserver; main không đóng `relay_fd` trong runtime và chỉ close sau khi webserver đã join. `SystemState`, `relay_state[4]`, request Wi-Fi và buffer hiển thị có kích thước cố định; không chia sẻ con trỏ tới buffer tạm giữa các thread.

**FD ownership:** `main` mở `btn_fd`, `led_fd`, `relay_fd`, `spi_fd`, `listen_fd` một lần trước khi tạo worker và là chủ sở hữu vòng đời của các FD này. Worker chỉ mượn FD, không tự `close()`. `main` chỉ đóng FD sau khi mọi worker có thể sử dụng FD đó đã `join()` thành công. `relay_fd` được bảo vệ bởi `relay_fd_mutex` trong toàn bộ thời gian gọi `ioctl()`; main không đóng FD khi webserver còn chạy. `display_thread` không tự mở lại SPI. Với `/dev/spidev0.0`, main retry 5 lần, mỗi lần cách nhau 1 giây; nếu vẫn thất bại, ghi syslog và bật chế độ fallback không màn hình (LED + UART).

### Dữ liệu dùng chung của từng thread

- `btn_thread`: dùng `poll(btn_fd, ..., 500ms)` rồi `read()` event; `btn_fd` được mở non-blocking hoặc driver bảo đảm `read()` chỉ trả event sẵn có sau `poll()`. Khi shutdown, timeout poll giúp thread kiểm tra `running`; chỉ ghi `softap_requested`, không trực tiếp chạy lệnh chuyển Wi-Fi.
- `wifi_manager_thread`: đọc `softap_requested`, `wifi_config_pending`; cập nhật `wifi_state`, `ssid`, `ip`, `ap_ssid`.
- `led_thread`: chỉ đọc `wifi_state`; không sửa trạng thái Wi-Fi.
- `display_thread`: đọc `wifi_state`, `ssid`, `ip`, `ap_ssid`, `relay_state`; kiểm tra/copy snapshot mỗi 200ms, giao tiếp màn hình qua SPI0; nếu SPI lỗi thì log và tiếp tục vòng lặp sau, không làm dừng các thread khác.
- `webserver_thread`: đọc trạng thái để chọn giao diện; ghi yêu cầu cấu hình Wi-Fi; gọi `ioctl()` relay dưới `relay_fd_mutex`; chỉ cập nhật `relay_state[]` nếu ioctl thành công.
- Mỗi thread cập nhật `last_alive` (monotonic timestamp) tại các điểm tiến triển chính; main có thể kiểm tra watchdog để cảnh báo thread bị stall.

---

## 3. Resource Mapping — GPIO / SPI

Tất cả số GPIO dưới đây là số **BCM**, không phải số chân vật lý. Các chân được chọn theo sơ đồ `RP2_Pinout.webp`.

| Thiết bị | GPIO pin (BCM) | Chân vật lý | Cách khai báo | Ghi chú |
|---|---:|---:|---|---|
| Nút nhấn Smart Config | GPIO17 | 11 | Device Tree overlay | Nút active-low, kéo lên 3.3V; nhấn nối GPIO xuống GND |
| LED trạng thái | GPIO27 | 13 | Device Tree overlay | GPIO output; cần điện trở hạn dòng nếu LED rời |
| Relay 1 | GPIO5 | 29 | Device Tree overlay | GPIO output |
| Relay 2 | GPIO6 | 31 | Device Tree overlay | GPIO output |
| Relay 3 | GPIO13 | 33 | Device Tree overlay | GPIO output |
| Relay 4 | GPIO16 | 36 | Device Tree overlay | GPIO output |
| TFT ST7789 — SCLK | GPIO11 / SPI0_SCLK | 23 | Device Tree overlay | Clock SPI0 |
| TFT ST7789 — MOSI | GPIO10 / SPI0_MOSI | 19 | Device Tree overlay | Dữ liệu từ Pi tới màn hình |
| TFT ST7789 — CS | GPIO8 / SPI0_CE0 | 24 | Device Tree overlay | Chip Select |
| TFT ST7789 — DC | GPIO25 | 22 | Device Tree overlay | Phân biệt lệnh và dữ liệu |
| TFT ST7789 — RESET | GPIO24 | 18 | Device Tree overlay | Reset màn hình |
| TFT ST7789 — Backlight (nếu module hỗ trợ) | GPIO12 | 32 | Device Tree overlay | Điều khiển đèn nền; kiểm tra mức điện áp module |

**Cấu hình màn hình thống nhất của project:** TFT LCD 2.8 inch ST7789, độ phân giải 240×320, giao tiếp SPI 4-wire trên SPI0. Đề bài/template có chỗ ghi I2C/OLED SSD1306, trong khi phần cứng đang chọn là ST7789 giao tiếp SPI; vì vậy đây là một điểm khác biệt so với mô tả giao tiếp trong đề bài và cần được mentor xác nhận tại Design Gate. Phần hiển thị vẫn đáp ứng nội dung P1-M7 (Station: SSID + IP; Soft AP: SSID AP), nhưng không mô tả ST7789 là thiết bị I2C. GPIO11 là SCLK, GPIO10 là MOSI, GPIO8 là CS, GPIO25 là DC và GPIO24 là RESET. GPIO12 chỉ dùng cho BLK nếu module cho phép điều khiển đèn nền bằng GPIO; nếu module nối BLK trực tiếp nguồn thì không cần khai báo chân này. Không sử dụng I2C cho màn hình trong thiết kế này.

**Lưu ý điện áp:** GPIO Raspberry Pi hoạt động mức logic 3.3V và không chịu được tín hiệu 5V. Relay module phải có đầu vào tương thích logic 3.3V; nếu không, cần mạch đệm phù hợp. Không cấp tải relay trực tiếp từ GPIO.

---

## 4. Thiết kế từng driver char device

### 4.1. Button driver — `/dev/gw_btn` (P1-M1)

- Driver đăng ký GPIO17 làm input và cấu hình IRQ theo cả hai cạnh để nhận biết thời điểm nhấn và thả nút.
- Nút được thiết kế active-low: cạnh xuống là bắt đầu nhấn, cạnh lên là thả nút.
- Trong interrupt handler chỉ ghi nhận event cạnh và đánh thức tiến trình đang chờ bằng wait queue; không thực hiện xử lý nặng hoặc `sleep` trong ngữ cảnh interrupt.
- `read()` trả về event gồm mức GPIO và timestamp đơn điệu (monotonic timestamp) tại thời điểm xảy ra cạnh.
- `open()` mở thiết bị; `release()` đóng thiết bị.
- Userspace `btn_thread` đọc event theo kiểu blocking. Khi nhận cạnh xuống, lưu thời điểm bắt đầu; khi nhận cạnh lên, tính thời gian giữ. Nếu thời gian giữ >= 5 giây thì đặt `softap_requested = 1`.
- Debounce phần cứng/driver: bỏ qua cạnh tiếp theo nếu cách cạnh hợp lệ trước đó dưới 20ms. Timestamp của cạnh nhấn hợp lệ được giữ nguyên; không dùng debounce để cắt mất một lần nhấn dài 5 giây.
- Không dùng polling hoặc `sleep` để xác định thời gian giữ nút.

### 4.2. LED driver — `/dev/gw_led` (P1-M2)

- Driver cấu hình GPIO27 làm output.
- `open()` / `release()`: mở và đóng character device.
- `write()` hoặc `ioctl()` nhận một trong ba mode:
  - `LED_OFF`: tắt LED.
  - `LED_ON`: bật LED liên tục.
  - `LED_BLINK`: một chu kỳ đầy đủ là 500ms, gồm ON 250ms rồi OFF 250ms.
- Driver dùng delayed work/workqueue hoặc timer để tạo nhịp nháy, không busy-wait.
- Khi đổi mode, hủy lịch nháy cũ trước khi áp dụng mode mới để tránh trạng thái LED không xác định.
- Giá trị khởi tạo mặc định là OFF. `led_thread` đọc `wifi_state` mỗi 100ms: `WIFI_CONNECTING` → `LED_BLINK`; `WIFI_CONNECTED` → `LED_ON`; `WIFI_DISCONNECTED` hoặc `WIFI_SOFT_AP` → `LED_OFF`. Khi boot đã có cấu hình Wi-Fi hợp lệ, trạng thái ban đầu là CONNECTING nên LED nháy; chỉ sáng liên tục sau khi xác nhận kết nối thành công.

### 4.3. Relay driver — `/dev/gw_relay` (P1-M3)

- Driver quản lý độc lập GPIO5, GPIO6, GPIO13 và GPIO16.
- `open()` / `release()`: mở và đóng character device.
- Driver định nghĩa ABI cố định trong header dùng chung `gw_relay_ioctl.h`: `GW_RELAY_IOC_SET = _IOW('R', 1, struct relay_ioctl_data)` và `GW_RELAY_IOC_GET = _IOWR('R', 2, struct relay_ioctl_data)`, với `struct relay_ioctl_data { __u32 id; __u32 state; }`; ID hợp lệ 1–4, state 0=OFF/1=ON.
- Mỗi GPIO có cấu hình polarity bằng Device Tree property `active_low` (hoặc hằng cấu hình driver theo module relay đã xác nhận). Driver chuyển logical ON/OFF sang mức điện vật lý theo polarity; không mặc định active-high khi chưa kiểm tra module. Safe state lúc probe là logical OFF.
- Kiểm tra relay ID và trạng thái đầu vào trước khi thao tác GPIO; ID không hợp lệ trả về `-EINVAL`.
- Mỗi relay có trạng thái riêng; thay đổi relay này không ảnh hưởng relay khác.
- Khi driver được khởi tạo, cấu hình các chân output về trạng thái OFF an toàn. Mức điện GPIO tương ứng ON/OFF phải xác nhận theo loại module relay (active-high hay active-low); cấu hình `active_low` cho từng relay trong Device Tree/driver theo đúng module thực tế.
- Webserver chỉ cập nhật `relay_state[]` sau khi lệnh driver thành công.

### 4.4. Display — TFT LCD ST7789 2.8 inch (SPI0)

- Màn hình sử dụng độ phân giải 240×320, giao tiếp SPI 4-wire.
- Sử dụng SPI0 của Raspberry Pi: SCLK = GPIO11, MOSI = GPIO10, CS = GPIO8.
- GPIO25 điều khiển chân DC để phân biệt command/data; GPIO24 điều khiển RESET. GPIO12 có thể điều khiển BLK nếu module hỗ trợ và yêu cầu mức logic 3.3V.
- Userspace `display_thread` mở `/dev/spidev0.0`, cấu hình SPI mode, tốc độ clock và bits-per-word bằng `ioctl(SPI_IOC_WR_...)`.
- Khi gửi command, kéo DC xuống mức 0; khi gửi dữ liệu hoặc pixel, kéo DC lên mức 1. RESET được điều khiển theo trình tự khởi tạo của ST7789.
- `display_thread` khởi tạo controller, thiết lập vùng ghi (column/page address), sau đó gửi dữ liệu pixel RGB565.
- Không sử dụng framebuffer `/dev/fb*` trong phương án này. Giao diện được render thành buffer RGB565 trong userspace rồi truyền qua SPI.
- Việc truy cập GPIO DC/RESET/BLK thực hiện qua GPIO character device hoặc thư viện `libgpiod`, không truy cập GPIO bằng cách ghi trực tiếp vào thanh ghi phần cứng.
- SPI0 phải được bật trong Device Tree/boot. `main` mở `/dev/spidev0.0` trước khi tạo thread, retry 5 lần × 1 giây; cấu hình SPI mode 0, 8 bits/word và clock khởi đầu 8MHz (có thể giảm nếu dây/module không ổn định).
- `display_thread` snapshot trạng thái mỗi 200ms, render buffer 240×320×2 = 153,600 bytes; gửi theo các chunk tối đa 4096 bytes. Mỗi frame có ngưỡng giám sát 5 giây; nếu giao dịch trả lỗi hoặc tổng thời gian vượt ngưỡng thì log, đánh dấu display unavailable và tiếp tục gateway bằng LED + UART log. Do `spidev` đồng bộ, ngưỡng này không thể cưỡng bức hủy syscall SPI đang treo trong kernel; timeout cưỡng bức cần kernel driver hoặc watchdog hệ thống.
- **Lý do chọn TFT ST7789 thay SSD1306:** 240×320 cho phép hiển thị SSID và IPv4 rõ ràng, bố cục dễ đọc hơn màn hình đơn sắc 128×64; màu sắc giúp phân biệt trạng thái. Đổi lại, SPI cần DC/RESET, buffer RGB565 khoảng 150KiB và quy trình init phức tạp hơn I2C. Đây là lựa chọn phần cứng đã thống nhất cho project; rủi ro được giới hạn bằng init có kiểm tra, timeout, retry khi open và fallback LED/UART nếu màn hình lỗi.

---

## 5. Luồng Smart Config (Soft AP)

### 5.1. Khởi động gateway

1. systemd chạy `gateway_app`.
2. Ứng dụng khởi tạo mutex, condition variable và `SystemState`.
3. Đọc file cấu hình Wi-Fi đã lưu. Nếu có cấu hình hợp lệ, đặt trạng thái ban đầu là `WIFI_CONNECTING`; nếu chưa có thì đặt `WIFI_DISCONNECTED`.
4. Tạo các thread: `btn_thread`, `wifi_manager_thread`, `led_thread`, `display_thread`, `webserver_thread`.
5. `wifi_manager_thread` thử kết nối Station nếu có cấu hình đã lưu. Trong thời gian đang kết nối, LED nháy theo P1-M2/P1-M8 (ON 250ms, OFF 250ms); không coi việc chỉ có file cấu hình là kết nối thành công.
6. Nếu kết nối thành công, cập nhật SSID/IP và `WIFI_CONNECTED`; LED sáng liên tục. Nếu không có cấu hình hoặc kết nối thất bại, gateway chuyển sang Soft AP và LED tắt.

### 5.2. Chuyển Station → Soft AP

1. `btn_thread` phát hiện nút được giữ ít nhất 5 giây và đặt `softap_requested = 1`.
2. `wifi_manager_thread` nhận yêu cầu, chuyển trạng thái trung gian sang `WIFI_CONNECTING`/transition (nếu bổ sung enum riêng thì dùng `WIFI_SWITCHING_TO_AP`); chỉ đặt `WIFI_SOFT_AP` sau khi `hostapd` và `dnsmasq` hoạt động, địa chỉ `192.168.4.1/24` đã được cấu hình.
3. Dừng `wpa_supplicant` trước; xác nhận service đã dừng.
4. Cấu hình địa chỉ tĩnh `192.168.4.1/24` cho `wlan0`.
5. Tạo `device_id` từ 4 byte cuối của MAC address wlan0 (8 ký tự hex viết thường), ví dụ `DevLinux_GW_a1b2c3d4`. MAC được đọc một lần từ `/sys/class/net/wlan0/address`; nếu không đọc được thì dùng `unknown` và ghi log. Vì MAC gắn với thiết bị nên SSID ổn định qua reboot.
6. Khởi động `dnsmasq` để cấp DHCP trong dải `192.168.4.2` đến `192.168.4.20`.
7. Webserver phục vụ trang nhập SSID/password tại địa chỉ `http://192.168.4.1:8080`.
8. `display_thread` hiển thị SSID Soft AP; LED tắt vì gateway không ở trạng thái kết nối Wi-Fi nhà.

### 5.3. Nhận cấu hình và chuyển Soft AP → Station

1. Người dùng nhập SSID/password và gửi `POST /wifi-config`.
2. Webserver kiểm tra dữ liệu đầu vào, ghi yêu cầu cấu hình vào `SystemState`, sau đó đánh thức `wifi_manager_thread`.
3. `wifi_manager_thread` dừng `hostapd` và `dnsmasq`; chỉ sau khi các service này dừng mới khởi động Station.
4. Tạo candidate config trong thư mục runtime (ví dụ `/run/devlinux/wpa-candidate.conf`), permission `0600`; chưa thay thế file cấu hình persistent đang hoạt động. File candidate phải được tạo theo cú pháp `network={...}` của `wpa_supplicant`.
5. Khởi động `wpa_supplicant` với đúng candidate file (ví dụ `wpa_supplicant -B -i wlan0 -c /run/devlinux/wpa-candidate.conf`) hoặc cấu hình unit systemd tương ứng để `ExecStart` trỏ tới file candidate; không giả định unit mặc định tự đọc file tạm. Yêu cầu DHCP cho `wlan0`.
6. Kiểm tra kết nối bằng `wpa_cli status` (tìm `wpa_state=COMPLETED`) hoặc `iw wlan0 link`; lấy IP hiện tại.
7. Nếu thành công, commit cấu hình mới bằng quy trình bền vững: tạo file tạm cùng filesystem với file đích, ghi header/data/CRC, `fsync(temp_fd)`, đóng file, `rename(temp, config)`, sau đó `fsync()` thư mục cha. Chỉ coi cấu hình đã lưu khi hoàn tất; cập nhật `WIFI_CONNECTED`, SSID và IP; LED sáng liên tục; màn hình hiển thị SSID/IP.
8. Nếu thất bại trong khoảng 15–20 giây, dừng Station, xóa file tạm chứa cấu hình chưa được xác nhận và quay lại Soft AP để người dùng nhập lại. Cấu hình đang hoạt động trước đó (nếu có) không bị ghi đè bởi credential sai.

### 5.4. Chuyển đổi service và xử lý lỗi

- Chỉ `wifi_manager_thread` được quyền bật/tắt `hostapd`, `dnsmasq`, `wpa_supplicant`.
- Dùng `fork()` + `execvp()` để chạy `systemctl`, `ip`, `dhclient` hoặc lệnh tương ứng; khi dùng candidate config phải truyền đúng đường dẫn bằng tham số `-c` cho `wpa_supplicant` (hoặc cấu hình unit riêng trỏ tới file đó). Chờ tiến trình con bằng `waitpid()` và kiểm tra `WIFEXITED(status) && WEXITSTATUS(status)==0`. Lệnh `systemctl stop/start` chỉ được coi là thành công khi exit code 0; sau `start` còn kiểm tra `systemctl is-active --quiet hostapd`/`dnsmasq` hoặc `wpa_cli status` thực sự. `ip addr` và DHCP client phải exit 0; Station chỉ thành công khi `wpa_state=COMPLETED` và `ip -4 addr show dev wlan0` có IPv4 hợp lệ.
- Không chạy đồng thời `hostapd` và `wpa_supplicant` trên cùng `wlan0`.
- Station có deadline theo `CLOCK_MONOTONIC` (ví dụ 20 giây). `wifi_manager_thread` kiểm tra trạng thái kết nối/DHCP theo chu kỳ; hết hạn thì dừng tiến trình liên quan và quay về Soft AP, không chờ vô hạn.
- Startup `hostapd`/`dnsmasq` có timeout (ví dụ 10 giây). Nếu service không active đúng hạn, cleanup service khởi động dở và retry có giới hạn.
- Có thể triển khai bằng `timerfd` + `poll()` hoặc deadline monotonic kết hợp `poll()`; tránh `alarm()` vì signal ảnh hưởng toàn tiến trình.
- Nếu một bước chuyển mode thất bại, cập nhật trạng thái lỗi và thử đưa giao diện mạng về Soft AP để người dùng có thể cấu hình lại.
- SSID/password tuyệt đối không ghi vào `printf`, syslog, debug log hoặc HTTP response; response chỉ thông báo đang kết nối/thành công/thất bại. File persistent `/etc/devlinux/wifi.conf` và candidate `/run/devlinux/wpa-candidate.conf` đặt quyền `0600`, owner root; tạo candidate bằng `open(..., O_CREAT|O_EXCL|O_WRONLY|O_CLOEXEC, 0600)` và không để file tạm có quyền đọc cho user khác. Sau khi copy password vào candidate config và không còn cần bản plaintext, xóa buffer local/request bằng hàm `secure_zero()` (ghi qua `volatile unsigned char *` để tránh compiler tối ưu bỏ thao tác xóa); không chỉ dựa vào `memset()` thông thường. Candidate file bị xóa khi kết nối thất bại; persistent file chỉ được commit sau khi Station kết nối thành công.

### 5.5. Vòng lặp chính của `wifi_manager_thread`

Khi thread vừa start, nó thực hiện **bootstrap Wi-Fi đúng một lần trước vòng chờ event**: đọc và validate file cấu hình; nếu hợp lệ thì đặt `WIFI_CONNECTING`, thử Station với deadline 20 giây; nếu kết nối thất bại hoặc không có file hợp lệ thì gọi routine bật Soft AP. Sau bootstrap, thread mới đi vào vòng chờ condition variable để xử lý các request phát sinh trong runtime. Như vậy thread không bị ngủ chờ event ngay từ boot và bỏ sót bước tự kết nối lại P1-M6.

```c
/* Bootstrap lúc boot */
if (load_wifi_config(&boot_cfg) == 0) {
    set_wifi_state(WIFI_CONNECTING);
    if (connect_station_with_deadline(&boot_cfg, 20) != 0)
        switch_to_softap_with_deadline();
} else {
    switch_to_softap_with_deadline();
}
secure_zero(&boot_cfg, sizeof(boot_cfg));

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
    state.softap_requested = 0;

    if (state.wifi_config_pending) {
        req = state.request_wifi;   /* copy SSID/password vào local */
        secure_zero(&state.request_wifi, sizeof(state.request_wifi));
        state.wifi_config_pending = 0;
        do_wifi_config = true;
    }
    pthread_mutex_unlock(&state_mutex);

    /* Không giữ state_mutex khi gọi systemctl/ip/dhclient hoặc chờ Wi-Fi. */
    if (do_softap) {
        switch_to_softap_with_deadline();
    } else if (do_wifi_config) {
        switch_to_station_with_deadline(&req);
        memset(&req, 0, sizeof(req)); /* xóa bản copy password */
    }
}
```

Nếu hai cờ cùng được đặt, `softap_requested` được ưu tiên; request cấu hình Wi-Fi vẫn nằm trong state cho vòng kế tiếp. Khi kết nối Station thất bại, manager cleanup Station, cập nhật trạng thái lỗi, rồi trực tiếp gọi routine khôi phục Soft AP trong cùng thread; không tự set cờ rồi chờ chính nó, tránh tự đánh thức sai logic. Mọi lần cập nhật `wifi_state`, `ssid`, `ip`, `ap_ssid` đều khóa `state_mutex`.

**Timeline khi Wi-Fi mới kết nối thất bại:** T=0 nhận POST và lưu request; T=0–5s dừng hostapd/dnsmasq và ghi config; T=5–10s khởi động wpa_supplicant và DHCP; T=10s chưa có `COMPLETED`/IP thì tiếp tục chờ đến deadline tối đa 20s; hết deadline thì stop Station, xóa IP động, khởi động hostapd/dnsmasq; mục tiêu quay lại Soft AP trong khoảng 5–10s tiếp theo nếu service hoạt động bình thường.

---

## 6. Thiết kế Webserver

### 6.1. Giao thức và cách triển khai

- Sử dụng HTTP thô trên TCP socket bằng C, không sử dụng framework web.
- Server bind cổng `8080`, listen và accept tuần tự; mỗi lần chỉ xử lý một client, phù hợp yêu cầu project.
- Webserver có thể bind `0.0.0.0:8080` để truy cập được ở cả Soft AP và Station. Trang gốc hiển thị nội dung theo mode hiện tại.
- Mỗi response có status line, `Content-Type`, `Content-Length` và `Connection: close`.
- Listen socket được kiểm tra bằng `poll()` timeout 500ms thay vì chặn vô hạn trong `accept()`. Client socket có receive/send timeout để client gửi request dở không giữ thread vô thời hạn.
- Parser đọc request line, header `Content-Length` và body đầy đủ; xử lý nhiều lần `recv()` nếu dữ liệu chưa nhận đủ.
- Timeout client: 2 giây cho mỗi lần chờ dữ liệu; tổng thời gian xử lý một request tối đa 5 giây. Giới hạn `Content-Length` tối đa 4096 bytes; lớn hơn trả `413 Payload Too Large`. Header tối đa 2048 bytes.
- Form `application/x-www-form-urlencoded` phải decode `%XX` và dấu `+`. SSID tối đa 32 byte; password tối đa 64 byte; từ chối dữ liệu thiếu NUL/không hợp lệ hoặc vượt giới hạn. Với WPA/WPA2-Personal, password thường phải 8–63 ký tự hoặc 64 ký tự hex; mạng mở được xử lý riêng với password rỗng, không tự chuyển password rỗng thành chuỗi PSK. Không ghi password vào log.

### 6.2. Route / endpoint

| Method | Endpoint | Chế độ | Chức năng |
|---|---|---|---|
| GET | `/` | Soft AP | Hiển thị form nhập SSID/password Wi-Fi nhà |
| POST | `/wifi-config` | Soft AP | Kiểm tra dữ liệu và gửi yêu cầu kết nối Wi-Fi mới |
| GET | `/` | Station | Hiển thị 4 relay và trạng thái ON/OFF |
| POST | `/relay/1` | Station | Bật/tắt relay 1 |
| POST | `/relay/2` | Station | Bật/tắt relay 2 |
| POST | `/relay/3` | Station | Bật/tắt relay 3 |
| POST | `/relay/4` | Station | Bật/tắt relay 4 |

Body của request relay chứa trạng thái mong muốn, ví dụ `state=on` hoặc `state=off`. Server kiểm tra ID, method và state trước khi gọi driver. Chỉ trả `200 OK` và render trạng thái mới khi ioctl trả 0; ioctl lỗi trả `500 Internal Server Error`, trạng thái hiển thị vẫn là giá trị cũ.

### 6.3. Giao tiếp với driver và Wi-Fi manager

- `main` mở `/dev/gw_relay` đúng một lần lúc startup và giữ `relay_fd` trong suốt vòng đời ứng dụng.
- `relay_fd` được mở một lần ở startup và không bị thay đổi trong runtime. Chỉ `webserver_thread` gọi `ioctl()` trên FD này; mỗi lệnh `ioctl()` (SET/GET nếu có) phải khóa `relay_fd_mutex` trước lời gọi và unlock ngay sau khi lời gọi kết thúc. Không có thao tác `read()` trên `relay_fd` trong thiết kế này. Main không cần khóa để close vì chỉ close sau khi `webserver_thread` đã join; tuyệt đối không close trong lúc worker còn dùng FD.
- Relay request: khóa `relay_fd_mutex` → gọi ioctl → unlock `relay_fd_mutex`; nếu ioctl thành công mới khóa `state_mutex`, cập nhật `relay_state[id - 1]`, rồi unlock. Nếu ioctl lỗi thì giữ nguyên trạng thái cũ và trả HTTP 500. Hai mutex không bị giữ đồng thời trong luồng thông thường.
- **Locking order toàn cục:** nếu một đoạn code thực sự bắt buộc phải giữ đồng thời hai mutex, thứ tự duy nhất là `state_mutex` trước `relay_fd_mutex`; tuyệt đối không lấy theo chiều ngược lại. Thiết kế hiện tại tránh nested locking: snapshot/cập nhật state và ioctl là hai critical section tách biệt, vì vậy không tạo chu trình chờ khóa. Không giữ `state_mutex` trong lúc chờ ioctl hoặc I/O.
- Khi nhận cấu hình Wi-Fi, webserver không tự chạy lệnh `systemctl`. Nó khóa `state_mutex`, copy SSID/password vào `state.request_wifi.ssid` và `state.request_wifi.password`, đặt `wifi_config_pending=true`, gọi `pthread_cond_signal(&state_cond)`, rồi unlock. `wifi_manager_thread` copy cấu trúc này sang biến local khi thức dậy; webserver không sửa lại vùng request cho đến khi manager đã clear cờ trong critical section.
- `wifi_manager_thread` nhận yêu cầu và thực hiện kết nối bằng candidate file trong `/run`. Cấu hình mới chỉ được commit thành file persistent sau khi Station kết nối thành công và đã có IPv4 hợp lệ; nếu thất bại, file cấu hình cũ được giữ nguyên. Webserver trả trang thông báo đang xử lý; trình duyệt có thể tải lại trang để xem trạng thái.
- Dữ liệu SSID/password không được phản hồi lại cho trình duyệt sau khi nhận và không ghi vào log.

---

### 6.4. HTML tối thiểu cho hai giao diện

Các trang được nhúng dưới dạng hằng chuỗi C, không cần framework:

**Soft AP — form cấu hình Wi-Fi**
```html
<!doctype html>
<html lang="vi">
<head>
  <meta charset="UTF-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>Gateway Wi-Fi Setup</title>
</head>
<body>
<form method="POST" action="/wifi-config">
  <label>Wi-Fi SSID</label><input name="ssid" maxlength="32" required>
  <label>Password</label><input name="password" type="password" maxlength="64">
  <button type="submit">OK</button>
</form>
</body>
</html>
```

**Station — bốn form điều khiển relay** (mẫu dưới đây áp dụng tương tự cho relay 1–4):
```html
<form method="POST" action="/relay/1">
  <select name="state"><option value="on">ON</option><option value="off">OFF</option></select>
  <button type="submit">Relay 1</button>
</form>
```

Mỗi relay có form riêng với action `/relay/1` đến `/relay/4`. Parser phải decode form và validate `state` trước khi gọi driver. Body tối đa 4096 bytes; timeout client 2 giây mỗi lần đọc và 5 giây tổng request; quá giới hạn trả 413. Form Wi-Fi kiểm tra SSID 1–32 byte và password theo loại bảo mật mạng; trường đầu tiên là SSID (tên Wi-Fi), không phải username. Tất cả HTML đặt `charset=UTF-8` và `viewport` để hiển thị tốt trên điện thoại. `Content-Length` phải tính theo số byte thực tế của response sau khi encode UTF-8 (`strlen()` trên chuỗi UTF-8 trong C trả số byte), không tính số ký tự Unicode. Response luôn có `Connection: close`; không echo SSID/password hoặc nội dung credential trong trang trả về.

## 7. Đồng bộ hoá & Race Condition

| Dữ liệu/tài nguyên dùng chung | Thread truy cập | Cách đồng bộ |
|---|---|---|
| `wifi_state` | `wifi_manager_thread` ghi; `led_thread`, `display_thread`, `webserver_thread` đọc | `state_mutex` |
| `ssid`, `ip`, `ap_ssid` | `wifi_manager_thread` ghi; `display_thread`, `webserver_thread` đọc | `state_mutex`; thread đọc copy snapshot rồi mở mutex |
| `relay_state[4]` | `webserver_thread` ghi sau ioctl thành công; `display_thread` đọc | `state_mutex`; ioctl được serialize riêng bởi `relay_fd_mutex`; không update state khi ioctl lỗi |
| `softap_requested` | `btn_thread` ghi; `wifi_manager_thread` đọc | `state_mutex` + `state_cond` |
| `wifi_config_pending`, SSID/password yêu cầu mới | `webserver_thread` ghi; `wifi_manager_thread` đọc | `state_mutex` + `state_cond`; manager kiểm tra predicate trong `while`, copy toàn bộ request sang local và clear flag trong cùng critical section rồi mới unlock; producer chỉ ghi request mới sau khi vùng request đã được giải phóng |
| `running` | `main` ghi; tất cả thread đọc | `state_mutex` hoặc cơ chế atomic nhất quán |
| `relay_fd` của `/dev/gw_relay` | `main` mở; duy nhất `webserver_thread` gọi ioctl; `main` đóng sau khi webserver đã join | `relay_fd_mutex` bảo vệ ioctl; FD mở một lần ở startup, giữ đến shutdown. Main không close khi worker còn dùng FD |
| Chuyển đổi Wi-Fi service | Chỉ `wifi_manager_thread` | Một thread sở hữu thao tác, không cần nhiều thread cùng khóa service |

### Quy tắc đồng bộ

1. Không truy cập trực tiếp trường `SystemState` dùng chung nếu chưa khóa `state_mutex`.
2. Khi cần hiển thị hoặc tạo HTTP response, copy dữ liệu cần thiết vào biến cục bộ trong lúc giữ mutex, sau đó unlock trước khi xử lý chuỗi hoặc gửi mạng.
3. Không giữ `state_mutex` trong lúc chạy lệnh hệ thống, chờ Wi-Fi, đọc/ghi socket hoặc thao tác phần cứng có thể block.
4. `pthread_cond_wait()` luôn nằm trong vòng `while` kiểm tra đúng predicate để xử lý spurious wakeup và tránh lost wakeup. Predicate (`running`, `softap_requested`, `wifi_config_pending`) được kiểm tra dưới cùng `state_mutex` mà producer dùng để cập nhật flag và signal. Mọi đường thoát/nhận request đều copy dữ liệu cần thiết và clear flag trong critical section:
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
   /* Copy request_wifi sang biến local; clear flag tương ứng */
   pthread_mutex_unlock(&state_mutex);
   /* Chỉ sau unlock mới chạy systemctl/ip/dhclient */
   ```
5. Không thực hiện `pthread_mutex_lock()`, cấp phát bộ nhớ hoặc gọi hàm có thể block trong interrupt handler của kernel driver.
6. `relay_fd_mutex` bảo vệ ioctl và lifecycle của `relay_fd`. Lock hierarchy bắt buộc nếu có nested lock: `state_mutex` → `relay_fd_mutex`, không bao giờ ngược lại. Luồng relay hiện tại không giữ đồng thời hai mutex: ioctl dưới relay mutex, unlock, rồi mới update `relay_state[]` dưới state mutex. Chỉ update `relay_state[]` sau ioctl thành công.
7. Các thao tác I/O có giới hạn: `btn_thread` poll FD nút 500ms; webserver poll listen socket 500ms và timeout client; wifi manager đặt deadline cho service/DHCP; display chia frame thành chunk nhỏ, đo thời gian từng giao dịch SPI và kiểm tra `running` giữa các chunk. Lưu ý `spidev` là giao dịch đồng bộ: deadline 5 giây là ngưỡng giám sát ở tầng ứng dụng, không thể đảm bảo cưỡng bức ngắt một syscall SPI đang bị kernel/controller treo; nếu cần timeout cưỡng bức phải chuyển phần hiển thị sang kernel driver có timeout hoặc watchdog phần cứng.
8. Khi shutdown, không dùng `pthread_cancel()` làm cơ chế chính; yêu cầu dừng hợp tác, đánh thức thread đang chờ và join trước khi giải phóng tài nguyên.

---

### 7.1. Memory Management — cấp phát và vòng đời buffer

Thiết kế ưu tiên bộ nhớ tĩnh hoặc buffer có kích thước cố định; không dùng cấp phát động trong đường xử lý request/hiển thị. Nhờ vậy không có đường `malloc()` thất bại bất ngờ giữa lúc gateway đang hoạt động và không phát sinh memory leak do quên `free()`.

| Buffer / dữ liệu | Kích thước tối đa | Nơi lưu và owner | Vòng đời |
|---|---:|---|---|
| `system_state_t` | Cố định theo struct; khoảng 300 byte tùy padding | Biến static/global do main sở hữu | Tồn tại từ trước khi tạo thread đến sau khi join tất cả worker |
| `request_wifi.ssid` | 33 byte | Trong `SystemState`; bảo vệ bằng `state_mutex` | Dùng đến khi wifi manager copy sang local request; sau xử lý xóa bản copy password |
| `request_wifi.password` | 65 byte | Trong `SystemState`; bảo vệ bằng `state_mutex` | Không log; xóa ngay sau khi xử lý hoặc khi hủy request |
| HTTP request header | 2048 byte | Buffer cố định thuộc `webserver_thread` | Tái sử dụng cho từng client; không chia sẻ thread khác |
| HTTP request body | 4097 byte (4096 byte payload + 1 byte NUL) | Buffer cố định thuộc `webserver_thread` | Tái sử dụng; reject nếu `Content-Length > 4096` |
| HTTP response | 8192 byte | Buffer cố định thuộc `webserver_thread` | Tạo response theo snapshot; gửi xong thì tái sử dụng |
| HTML page | Hằng chuỗi `const char[]` | Read-only trong vùng dữ liệu chương trình | Tồn tại suốt tiến trình; không `malloc()`/`free()` |
| LCD RGB565 frame | 153,600 byte (`240 × 320 × 2`) | Buffer static/global chỉ `display_thread` sở hữu | Cấp phát cùng tiến trình; tái sử dụng mỗi frame; không đặt trên stack thread |
| Relay state | 4 phần tử `int` | `SystemState.relay_state[4]` | Tồn tại cùng `SystemState`, truy cập dưới `state_mutex` |

Các buffer lớn (đặc biệt frame LCD 153,600 byte) không được đặt trên stack. `webserver_thread` dùng buffer fixed-size có giới hạn; khi parser phát hiện dữ liệu vượt giới hạn phải trả `413`/`400`, không ghi vượt mảng. Nếu triển khai sau này bắt buộc dùng `malloc()`, phải kiểm tra NULL, ghi rõ owner, điểm giải phóng trên mọi nhánh lỗi và chỉ free sau khi worker cuối cùng không còn tham chiếu; tuy nhiên phiên bản thiết kế hiện tại không cần `malloc()`.

**Bảng kích thước các trường dữ liệu Wi-Fi và trạng thái:**

| Trường | Kích thước | Giới hạn/ý nghĩa |
|---|---:|---|
| SSID Station / AP | 33 byte mỗi trường | Tối đa 32 byte + NUL |
| Password | 65 byte | Tối đa 64 byte + NUL |
| IPv4 string | 16 byte | Tối đa 15 ký tự + NUL |
| `relay_state[4]` | 4 × `sizeof(int)` | Bốn trạng thái ON/OFF |
| `wifi_state_t` | `sizeof(wifi_state_t)` | Enum trạng thái Wi-Fi |
| Request flags | 2 × `sizeof(int)` | `wifi_config_pending`, `softap_requested` |

### 7.2. Shutdown sequence khi nhận SIGTERM/SIGINT

Khuyến nghị block SIGTERM/SIGINT trước khi tạo worker và để main thread chờ bằng `sigwait()`. Như vậy worker không nhận signal bất ngờ và main thực hiện shutdown trong ngữ cảnh thread bình thường. Nếu dùng signal handler thay `sigwait()`, handler chỉ đặt `volatile sig_atomic_t stop_requested = 1`; không gọi mutex, `printf()`, `close()` hoặc hàm không async-signal-safe trong handler. Main thread nhận yêu cầu dừng và thực hiện:

```c
/* 1. Yêu cầu toàn bộ worker dừng */
pthread_mutex_lock(&state_mutex);
state.running = 0;
pthread_cond_broadcast(&state_cond);
pthread_mutex_unlock(&state_mutex);

/* 2. Worker tự thoát khỏi I/O có timeout:
 * btn: poll() timeout 500ms;
 * web: poll(listen_fd) timeout 500ms, client recv/send có timeout;
 * wifi: deadline child process, gửi SIGTERM rồi SIGKILL nếu quá hạn;
 * led/display: kiểm tra running giữa các chu kỳ hữu hạn.
 */

/* 3. Ngừng nhận kết nối mới; web thread sẽ thoát khi poll timeout.
 * Không close(listen_fd) ở đây vì webserver_thread đang poll FD này.
 * Client đang xử lý phải có timeout recv/send hữu hạn.
 */

/* 4. Join các worker trước khi đóng FD mà chúng còn sử dụng */
pthread_join(btn_tid, NULL);
pthread_join(wifi_tid, NULL);
pthread_join(led_tid, NULL);
pthread_join(display_tid, NULL);
pthread_join(web_tid, NULL);

/* 5. Main giải phóng tài nguyên sau khi mọi worker đã dừng */
close(btn_fd);
close(led_fd);
close(relay_fd);
close(spi_fd);
close(listen_fd);
/* Không có dynamic buffer trong thiết kế hiện tại; buffer tĩnh được thu hồi khi process kết thúc. */
pthread_mutex_destroy(&relay_fd_mutex);
pthread_cond_destroy(&state_cond);
pthread_mutex_destroy(&state_mutex);
```

Không đóng FD trước `join` nếu worker vẫn có thể sử dụng nó. Nếu `relay_fd` cần đóng qua mutex, main chỉ làm sau khi webserver đã join. Không dùng `pthread_cancel()` làm cơ chế chính. `pthread_timedjoin_np()` là GNU extension; thiết kế ưu tiên timeout cho từng I/O/child process để `pthread_join()` hoàn tất bình thường.

## 8. Edge Case / Failure Handling dự kiến

| Tình huống | Cách xử lý dự kiến |
|---|---|
| Sai password Wi-Fi khi Smart Config | Chờ tối đa 15–20 giây; nếu không có `wpa_state=COMPLETED` và IPv4 hợp lệ, dừng Station, xóa credential tạm, giữ cấu hình cũ và quay lại Soft AP để nhập lại |
| Mất điện giữa lúc đang ghi file cấu hình Wi-Fi | Credential mới được ghi vào file tạm; chỉ commit sau khi kết nối thành công. Ghi file chính bằng `fsync()` file tạm → `rename()` → `fsync()` thư mục cha. File có magic/version/CRC32; boot kiểm tra, nếu sai thì backup và vào Soft AP |
| Cấu hình Wi-Fi không thay đổi | So sánh SSID/password trước khi ghi; không ghi lại nếu không đổi để giảm write wear trên thẻ SD |
| `hostapd`/`dnsmasq` startup bị treo | Timeout 10 giây; cleanup service dở, retry giới hạn và cập nhật trạng thái lỗi |
| Station/DHCP bị treo | Deadline 20 giây theo `CLOCK_MONOTONIC`; hết hạn cleanup và quay về Soft AP |
| `ioctl()` relay lỗi hoặc request đồng thời | Tuần tự hóa bằng `relay_fd_mutex`; không cập nhật `relay_state[]` khi ioctl lỗi; trả HTTP 500 |
| Relay module active-low/active-high khác dự kiến hoặc relay sai kênh | Đối chiếu datasheet/sơ đồ module, đo mức IN khi ON/OFF, kiểm tra mapping GPIO5/6/13/16 với relay 1–4 và cấu hình `active_low` tương ứng trong Device Tree/driver. Nếu bật relay 1 nhưng relay khác tác động, kiểm tra lại mapping trước; nếu đúng kênh nhưng logic đảo, sửa polarity. Chỉ dùng `libgpiod`/công cụ GPIO để kiểm tra phần cứng trong giai đoạn bring-up, không thay driver char device trong sản phẩm cuối |
| `/dev/spidev0.0` không tồn tại lúc boot | Main retry 5 lần, mỗi lần 1 giây; sau đó disable display, log lỗi và tiếp tục bằng LED + UART |
| ST7789 không phản hồi hoặc SPI write lỗi | Nếu một giao dịch/chunk SPI trả lỗi, tăng `spi_consecutive_errors`; reset bộ đếm khi truyền thành công. Khi lỗi liên tiếp đạt 3 lần, đặt `display_available=false`, ngừng gửi SPI và disable display output vĩnh viễn đến lần khởi động service tiếp theo; ghi syslog một lần. Các worker khác tiếp tục hoạt động. Deadline 5 giây chỉ là giám sát userspace, không cưỡng bức ngắt syscall kernel đang treo; systemd/watchdog là lớp phục hồi cuối cùng |
| HTTP body vượt giới hạn hoặc client gửi chậm | Body tối đa 4096 bytes; 413 nếu quá lớn; timeout đọc 2 giây/lần, tổng request 5 giây |
| SIGTERM khi webserver đang chờ | `poll()` listen socket tối đa 500ms; client recv/send có timeout; thread thoát có kiểm soát |
| Webserver nhận request không hợp lệ | Trả `400 Bad Request` hoặc `404 Not Found`; kiểm tra Content-Length, giới hạn kích thước body, kiểm tra ID relay và state |
| Nhấn giữ nút trong lúc relay đang bật | Chỉ yêu cầu chuyển sang Soft AP; không tự thay đổi trạng thái relay. Khi chuyển mode, relay giữ trạng thái an toàn theo thiết kế phần cứng; khi reboot driver đưa relay về OFF |
| `hostapd` không khởi động được | Kiểm tra exit status, cập nhật trạng thái lỗi; không khởi động Station đồng thời; thử khôi phục trạng thái mạng và ghi log lỗi không chứa mật khẩu |
| Không lấy được IP DHCP ở Station | Kiểm tra lại trạng thái kết nối và DHCP; hết timeout thì quay về Soft AP |
| Người dùng gửi nhiều cấu hình Wi-Fi liên tiếp | Chỉ lưu yêu cầu mới nhất khi một yêu cầu chưa được xử lý; bảo vệ vùng yêu cầu bằng mutex |
| Driver không mở được hoặc `ioctl()` thất bại | Báo lỗi, không cập nhật trạng thái phần mềm như thể thao tác phần cứng đã thành công |
| systemd dừng ứng dụng khi đang chuyển Wi-Fi | Nhận SIGTERM, đặt cờ stop, wifi manager dừng tiến trình con có timeout, join thread rồi đóng tài nguyên theo thứ tự shutdown |
| File cấu hình Wi-Fi bị sửa/hỏng | Kiểm tra magic, version, độ dài trường và CRC32 lúc boot; file không hợp lệ được đổi tên thành `/etc/devlinux/wifi.conf.bak` (ghi đè backup cũ có kiểm soát), gateway vào Soft AP |
| BLK TFT không nối GPIO | Nếu BLK nối cố định 3.3V thì luôn sáng, không cần GPIO12; nếu BLK nối GPIO12 thì bật đèn nền ở cả Station và Soft AP khi cần hiển thị |

---

### 8.1. Định dạng file cấu hình Wi-Fi và kiểm tra corruption

```c
struct wifi_config_file {
    uint32_t magic;       /* ví dụ 0x47575431 */
    uint16_t version;     /* hiện tại = 1 */
    uint16_t data_len;
    char ssid[33];
    char password[65];
    uint32_t crc32;       /* CRC trên header và data trước crc32 */
};
```

Khi boot, kiểm tra magic, version, độ dài trường, null terminator và CRC32. Nếu sai, không sử dụng cấu hình; đổi tên file lỗi thành `/etc/devlinux/wifi.conf.bak` (nếu backup cũ tồn tại thì đổi tên backup cũ thành `.bak.1`, sau đó giữ bản lỗi mới nhất ở `.bak`), fsync thư mục cha và vào Soft AP. Không factory-reset tự động theo số lần boot: cấu hình sai CRC đã đủ để bỏ qua credential lỗi và yêu cầu cấu hình lại; giữ file `.bak` để phục vụ debug. CRC32 chỉ phát hiện corruption ngoài ý muốn, không mã hóa password. Trước khi commit, so sánh với cấu hình hiện tại để tránh ghi lại không cần thiết. Nếu SSID/password không đổi thì không ghi lại file chính. Credential mới chỉ được commit sau khi kết nối thành công. Quy trình ghi bền vững: `write(temp)` → `fsync(temp_fd)` → `rename(temp, config)` → `fsync(parent_dir)`.

## 9. Bảng đối chiếu Requirement Coverage

| Requirement ID | Mô tả ngắn | Đề cập ở mục | Ghi chú |
|---|---|---|---|
| P1-M1 | Driver nút nhấn, GPIO interrupt, giữ ≥5s | 2, 3, 4.1, 5.2 | IRQ hai cạnh; userspace đo thời gian bằng monotonic timestamp |
| P1-M2 | Driver LED 3 trạng thái | 2, 3, 4.2 | OFF / ON / BLINK 500ms |
| P1-M3 | Driver 4 relay | 2, 3, 4.3, 6.3 | Điều khiển độc lập bằng ioctl |
| P1-M4 | Chuyển đổi Soft AP ↔ Station | 1, 2, 5 | wifi_manager_thread quản lý hostapd, dnsmasq, wpa_supplicant |
| P1-M5 | Webserver (config Wi-Fi + điều khiển relay) | 1, 2, 5.3, 6, 6.4 | HTTP thô qua TCP socket; có HTML form cho Wi-Fi và 4 relay |
| P1-M6 | Lưu Wi-Fi, tự kết nối lại | 5.1, 5.3, 8 | Lưu cấu hình an toàn; tự kết nối khi boot |
| P1-M7 | Màn hình hiển thị đúng 2 trạng thái | 1, 2, 3, 5 | Station: SSID/IP; Soft AP: SSID AP; phương án ST7789 dùng SPI |
| P1-M8 | LED phản ánh đúng trạng thái realtime | 1, 2, 4.2, 5 | Connecting: nháy; Connected: sáng; Disconnected/Soft AP: tắt |
| P1-M9 | systemd service | 1, 2, 7.1, 10.1 | `Type=simple`; SIGTERM → shutdown hợp tác → join → cleanup; systemd restart khi app thoát lỗi |

---

### 9.1. Backlight (BLK) của TFT

- Nếu BLK trên module nối cố định 3.3V: không cần GPIO12, đèn nền luôn bật khi cấp nguồn.
- Nếu module đưa BLK ra chân điều khiển: có thể nối GPIO12 (BCM 12, physical pin 32) nếu mức điện áp/dòng phù hợp. `display_thread` bật BLK ở cả Station và Soft AP; không tắt BLK trong Soft AP vì người dùng cần nhìn SSID để cấu hình. Nếu chưa triển khai quản lý idle có state machine riêng, giữ BLK luôn bật để tránh màn hình tối ngoài ý muốn.
- Chỉ cân nhắc giảm/tắt BLK ở trạng thái idle được xác định rõ; khi có sự kiện cấu hình phải bật lại. Kiểm tra sơ đồ module thực tế vì mạch BLK có thể khác nhau.

### 9.2. Bố cục hiển thị TFT

`display_thread` chỉ hiển thị hai màn hình theo yêu cầu:
- **Station:** dòng 1 `Wi-Fi Connected`; dòng 2 SSID (cắt tối đa theo chiều rộng); dòng 3 `IP: 192.168.x.x` theo IPv4 dotted-decimal chuẩn, không thêm số 0 ở đầu octet. Dùng font bitmap 16px cho tiêu đề và 12px cho SSID/IP.
- **Soft AP:** dòng 1 `Smart Config`; dòng 2 `Connect to:`; dòng 3 SSID AP; dòng 4 `192.168.4.1:8080`.
Mỗi lần snapshot cách nhau 200ms; chỉ redraw khi nội dung thay đổi để giảm SPI traffic.

### 9.3. Các quyết định đồng bộ và cleanup cần giữ nhất quán khi triển khai

- `state_mutex` chỉ bảo vệ dữ liệu trong `system_state_t`; không giữ mutex này khi chạy `systemctl`, chờ DHCP, gọi `ioctl()`, hoặc gửi HTTP response.
- `relay_fd_mutex` tuần tự hóa mọi `ioctl()` trên `relay_fd`. Main giữ quyền sở hữu FD và chỉ close sau khi `webserver_thread` đã kết thúc.
- Shutdown theo thứ tự: nhận SIGTERM/SIGINT ở main → đặt `running=false` và broadcast `state_cond` → các worker thoát khỏi `poll()`/I/O có timeout → wifi manager dừng và reap child process → join toàn bộ worker → đóng FD → giải phóng buffer → destroy condition variable/mutex.
- Không dùng `pthread_timedjoin_np()` làm giải pháp thay thế cho I/O timeout. Mục tiêu là mỗi worker tự có đường thoát hữu hạn; nếu một syscall kernel như SPI bị treo không thể hủy ở userspace, watchdog/systemd là lớp bảo vệ cuối cùng.

## 10. Rủi ro em thấy khó nhất trong project này

Rủi ro lớn nhất là chuyển đổi ổn định giữa Soft AP và Station, đặc biệt khi Wi-Fi sai mật khẩu hoặc DHCP không cấp được IP. Phần driver GPIO interrupt và đồng bộ trạng thái giữa các thread cũng cần kiểm thử kỹ để tránh race condition. Với màn hình ST7789, cần kiểm tra đúng thứ tự khởi tạo, SPI mode, tốc độ clock, định dạng RGB565 và timing của các chân DC/RESET để tránh màn hình trắng hoặc hiển thị sai màu.


### 10.1. Watchdog và systemd

Mỗi worker cập nhật `last_alive[i]` bằng timestamp `CLOCK_MONOTONIC` tại các điểm tiến triển xác định; biến timestamp được bảo vệ bằng mutex riêng hoặc atomic phù hợp. Main kiểm tra mỗi 5 giây. Các điểm cập nhật cụ thể: (1) `btn_thread`: sau mỗi lần `poll()` trả về, kể cả timeout không có event; (2) `led_thread`: sau mỗi chu kỳ đọc state/ghi mode LED 100ms; (3) `display_thread`: sau mỗi chunk SPI truyền thành công hoặc sau khi ghi nhận lỗi SPI; (4) `webserver_thread`: sau mỗi lần `poll()` listen socket trả về hoặc sau khi xử lý xong client; (5) `wifi_manager_thread`: sau mỗi bước dừng/khởi động service, kiểm tra `wpa_state`, DHCP hoặc hoàn tất một thao tác có deadline. Main không coi worker là treo trong thời gian chờ thuộc deadline đã khai báo (ví dụ Station tối đa 20 giây). Nếu một worker không cập nhật trong 30 giây ngoài khoảng chờ hợp lệ, main ghi `LOG_ERR`, đặt `fatal_worker_stall=true`, yêu cầu shutdown hợp tác, join worker và thoát mã lỗi khác 0 để systemd restart. Main không tự hủy thread vì có thể thread đang giữ mutex/FD.

File unit: `/etc/systemd/system/devlinux-gateway.service`
```ini
[Unit]
Description=DevLinux IoT Gateway
After=network.target
Wants=network.target
StartLimitIntervalSec=60
StartLimitBurst=3

[Service]
Type=simple
ExecStart=/usr/bin/gateway_app
Restart=on-failure
RestartSec=3
TimeoutStopSec=15
KillMode=control-group
User=root

[Install]
WantedBy=multi-user.target
```
`Type=simple` phù hợp vì main chạy foreground. `Restart=on-failure` khởi động lại khi app thoát lỗi; systemd giới hạn vòng restart bằng `StartLimitIntervalSec=60` và `StartLimitBurst=3` trong phần `[Unit]` (nếu vượt ngưỡng thì service chuyển failed, không restart vô hạn). SIGTERM là tín hiệu dừng bình thường; app phải hoàn tất shutdown trong `TimeoutStopSec=15`.


## 11. Checklist xác nhận trước khi mở PR code

Các test dưới đây cần thực hiện trên Raspberry Pi 3B thật, ghi kết quả PASS/FAIL và log liên quan vào `docs/test_report.md`.

| STT | Test | Thao tác | Kết quả mong đợi |
|---:|---|---|---|
| 1 | Boot khi chưa có Wi-Fi config | Xóa/đổi tên file config thử nghiệm rồi reboot | Gateway vào Soft AP; LED tắt theo quy ước; LCD hiển thị SSID Soft AP nếu SPI/LCD sẵn sàng |
| 2 | Boot với Wi-Fi config hợp lệ | Lưu config hợp lệ rồi reboot | wifi manager bootstrap Station; LED nháy khi connecting và sáng liên tục khi đã có `COMPLETED` + IPv4; LCD hiện SSID/IP |
| 3 | Nhấn giữ nút | Nhấn dưới 5 giây rồi nhấn giữ trên 5 giây | Dưới ngưỡng không chuyển mode; giữ ≥5 giây tạo đúng một yêu cầu Soft AP; không dùng polling/sleep để đo thời gian giữ |
| 4 | Smart Config thành công | Kết nối điện thoại vào Soft AP, nhập SSID/password đúng | Gateway dừng AP service, kết nối Station, nhận IPv4, commit config; LED sáng liên tục và LCD hiện SSID/IP |
| 5 | Smart Config sai password | Nhập password sai | Hết deadline thì quay lại Soft AP; config persistent cũ không bị ghi đè; password không xuất hiện trong log/HTTP response |
| 6 | Reboot persistence | Sau khi cấu hình Wi-Fi thành công, reboot | Tự kết nối lại bằng config đã lưu, không cần nhập lại |
| 7 | Relay độc lập | Bật/tắt lần lượt relay 1–4 từ web | Chỉ relay được chọn thay đổi; `relay_state[]` chỉ cập nhật sau ioctl thành công; xác nhận đúng mapping và polarity |
| 8 | LCD Station/Soft AP | Kiểm tra hai trạng thái mạng | Station hiển thị SSID + IPv4; Soft AP hiển thị SSID AP + địa chỉ truy cập |
| 9 | LCD lỗi SPI | Rút/cố tình làm lỗi kết nối LCD trong thử nghiệm có kiểm soát | Sau 3 lỗi SPI liên tiếp display bị disable; LED, Wi-Fi, webserver và relay vẫn hoạt động |
| 10 | HTTP input validation | Gửi body thiếu field, sai relay ID, body >4096 byte và client gửi chậm | Trả 400/404/413 phù hợp; không buffer overflow; client timeout không làm treo webserver |
| 11 | Resource open failure | Thử chạy khi thiếu từng device node bắt buộc; sau đó thử thiếu `/dev/spidev0.0` | Thiếu btn/LED/relay/listen socket: cleanup và thoát lỗi; thiếu SPI: fallback không LCD nhưng gateway tiếp tục |
| 12 | Shutdown | Chạy gateway rồi `systemctl stop devlinux-gateway` | SIGTERM được xử lý qua `sigwait`; worker thoát, child process được reap, join xong mới close FD; không có use-after-close/deadlock |
| 13 | File config corruption | Tạo file config sai magic/version/length/CRC | Không dùng credential lỗi; backup file hỏng có kiểm soát và vào Soft AP |
| 14 | Bộ nhớ | Chạy lặp request Wi-Fi/HTTP/relay và quan sát log | Không tăng cấp phát động theo số request; buffer fixed-size luôn kiểm tra giới hạn; không có memory leak |

**Điều kiện hoàn tất trước PR:** tất cả Must-have P1-M1 đến P1-M9 phải PASS; các test phần cứng cần ghi rõ module LCD ST7789 SPI và polarity relay thực tế. Nếu test nào chưa thực hiện được, ghi BLOCKED cùng nguyên nhân, không đánh dấu PASS chỉ dựa trên mô tả thiết kế.
