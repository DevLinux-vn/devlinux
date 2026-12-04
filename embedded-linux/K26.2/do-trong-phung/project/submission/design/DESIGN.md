# DESIGN.md — Project 1: IoT Gateway SmartHome
edit
**Học viên:** Đỗ Trọng Phụng | **Ngày nộp:** 03/12/2026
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
 /dev/gw_btn    hostapd / dnsmasq     /dev/gw_led  ST7789 display
 (GPIO IRQ)     wpa_supplicant        (char dev)   (SPI0 / fbdev)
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
           wifi request queue     /dev/gw_relay
                                      |
                              4 GPIO relay outputs
```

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
    wifi_state_t wifi_state;
    char ssid[33];
    char ip[16];
    char ap_ssid[33];
    int relay_state[4];       // 0: OFF, 1: ON
    int wifi_config_pending;  // Có yêu cầu cấu hình Wi-Fi mới
    int softap_requested;    // Có yêu cầu bật Soft AP
    int running;
} system_state_t;
```

`SystemState` là dữ liệu dùng chung trong nội bộ tiến trình. Mọi thao tác đọc/ghi các trường trên phải thực hiện khi đã khóa `state_mutex`.

---

## 2. Danh sách Process/Thread

| Tên | Loại (process/thread) | Vai trò | Tạo lúc nào | Kết thúc lúc nào | Giao tiếp với ai — qua kênh gì |
|---|---|---|---|---|---|
| `gateway_app` / `main` | Process / main thread | Khởi tạo tài nguyên, đọc cấu hình Wi-Fi, tạo thread, quản lý vòng đời chương trình | Khi systemd start service | Khi nhận SIGTERM/SIGINT và các thread đã kết thúc | Tạo các thread; chia sẻ `SystemState`, mutex và condition variable |
| `btn_thread` | Thread | Đọc event nhấn/thả từ `/dev/gw_btn`; xác định nhấn giữ từ 5 giây | Sau khi mở character device nút nhấn | Khi `running = 0` hoặc tiến trình dừng | Ghi `softap_requested` dưới `state_mutex`; báo `state_cond` |
| `wifi_manager_thread` | Thread | Quản lý Station/Soft AP, lưu cấu hình Wi-Fi, kiểm tra kết nối | Khi khởi tạo ứng dụng | Khi `running = 0` và hoàn tất thao tác mạng | Đọc yêu cầu trong `SystemState`; gọi `fork()` + `execvp()`; cập nhật trạng thái dưới mutex |
| `led_thread` | Thread | Điều khiển LED theo trạng thái Wi-Fi | Sau khi mở `/dev/gw_led` | Khi `running = 0` | Đọc `wifi_state` dưới mutex; gửi lệnh tới character device LED |
| `display_thread` | Thread | Hiển thị SSID/IP hoặc SSID Soft AP lên TFT | Sau khi khởi tạo giao diện màn hình | Khi `running = 0` | Đọc snapshot `SystemState` dưới mutex; cập nhật framebuffer |
| `webserver_thread` | Thread | Nhận HTTP request, hiển thị trang cấu hình Wi-Fi và điều khiển relay | Sau khi khởi tạo socket server | Khi `running = 0`, đóng socket và thoát | Đọc/ghi `SystemState`; gửi yêu cầu Wi-Fi qua mutex/condition variable; điều khiển relay qua `/dev/gw_relay` |

### Dữ liệu dùng chung của từng thread

- `btn_thread`: chỉ ghi `softap_requested`; không trực tiếp chạy lệnh chuyển Wi-Fi.
- `wifi_manager_thread`: đọc `softap_requested`, `wifi_config_pending`; cập nhật `wifi_state`, `ssid`, `ip`, `ap_ssid`.
- `led_thread`: chỉ đọc `wifi_state`; không sửa trạng thái Wi-Fi.
- `display_thread`: đọc `wifi_state`, `ssid`, `ip`, `ap_ssid`, `relay_state`; giao tiếp màn hình qua SPI0.
- `webserver_thread`: đọc trạng thái để chọn giao diện; ghi yêu cầu cấu hình Wi-Fi; cập nhật trạng thái relay sau khi thao tác driver thành công.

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

**Cấu hình màn hình thống nhất của project:** TFT LCD 2.8 inch ST7789, độ phân giải 240×320, giao tiếp SPI 4-wire trên SPI0. GPIO11 là SCLK, GPIO10 là MOSI, GPIO8 là CS, GPIO25 là DC và GPIO24 là RESET. GPIO12 chỉ dùng cho BLK nếu module cho phép điều khiển đèn nền bằng GPIO; nếu module nối BLK trực tiếp nguồn thì không cần khai báo chân này. Không sử dụng I2C cho màn hình trong thiết kế này.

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
- Có debounce để loại bỏ các cạnh giả do dội tiếp điểm. Debounce không được làm mất sự kiện nhấn giữ hợp lệ.
- Không dùng polling hoặc `sleep` để xác định thời gian giữ nút.

### 4.2. LED driver — `/dev/gw_led` (P1-M2)

- Driver cấu hình GPIO27 làm output.
- `open()` / `release()`: mở và đóng character device.
- `write()` hoặc `ioctl()` nhận một trong ba mode:
  - `LED_OFF`: tắt LED.
  - `LED_ON`: bật LED liên tục.
  - `LED_BLINK`: nháy LED với chu kỳ 500ms.
- Driver dùng delayed work/workqueue hoặc timer để tạo nhịp nháy, không busy-wait.
- Khi đổi mode, hủy lịch nháy cũ trước khi áp dụng mode mới để tránh trạng thái LED không xác định.
- Giá trị khởi tạo mặc định là OFF; ứng dụng sẽ cập nhật theo trạng thái Wi-Fi thực tế.

### 4.3. Relay driver — `/dev/gw_relay` (P1-M3)

- Driver quản lý độc lập GPIO5, GPIO6, GPIO13 và GPIO16.
- `open()` / `release()`: mở và đóng character device.
- `ioctl()` nhận lệnh SET/GET relay, gồm relay ID từ 1 đến 4 và trạng thái ON/OFF. Có thể dùng `write()` nếu định nghĩa định dạng lệnh cố định.
- Kiểm tra relay ID và trạng thái đầu vào trước khi thao tác GPIO; ID không hợp lệ trả về `-EINVAL`.
- Mỗi relay có trạng thái riêng; thay đổi relay này không ảnh hưởng relay khác.
- Khi driver được khởi tạo, cấu hình các chân output về trạng thái OFF an toàn. Mức điện GPIO tương ứng ON/OFF phải xác nhận theo loại module relay (active-high hay active-low).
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
- SPI0 phải được bật trong cấu hình Device Tree/boot; kiểm tra thiết bị `/dev/spidev0.0` tồn tại trước khi chạy ứng dụng.

---

## 5. Luồng Smart Config (Soft AP)

### 5.1. Khởi động gateway

1. systemd chạy `gateway_app`.
2. Ứng dụng khởi tạo mutex, condition variable và `SystemState`.
3. Đọc file cấu hình Wi-Fi đã lưu. Nếu có cấu hình hợp lệ, đặt trạng thái ban đầu là `WIFI_CONNECTING`; nếu chưa có thì đặt `WIFI_DISCONNECTED`.
4. Tạo các thread: `btn_thread`, `wifi_manager_thread`, `led_thread`, `display_thread`, `webserver_thread`.
5. `wifi_manager_thread` thử kết nối Station nếu có cấu hình đã lưu. Trong thời gian kết nối, LED nháy 500ms.
6. Nếu kết nối thành công, cập nhật SSID/IP và `WIFI_CONNECTED`; LED sáng liên tục. Nếu không có cấu hình hoặc kết nối thất bại, LED tắt và gateway chuyển sang Soft AP để người dùng cấu hình.

### 5.2. Chuyển Station → Soft AP

1. `btn_thread` phát hiện nút được giữ ít nhất 5 giây và đặt `softap_requested = 1`.
2. `wifi_manager_thread` nhận yêu cầu, chuyển trạng thái sang `WIFI_SOFT_AP` và thực hiện chuyển mode.
3. Dừng `wpa_supplicant` trước; xác nhận service đã dừng.
4. Cấu hình địa chỉ tĩnh `192.168.4.1/24` cho `wlan0`.
5. Khởi động `hostapd` để phát SSID, ví dụ `DevLinux_GW_<device_id>`.
6. Khởi động `dnsmasq` để cấp DHCP trong dải `192.168.4.2` đến `192.168.4.20`.
7. Webserver phục vụ trang nhập SSID/password tại địa chỉ `http://192.168.4.1:8080`.
8. `display_thread` hiển thị SSID Soft AP; LED tắt vì gateway không ở trạng thái kết nối Wi-Fi nhà.

### 5.3. Nhận cấu hình và chuyển Soft AP → Station

1. Người dùng nhập SSID/password và gửi `POST /wifi-config`.
2. Webserver kiểm tra dữ liệu đầu vào, ghi yêu cầu cấu hình vào `SystemState`, sau đó đánh thức `wifi_manager_thread`.
3. `wifi_manager_thread` dừng `hostapd` và `dnsmasq`; chỉ sau khi các service này dừng mới khởi động Station.
4. Ghi cấu hình cho `wpa_supplicant` bằng cách ghi file tạm rồi rename nguyên tử sang file cấu hình chính.
5. Khởi động `wpa_supplicant@wlan0`, yêu cầu DHCP cho `wlan0`.
6. Kiểm tra kết nối bằng `wpa_cli status` (tìm `wpa_state=COMPLETED`) hoặc `iw wlan0 link`; lấy IP hiện tại.
7. Nếu thành công, cập nhật `WIFI_CONNECTED`, SSID và IP; LED sáng liên tục; màn hình hiển thị SSID/IP.
8. Nếu thất bại trong khoảng 15–20 giây, dừng Station và quay lại Soft AP để người dùng nhập lại thông tin.

### 5.4. Chuyển đổi service và xử lý lỗi

- Chỉ `wifi_manager_thread` được quyền bật/tắt `hostapd`, `dnsmasq`, `wpa_supplicant`.
- Dùng `fork()` + `execvp()` để chạy `systemctl`, `ip`, `dhclient` hoặc lệnh tương ứng; chờ tiến trình con và kiểm tra exit status.
- Không chạy đồng thời `hostapd` và `wpa_supplicant` trên cùng `wlan0`.
- Nếu một bước chuyển mode thất bại, cập nhật trạng thái lỗi và thử đưa giao diện mạng về Soft AP để người dùng có thể cấu hình lại.
- SSID/password không ghi vào log. File cấu hình Wi-Fi chỉ cho root đọc/ghi (permission `0600`).

---

## 6. Thiết kế Webserver

### 6.1. Giao thức và cách triển khai

- Sử dụng HTTP thô trên TCP socket bằng C, không sử dụng framework web.
- Server bind cổng `8080`, listen và accept tuần tự; mỗi lần chỉ xử lý một client, phù hợp yêu cầu project.
- Webserver có thể bind `0.0.0.0:8080` để truy cập được ở cả Soft AP và Station. Trang gốc hiển thị nội dung theo mode hiện tại.
- Mỗi response có status line, `Content-Type`, `Content-Length` và `Connection: close`.
- Parser đọc request line, header `Content-Length` và body đầy đủ; xử lý nhiều lần `recv()` nếu dữ liệu chưa nhận đủ.
- Form `application/x-www-form-urlencoded` phải decode `%XX` và dấu `+`; giới hạn độ dài request và kiểm tra dữ liệu đầu vào.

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

Body của request relay chứa trạng thái mong muốn, ví dụ `state=on` hoặc `state=off`. Server kiểm tra ID, method và state trước khi gọi driver.

### 6.3. Giao tiếp với driver và Wi-Fi manager

- Khi nhận request relay, webserver gọi `ioctl()` trên `/dev/gw_relay`, kiểm tra kết quả, sau đó cập nhật `relay_state[id - 1]` dưới `state_mutex`.
- Khi nhận cấu hình Wi-Fi, webserver không tự chạy lệnh `systemctl`. Nó ghi SSID/password vào vùng yêu cầu được bảo vệ bởi mutex, đặt `wifi_config_pending = 1`, rồi gọi `pthread_cond_signal(&state_cond)`.
- `wifi_manager_thread` nhận yêu cầu và thực hiện kết nối. Webserver trả trang thông báo đang xử lý; trình duyệt có thể tải lại trang để xem trạng thái.
- Dữ liệu SSID/password không được phản hồi lại cho trình duyệt sau khi nhận và không ghi vào log.

---

## 7. Đồng bộ hoá & Race Condition

| Dữ liệu/tài nguyên dùng chung | Thread truy cập | Cách đồng bộ |
|---|---|---|
| `wifi_state` | `wifi_manager_thread` ghi; `led_thread`, `display_thread`, `webserver_thread` đọc | `state_mutex` |
| `ssid`, `ip`, `ap_ssid` | `wifi_manager_thread` ghi; `display_thread`, `webserver_thread` đọc | `state_mutex`; thread đọc copy snapshot rồi mở mutex |
| `relay_state[4]` | `webserver_thread` ghi; `display_thread` đọc | `state_mutex` |
| `softap_requested` | `btn_thread` ghi; `wifi_manager_thread` đọc | `state_mutex` + `state_cond` |
| `wifi_config_pending`, SSID/password yêu cầu mới | `webserver_thread` ghi; `wifi_manager_thread` đọc | `state_mutex` + `state_cond` |
| `running` | `main` ghi; tất cả thread đọc | `state_mutex` hoặc cơ chế atomic nhất quán |
| Character device relay | `webserver_thread` | Mở file descriptor dùng chung có mutex riêng, hoặc mỗi thao tác mở/đóng riêng |
| Chuyển đổi Wi-Fi service | Chỉ `wifi_manager_thread` | Một thread sở hữu thao tác, không cần nhiều thread cùng khóa service |

### Quy tắc đồng bộ

1. Không truy cập trực tiếp trường `SystemState` dùng chung nếu chưa khóa `state_mutex`.
2. Khi cần hiển thị hoặc tạo HTTP response, copy dữ liệu cần thiết vào biến cục bộ trong lúc giữ mutex, sau đó unlock trước khi xử lý chuỗi hoặc gửi mạng.
3. Không giữ `state_mutex` trong lúc chạy lệnh hệ thống, chờ Wi-Fi, đọc/ghi socket hoặc thao tác phần cứng có thể block.
4. `pthread_cond_wait()` luôn nằm trong vòng lặp kiểm tra điều kiện để tránh wake-up giả.
5. Không thực hiện `pthread_mutex_lock()`, cấp phát bộ nhớ hoặc gọi hàm có thể block trong interrupt handler của kernel driver.
6. Khi shutdown, `main` đặt `running = 0`, broadcast condition variable, đóng/đánh thức các tài nguyên đang chờ và `pthread_join()` tất cả thread trước khi thoát.

---

## 8. Edge Case / Failure Handling dự kiến

| Tình huống | Cách xử lý dự kiến |
|---|---|
| Sai password Wi-Fi khi Smart Config | Chờ tối đa 15–20 giây; nếu không có `wpa_state=COMPLETED`, dừng Station và quay lại Soft AP để nhập lại |
| Mất điện giữa lúc đang ghi file cấu hình Wi-Fi | Ghi vào file tạm, `fsync()` file, `rename()` nguyên tử sang file chính; khi boot kiểm tra file hợp lệ, nếu lỗi thì vào Soft AP |
| Webserver nhận request không hợp lệ | Trả `400 Bad Request` hoặc `404 Not Found`; kiểm tra Content-Length, giới hạn kích thước body, kiểm tra ID relay và state |
| Nhấn giữ nút trong lúc relay đang bật | Chỉ yêu cầu chuyển sang Soft AP; không tự thay đổi trạng thái relay. Khi chuyển mode, relay giữ trạng thái an toàn theo thiết kế phần cứng; khi reboot driver đưa relay về OFF |
| `hostapd` không khởi động được | Kiểm tra exit status, cập nhật trạng thái lỗi; không khởi động Station đồng thời; thử khôi phục trạng thái mạng và ghi log lỗi không chứa mật khẩu |
| Không lấy được IP DHCP ở Station | Kiểm tra lại trạng thái kết nối và DHCP; hết timeout thì quay về Soft AP |
| Người dùng gửi nhiều cấu hình Wi-Fi liên tiếp | Chỉ lưu yêu cầu mới nhất khi một yêu cầu chưa được xử lý; bảo vệ vùng yêu cầu bằng mutex |
| Driver không mở được hoặc `ioctl()` thất bại | Báo lỗi, không cập nhật trạng thái phần mềm như thể thao tác phần cứng đã thành công |
| systemd dừng ứng dụng khi đang chuyển Wi-Fi | Nhận SIGTERM, ngừng nhận request, kết thúc thread có kiểm soát và đóng file descriptor/socket |

---

## 9. Bảng đối chiếu Requirement Coverage

| Requirement ID | Mô tả ngắn | Đề cập ở mục | Ghi chú |
|---|---|---|---|
| P1-M1 | Driver nút nhấn, GPIO interrupt, giữ ≥5s | 2, 3, 4.1, 5.2 | IRQ hai cạnh; userspace đo thời gian bằng monotonic timestamp |
| P1-M2 | Driver LED 3 trạng thái | 2, 3, 4.2 | OFF / ON / BLINK 500ms |
| P1-M3 | Driver 4 relay | 2, 3, 4.3, 6.3 | Điều khiển độc lập bằng ioctl |
| P1-M4 | Chuyển đổi Soft AP ↔ Station | 1, 2, 5 | wifi_manager_thread quản lý hostapd, dnsmasq, wpa_supplicant |
| P1-M5 | Webserver (config Wi-Fi + điều khiển relay) | 1, 2, 5.3, 6 | HTTP thô qua TCP socket |
| P1-M6 | Lưu Wi-Fi, tự kết nối lại | 5.1, 5.3, 8 | Lưu cấu hình an toàn; tự kết nối khi boot |
| P1-M7 | Màn hình hiển thị đúng 2 trạng thái | 1, 2, 3, 5 | Station: SSID/IP; Soft AP: SSID AP; phương án ST7789 dùng SPI |
| P1-M8 | LED phản ánh đúng trạng thái realtime | 1, 2, 4.2, 5 | Connecting: nháy; Connected: sáng; Disconnected/Soft AP: tắt |
| P1-M9 | systemd service | 1, 2, 8 | systemd khởi chạy cùng hệ thống; xử lý SIGTERM khi dừng |

---

## 10. Rủi ro em thấy khó nhất trong project này

Rủi ro lớn nhất là chuyển đổi ổn định giữa Soft AP và Station, đặc biệt khi Wi-Fi sai mật khẩu hoặc DHCP không cấp được IP. Phần driver GPIO interrupt và đồng bộ trạng thái giữa các thread cũng cần kiểm thử kỹ để tránh race condition. Với màn hình ST7789, cần kiểm tra đúng thứ tự khởi tạo, SPI mode, tốc độ clock, định dạng RGB565 và timing của các chân DC/RESET để tránh màn hình trắng hoặc hiển thị sai màu.
