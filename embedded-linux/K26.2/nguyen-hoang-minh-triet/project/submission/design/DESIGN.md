# Đề xuất thiết kế — IoT Gateway SmartHome

**Học viên** Nguyen Hoang Minh Triet · **Ngày nộp** 13/12/2026  
**Phần cứng** Raspberry Pi 5

Xây dựng gateway có thể nhận cấu hình Wi-Fi từ điện thoại và điều khiển
bốn relay trong mạng nội bộ. Trọng tâm là ba character driver tự viết cho nút nhấn,
LED RGB và relay. Phần web sẽ dùng giao diện đơn giản để thao tác với thiết bị.

## 1. Kiến trúc tổng thể

Tiến trình C với `main` và bốn luồng phụ. Luồng nút có thể chờ
ngắt trong khi luồng web phục vụ HTTP. Tách OLED khỏi LED giúp một lần truyền
I2C chậm không trì hoãn lệnh đổi màu hay lệnh relay. Chỉ `main` điều phối
`wlan0` theo từng bước nên không cần thêm luồng kết nối Wi-Fi.
Các luồng dùng bộ lập lịch mặc định của Linux, không gắn cố định vào lõi CPU.

```mermaid
flowchart TB
    B["Nút nhấn → btn_driver"] -->|read / poll| BTN
    C["Điện thoại"] <-->|HTTP| WEB
    subgraph APP["smarthome-gateway"]
        BTN["button_thread"] -->|ENTER_AP| Q["queue_mutex + queue_cond"]
        WEB["sh_web_thread"] -->|WIFI_CONFIG| Q
        Q -->|signal| MAIN["main"]
        MAIN -.->|timedwait ≤ 250 ms| Q
        MAIN -->|Wi-Fi, SSID, IP| S["state_mutex + state_cond"]
        WEB <-->|Đọc mạng, ghi relay| S
        S -->|broadcast| LED["led_thread"]
        S -->|broadcast| OLED["sh_oled_thread"]
        LED -.->|cond_wait| S
        OLED -.->|cond_wait| S
    end
    MAIN -->|posix_spawn / waitpid| NET["systemctl → Soft AP hoặc Station"]
    WEB -->|ioctl| R["relay_driver → 4 relay"]
    LED -->|ioctl| L["led_driver → RGB"]
    OLED -->|I2C| D["SSD1306"]
```

## 2. Danh sách process và thread

| Thành phần | Loại | Vai trò và dữ liệu trao đổi | Bắt đầu | Kết thúc |
|---|---|---|---|---|
| `smarthome-gateway` / `main` | Tiến trình / luồng chính | Nhận sự kiện, quản lý mạng, ghi SSID/IP và cờ dừng | systemd gọi lúc boot | Sau khi thu hồi các luồng phụ |
| `button_thread` | Thread | Đọc sự kiện driver, gửi `ENTER_AP` | Khi mở được thiết bị nút | Khi có cờ dừng |
| `led_thread` | Thread | Đọc trạng thái kết nối, gửi lệnh LED | Khi mở được thiết bị LED | Khi có cờ dừng |
| `sh_oled_thread` | Thread | Đọc chế độ, SSID và IP, cập nhật OLED | Sau khi khởi tạo I2C | Khi có cờ dừng |
| `sh_web_thread` | Thread | Nhận HTTP, gửi `WIFI_CONFIG`, đọc trạng thái mạng và cập nhật relay | Khi socket và relay sẵn sàng | Khi có cờ dừng |

Dự kiến bật `smarthome-gateway.service` tại `multi-user.target` với
`ExecStart=/usr/bin/smarthome-gateway` và `Restart=on-failure`.
Gateway có thể khởi động khi chưa có Wi-Fi.

1. `main` khởi tạo khóa và hàng đợi, mở lần lượt ba device nút, LED, relay
   và đọc `RELAY_GET_ALL` để lấy trạng thái ban đầu. Sau đó mở `/dev/i2c-1`
   và tạo socket lắng nghe `listen_fd` trên cổng 8080.
2. Khi đủ tài nguyên, `main` gọi `pthread_create()` lần lượt cho `button_thread`,
   `led_thread`, `sh_oled_thread` và `sh_web_thread`, rồi bắt đầu chọn chế độ mạng.
3. Khi nhận SIGTERM hoặc gặp lỗi khởi tạo, `main` đóng hàng đợi, đặt cờ dừng,
   đánh thức và `pthread_join()` các luồng đã tạo. Sau đó đóng các fd đã mở
   theo thứ tự ngược lại, từ `listen_fd` đến I2C, relay, LED và nút.
   Các fd đặt close-on-exec để tiến trình con không giữ thiết bị sau khi
   gateway thoát. Cuối cùng, `main` hủy các condition variable và mutex.

**Bộ nhớ ứng dụng.** Luồng web dùng lại bộ đệm có kích thước cố định cho
từng client (header tối đa 4 KiB, body 1 KiB). Ô cấu hình nằm trong struct
gateway do `main` quản lý. Mỗi bên dùng `explicit_bzero()` xóa bản sao mật khẩu
và dữ liệu form khi chuyển giao xong, gặp lỗi hoặc hủy. Sau khi join, `main`
xóa phần còn lại trong hàng đợi. Mỗi lần `getifaddrs()` thành công phải có
`freeifaddrs()` trên cả đường trả về sớm.

## 3. Phân bổ GPIO và I2C

Các chân dưới đây sẽ được khai báo trong Device Tree overlay. Cột pin vật lý
chỉ vị trí trên header 40 chân của Pi 5.

| Tín hiệu | GPIO | Pin vật lý | Khai báo / cực tính |
|---|---|---|---|
| Nút Smart Config | 5 | 29 | `button-gpios`, active-low |
| Relay 1 | 6 | 31 | `relay-gpios[0]`, active-high |
| Relay 2 | 13 | 33 | `relay-gpios[1]`, active-high |
| Relay 3 | 19 | 35 | `relay-gpios[2]`, active-high |
| Relay 4 | 26 | 37 | `relay-gpios[3]`, active-high |
| RGB — R | 17 | 11 | `red-gpios`, active-high |
| RGB — G | 27 | 13 | `green-gpios`, active-high |
| RGB — B | 22 | 15 | `blue-gpios`, active-high |
| OLED — SDA / SCL | 2 / 3 | 3 / 5 | I2C, cấu hình qua Device Tree |

Nút nối GPIO5 với GND và dùng pull-up nội. LED RGB chung GND và bốn relay đều kích mức cao.
OLED dùng SSD1306 128×64 tại địa chỉ I2C `0x3C` trên `/dev/i2c-1`.

## 4. Thiết kế từng driver char device

Mỗi driver sẽ đăng ký `cdev` với `struct file_operations` riêng. GPIO lấy
từ Device Tree bằng `devm_gpiod_get()` hoặc `devm_gpiod_get_index()`.
Khi `probe()`, cấu hình nút là input, LED và relay là `GPIOD_OUT_LOW`.

| Thiết bị dự kiến | `open()` | `read()` / `poll()` | `write()` | `ioctl()` |
|---|---|---|---|---|
| `/dev/smarthome-btn` | Chỉ đọc | Chờ và nhận sự kiện giữ nút | Không dùng | Không dùng |
| `/dev/smarthome-led` | Đọc/ghi | Không dùng | Không dùng | `LED_SET`, `LED_GET` |
| `/dev/smarthome-relay` | Đọc/ghi | Không dùng | Không dùng | `RELAY_SET`, `RELAY_GET_ALL` |

**Vòng đời thiết bị và lần mở**

- Trong `.open()`, driver kiểm tra cờ `opened` dưới mutex. Nếu bận, trả
  `-EBUSY`. Nếu thành công, đặt `opened = true`, giữ tham chiếu bằng
  `get_device()` và lưu con trỏ tới struct thiết bị trong `file->private_data`.
- VFS đếm tham chiếu đến `struct file`. Hai fd do `dup()` tạo ra cùng trỏ tới
  một lần mở. Khi tham chiếu cuối được bỏ, kể cả khi tiến trình bị kill,
  VFS gọi `.release()` một lần. Driver dọn theo bảng dưới, bỏ cờ `opened`
  rồi gọi `put_device()`. Chỉ cho mở lại khi đã dọn xong.

| Driver | Việc thực hiện trong `.release()` khi thiết bị còn hoạt động |
|---|---|
| Nút | Vô hiệu hóa lần giữ, ngăn IRQ đặt thêm work cho phiên cũ, hủy đồng bộ work chống dội và giữ nút, xóa sự kiện chờ |
| LED | Ngăn work tự hẹn lại, gọi `cancel_delayed_work_sync()` rồi đặt cả ba kênh về LOW |
| Relay | Dưới mutex của driver, đặt bốn ngõ ra về LOW và đưa mask về 0 khi ghi thành công |

LED và relay dùng `gpiod_set_value_cansleep(desc, 0)` trên từng chân active-high.
Nếu API của kernel đích trả lỗi, ghi log và tiếp tục tắt các kênh còn lại. Trước khi chờ
hủy work, nhả khóa mà work cần để thoát. GPIO vẫn thuộc driver giữa các lần mở.

Khi gỡ driver, `remove()` đánh dấu thiết bị đã gỡ, chặn mở mới, dừng IRQ,
hủy work, đánh thức bên chờ và đưa ngõ ra OFF trước khi kernel thu hồi GPIO
qua devres. Không gọi `gpiod_put()` lần nữa cho GPIO do `devm_*` quản lý.
Fd cũ nhận `-ENODEV` và `.release()` bỏ qua phần GPIO nếu đã gỡ. Struct thiết bị
cấp bằng `kzalloc()` sẽ được `kfree()` trong callback giải phóng của
`struct device` sau lần `put_device()` cuối. Nếu probe lỗi, thu hồi theo
thứ tự ngược các bước đã thành công.

### 4.1. Nút Smart Config

Driver sẽ nhận ngắt cạnh xuống khi nhấn và cạnh lên khi nhả. Em dự kiến chống
dội 30 ms, lưu thời điểm cạnh nhấn ổn định theo đồng hồ monotonic và hẹn
`delayed_work` tại mốc 5 giây. Nếu nút vẫn được giữ, driver phát một sự kiện
`BTN_LONG_PRESS` ngay khi đủ ngưỡng. Nhả sớm sẽ hủy lần đo. Nếu work chạy
muộn, nhánh nhả sẽ đối chiếu thời gian và cờ đã phát để tránh mất hoặc lặp sự kiện.

### 4.2. LED RGB

`led_thread` sẽ chờ `state_cond` và gửi `LED_SET` khi màu hoặc chế độ thay đổi.
Driver dùng `delayed_work` để đổi pha nháy. Khi chuyển sang ON/OFF, driver
hủy work cũ trước khi đặt mức mới để tránh chớp lại sau khi tắt.

| Trạng thái Wi-Fi | LED dự kiến |
|---|---|
| Đang kết nối Station | Xanh dương nháy chu kỳ 500 ms, sáng 250 ms và tắt 250 ms |
| Station đã kết nối và có IPv4 | Xanh lá sáng liên tục |
| Chưa kết nối hoặc đang phát AP | Tắt cả ba kênh |

### 4.3. Relay

Một driver quản lý bốn ngõ ra. `RELAY_SET` nhận ID từ 1 đến 4 và trạng thái
đích 0 hoặc 1. Driver chỉ đổi GPIO tương ứng. `RELAY_GET_ALL` trả về bốn bit
thấp của `uint32_t relay_mask` để ứng dụng đọc lại mức logic đã đặt.
Driver dùng cùng một mutex cho SET, GET và thao tác tắt khi đóng thiết bị.
Trong SET, driver giữ khóa khi ghi GPIO và chỉ cập nhật bit tương ứng nếu
ghi thành công. Nhờ vậy GET không thể đọc giữa hai bước này.

## 5. Luồng Smart Config

1. Khi boot, gateway sẽ ưu tiên mạng đã kết nối thành công gần nhất. Nếu chưa có
   cấu hình dùng được, gateway sẽ vào Soft AP.
2. Khi người dùng giữ nút đủ 5 giây, `main` sẽ khóa việc nhận lệnh relay mới
   theo mục 7.3, dừng `udhcpc` và `wpa_supplicant`,
   chờ chúng dừng hẳn rồi gán `192.168.4.1/24` cho `wlan0`.
3. `hostapd` sẽ phát mạng `Pi5_Smarthome` và `dnsmasq` cấp IP cho điện thoại.
   OLED hiển thị SSID của AP khi mạng sẵn sàng.
4. Người dùng mở `http://192.168.4.1:8080/` rồi nhập SSID và mật khẩu Wi-Fi nhà.
   Webserver gửi phản hồi trước khi chuyển yêu cầu cho `main`.
5. `main` lưu cấu hình thử vào `/etc/smarthome/wpa_supplicant-wlan0.conf`,
   chờ `dnsmasq` và `hostapd` dừng hẳn, bỏ IP AP rồi khởi động `wpa_supplicant` và `udhcpc`.
6. Khi Station kết nối thành công theo mục 5.1, gateway sẽ lưu bản cấu hình
   hoạt động gần nhất vào `/var/lib/smarthome/last-good-wifi.conf`, bật LED
   xanh lá và hiển thị SSID cùng IPv4 trên OLED.

### 5.1. Điều kiện kết nối và thời hạn chờ

Chỉ `main` gọi `posix_spawn()` để chạy tiến trình ngắn hạn
`systemctl --no-block start/stop <unit>` với tên unit cố định. Không tạo thêm
thread điều khiển service. `main` thu kết quả bằng `waitpid(..., WNOHANG)`.
Mã thoát 0 chỉ cho biết systemd đã nhận yêu cầu. Bước start cần unit
`active`, bước stop cần `inactive` và không còn job start đang chờ.

| Tình huống | Quyết định của `main` |
|---|---|
| Lệnh thành công | Đọc `systemctl show -p ActiveState --value <unit>` mỗi giây. Nếu sau 2 giây vẫn đang chuyển thì cảnh báo một lần. Hạn mỗi bước start/stop là 30 giây |
| Không chạy được lệnh start/stop hoặc mã thoát khác 0 | Dừng bước hiện tại, ghi unit, thao tác, mã lỗi và thông báo. Kiểm tra lại unit và dọn phần đã khởi động. Không thử lại nếu thiếu unit hoặc thiếu quyền |
| Một lần gọi `systemctl` quá 3 giây | Kết thúc và thu hồi tiến trình con. Job trong systemd có thể còn chạy, nên phải kiểm tra lại trạng thái và job trước khi gửi lệnh khác |
| Truy vấn trạng thái lỗi tạm thời | Thử lại tối đa hai lần cách nhau 1 giây trong hạn ban đầu. Nếu vẫn không xác định được trạng thái, giữ LED tắt và báo lỗi, không bật chế độ đối nghịch |
| Unit đích vào `failed` hoặc bước chuyển quá hạn | Hủy lượt thử và dọn các unit vừa khởi động. Nếu Station lỗi, chỉ khôi phục AP sau khi xác nhận Station và DHCP client đã dừng, không còn job start. Nếu AP lỗi, báo lỗi và chờ giữ nút để thử lại |

Để công bố AP sẵn sàng, cần đồng thời có `hostapd` báo `ENABLED`,
`192.168.4.1/24` trên `wlan0` và `dnsmasq` hoạt động với socket DHCP
UDP 67 phục vụ AP. Nếu sau 15 giây kể từ khi unit AP active vẫn thiếu
một điều kiện, xử lý như lỗi khởi động AP.

| Mốc thời gian | Việc `main` dự kiến thực hiện |
|---|---|
| Khi Station chuyển sang `active` | Dùng `CLOCK_MONOTONIC` đặt hạn chung 30 giây cho xác thực và DHCP, áp dụng cả lúc boot và khi thử cấu hình mới |
| Mỗi lần có sự kiện hoặc sau tối đa 250 ms chờ `queue_cond` | Xử lý dừng/hủy trước, kiểm tra hạn của bước hiện tại và xem đã đến lúc kiểm tra mạng chưa |
| Khoảng mỗi giây | Gọi `check_station_status()` khi chờ Station, kiểm tra điều kiện sẵn sàng khi mở AP hoặc kiểm tra liên kết và IP khi online |
| Hết hạn kết nối | Nếu chưa đủ cả hai điều kiện, dừng Station, quay lại AP và báo lỗi xác thực hoặc DHCP theo thông tin thu được |

`check_station_status()` sẽ đọc `wpa_cli -i wlan0 status` và dùng `getifaddrs()`
kiểm tra địa chỉ IPv4 trên `wlan0`. Cần đồng thời có `wpa_state=COMPLETED`
và địa chỉ unicast do DHCP cấp trong lượt Station hiện tại. Trước khi xin IP,
gateway dọn địa chỉ cũ. Loại `0.0.0.0`, loopback, link-local `169.254.0.0/16`
và IP AP `192.168.4.1`. Một địa chỉ khác trong `192.168.4.0/24` vẫn hợp lệ
nếu router nhà vừa cấp nó. Nếu xác thực xong ở giây 25, DHCP chỉ còn 5 giây.

### 5.2. Hủy kết nối khi giữ nút

Sự kiện `ENTER_AP` đánh thức `main` ngay cả khi chưa tới kỳ kiểm tra mạng.
`main` kiểm tra yêu cầu hủy trước mỗi bước và sau khi nhận kết quả lệnh,
trước khi lưu cấu hình tốt hoặc công bố kết nối. Mỗi lần đổi chế độ hoặc
hủy, `main` tăng `network_generation` dưới `state_mutex` để bỏ kết quả cũ.
Khi hủy kết nối, `main` thực hiện lại bước 2–3. Nếu AP đã sẵn sàng,
gateway chỉ hủy form đang chờ. Thời gian chờ 250 ms không bao gồm thời gian
chạy lệnh hay ghi file. Webserver vẫn xử lý các kết nối TCP còn hoạt động.

### 5.3. Trình tự theo từng kịch bản

```mermaid
sequenceDiagram
    participant W as Web / nút
    participant M as main
    participant N as systemd và wlan0
    participant D as LED / OLED
    alt Boot với mạng đã lưu
        M->>N: Khởi động Station và DHCP
        N-->>M: COMPLETED và IPv4 mới
        M-->>D: broadcast trạng thái Station, SSID và IP
    else Boot với mạng đã lưu nhưng kết nối thất bại
        M->>N: Khởi động Station và DHCP
        N-->>M: Xác thực thất bại hoặc hết hạn
        M->>N: Dừng Station và DHCP, chờ dừng hẳn
        M->>N: Gán IP AP, chạy hostapd và dnsmasq
        N-->>M: AP và DHCP sẵn sàng
        M-->>D: LED tắt, hiện SSID AP
    else Giữ nút khi đang ở Station
        W->>M: ENTER_AP qua queue_cond
        M->>M: Chặn lệnh relay mới, chờ lệnh đang chạy
        M->>N: Dừng Station và DHCP rồi mở AP
        N-->>M: AP sẵn sàng
        M-->>D: Hiện SSID AP
    else Cấu hình mới hết hạn
        W->>M: WIFI_CONFIG qua queue_cond sau HTTP 202
        M->>M: Lấy form, nhả queue_mutex, kiểm tra phiên AP
        M->>N: Dừng AP rồi khởi động Station
        M-->>D: LED nháy
        Note over M,N: Hết 30 giây vẫn chưa có IPv4 hợp lệ
        M->>N: Dừng Station và DHCP rồi mở lại AP
        N-->>M: AP sẵn sàng
        M-->>D: LED tắt, hiện SSID AP
    end
```

## 6. Thiết kế webserver

Em dự kiến dùng socket TCP cổng 8080, xử lý tuần tự từng kết nối HTTP.
Trang cấu hình có hai ô nhập và nút kết nối. Trang điều khiển có bốn nút ON/OFF.

| Route dự kiến | Xử lý |
|---|---|
| `GET /` | Trả trang phù hợp với chế độ mạng |
| `POST /wifi-config` | Chỉ nhận ở AP, kiểm tra form rồi gửi yêu cầu qua hàng đợi |
| `POST /relay` | Kiểm tra ID, trạng thái đích và quyền điều khiển theo mục 7.3. Trả 409 nếu đang chuyển mạng, 503 nếu ioctl lỗi hoặc 303 về `/` khi thành công |

Form Wi-Fi gửi `ssid` và `password` bằng UTF-8 với kiểu
`application/x-www-form-urlencoded`. Webserver tách
trường theo `&` và dấu `=` đầu tiên rồi mới giải mã từng giá trị đúng một lần.
`+` biểu diễn khoảng trắng, `%2B` là dấu cộng và `%40` là `@`. Sau giải mã,
kiểm tra độ dài theo byte, từ chối trường trùng, mã `%XX` sai, NUL và xuống dòng.
Giới hạn SSID 1–32 byte. Mã hóa các ký tự đặc biệt của SSID khi đưa vào HTML,
không điền lại mật khẩu.

Webserver giữ chỗ cho cấu hình hợp lệ, gửi `202 Accepted` kèm trang
chờ hướng dẫn chuyển về Wi-Fi nhà, rồi mới đưa dữ liệu cho `main`. Nếu gửi lỗi,
webserver hủy chỗ giữ. Mã 202 chỉ xác nhận gateway đã tiếp nhận yêu cầu.

| Socket | Cách chờ và giải phóng |
|---|---|
| `listen_fd` | `poll()` chờ `POLLIN` tối đa 500 ms, sau đó kiểm tra cờ dừng. Chỉ `accept()` khi có kết nối chờ |
| `client_fd` | Dùng socket không chặn. Đặt hạn 3 giây từ lúc nhận kết nối cho toàn bộ request và response. Mỗi lần `poll()` chờ `POLLIN` hoặc `POLLOUT` tối đa 500 ms hoặc thời gian còn lại nếu ngắn hơn |

Sau mỗi lần chờ, webserver kiểm tra cờ dừng và hạn ban đầu. Nhận thêm vài byte
không gia hạn. Đọc đủ `Content-Length` trước khi xử lý POST. Nếu nhận thiếu
khi hết hạn, trả 408 nếu còn gửi được rồi đóng client. Đóng `client_fd` sau
một phản hồi, khi có lỗi hoặc khi dừng. `listen_fd` do `main` đóng theo mục 2.

## 7. Đồng bộ hoá và race condition

| Tài nguyên | Cách bảo vệ dự kiến |
|---|---|
| Chế độ mạng, SSID, IP, trạng thái relay và cờ dừng | `state_mutex` bảo vệ dữ liệu. LED và OLED chờ `state_cond` rồi sao chép trạng thái trước khi xuất ra thiết bị |
| Hàng đợi từ nút và webserver | `queue_mutex` bảo vệ thao tác thêm/lấy và cờ đang xử lý cấu hình. `queue_cond` đánh thức `main` |
| Lần giữ nút, chế độ nháy và ngõ ra relay | Mỗi driver dùng khóa riêng để phối hợp xử lý ngắt dạng threaded IRQ, work và ioctl tương ứng |

### 7.1. Hàng đợi và thứ tự ưu tiên

Dung lượng tối đa là **một yêu cầu Wi-Fi và một cờ nút độc lập**. Luồng gửi
không chờ ô trống. Các lệnh relay đi thẳng từ luồng web đến driver qua ioctl
nên không thể làm đầy hàng đợi này.

| Sự kiện | Dữ liệu dự kiến | Khi đã có yêu cầu |
|---|---|---|
| `ENTER_AP` | Một cờ `bool enter_ap` dành riêng cho nút | Gộp các lần nhấn trùng. Nút được ưu tiên và hủy cấu hình đang chờ |
| `WIFI_CONFIG` | Một ô gồm `uint64_t request_id`, `uint64_t request_generation`, `char ssid[33]`, `char password[65]` và `bool open` | Nếu ô đang được giữ, đã xếp hàng hoặc đang xử lý, trả HTTP 409 ngay |

Dưới `queue_mutex`, luồng web kiểm tra ô trống, cấp `request_id` mới và giữ
chỗ trước khi trả 202. `request_generation` lấy từ bản chụp phiên AP lúc
nhận form. Gửi xong, web lấy lại `queue_mutex`. Nếu ID còn khớp, web chép
dữ liệu vào ô, đặt `queued` và báo `queue_cond`. Nếu gửi lỗi, chỉ giải phóng
chỗ mang đúng ID đó. Nếu ID đã đổi, web xóa bản sao của mình và giữ nguyên ô mới.

`main` xử lý theo thứ tự **dừng → ENTER_AP → WIFI_CONFIG**.

1. Khi đóng hàng đợi, từ chối yêu cầu mới và xóa dữ liệu chờ.
2. Nếu có yêu cầu về AP, luồng nút đặt `enter_ap`, tăng `request_id`, hủy ô
   cấu hình cũ và báo `queue_cond`. Dù web vừa gửi xong 202, ID cũ cũng
   không thể đưa cấu hình trở lại. Chặn form mới cho tới khi xử lý xong nút.
3. Khi lấy cấu hình, `main` bỏ cờ `queued` nhưng giữ ô bận, nhả `queue_mutex`
   rồi kiểm tra trạng thái dưới `state_mutex`. Nếu AP chưa sẵn sàng hoặc
   `request_generation != network_generation`, hủy yêu cầu trước khi ghi file
   hay gọi service. Ghi log ID và lý do hủy, không ghi nội dung form.
4. Khi hoàn tất hoặc hủy, `main` xóa bản sao riêng. Dưới `queue_mutex`, chỉ
   xóa nội dung và giải phóng ô nếu `request_id` vẫn thuộc yêu cầu vừa xử lý.

### 7.2. Đánh thức và đọc trạng thái nhất quán

`main` cập nhật chế độ, SSID, IP, lỗi mạng và `switch_pending`. Luồng web
quản lý `relay_busy` và `relay_mask`. Mỗi bên khi công bố kết quả sẽ tăng `state.version`
và gọi `pthread_cond_broadcast(&state_cond)` trước khi nhả `state_mutex`.
Khi dừng, `main` đặt `closed` và báo `queue_cond`, rồi đặt `stop`, tăng phiên
bản và báo `state_cond` dưới từng khóa tương ứng.

Mỗi luồng LED/OLED sẽ đọc một bản ban đầu rồi lặp theo mã giả sau.

```text
lock(state_mutex)
while !state.stop && state.version == seen_version:
    cond_wait(state_cond, state_mutex)
if state.stop:
    unlock(state_mutex)
    return
snapshot = sao chép giá trị các trường cần hiển thị
seen_version = state.version
unlock(state_mutex)
xuất snapshot qua ioctl hoặc I2C
```

Nếu thức giả mà phiên bản chưa đổi, luồng quay lại chờ. Nếu trạng thái đổi
trong lúc xuất, `seen_version` vẫn là phiên bản vừa sao chép. Vòng sau sẽ lấy
ngay bản mới nhất dù broadcast diễn ra khi luồng chưa quay lại chờ.

Với `queue_cond` dùng `CLOCK_MONOTONIC`, mỗi vòng điều phối có hạn chờ 250 ms.
`main` giữ `queue_mutex` khi kiểm tra `while (!closed && !enter_ap && !queued)`
và gọi `pthread_cond_timedwait(&queue_cond, &queue_mutex, &deadline)`.
Hàm này nhả mutex đồng thời với việc vào chờ và lấy lại mutex trước khi trả về.
Trong lúc đó, nút và web vẫn gửi được sự kiện. Thức giả không đặt lại hạn.
Kể cả khi hết hạn, `main` kiểm tra lại các cờ, lấy sự kiện theo mục 7.1 rồi
nhả khóa trước khi xử lý mạng.

### 7.3. Cập nhật relay và tránh deadlock

Driver relay chỉ quản lý GPIO và mask. Ứng dụng quyết định khi nào được
điều khiển relay. Hai cờ dưới cùng `state_mutex` sẽ xác định thứ tự xử lý.

1. Ngay trước ioctl, web lấy `state_mutex`, kiểm tra Station còn kết nối, có IPv4 hợp lệ và
   cả `stop`, `switch_pending`, `relay_busy` đều bằng 0. Nếu thiếu điều kiện,
   nhả khóa và trả 409. Nếu đủ, đặt `relay_busy = true` trước khi nhả khóa.
2. Khi cần đổi mạng, `main` đặt `switch_pending = true` và đọc `relay_busy`
   trong cùng lần giữ khóa. Nếu web đã nhận lệnh, `main` nhả khóa và kiểm tra
   lại ở vòng điều phối sau. Chỉ khi hết bận mới đổi mode và gọi service.
   Nếu `main` đặt cờ trước, bước 1 sẽ chặn lệnh mới. `main` chỉ xóa
   `switch_pending` khi Station đạt mục 5.1.
3. Ví dụ, để bật relay 2, web gọi `RELAY_SET(2, 1)` ngoài khóa. Dưới `state_mutex`, nếu thành
   công thì đặt bit 1 trên mask hiện tại, kể cả khi có yêu cầu vào AP vừa đến
   hoặc mất sóng. Việc này giữ đúng kết quả đã ghi và không ghi đè IP mới.
   Nếu ioctl lỗi, giữ mask cũ. Cả hai nhánh đều xóa `relay_busy`, tăng phiên bản,
   broadcast rồi nhả khóa trước khi trả 303 hoặc 503 tương ứng.

Mỗi luồng chỉ giữ một mutex ứng dụng tại một thời điểm. `cond_wait` nhả khóa
khi chờ nên bên gửi có thể lấy khóa và báo sự kiện. Vùng khóa chỉ gồm kiểm tra
cờ, sao chép dữ liệu kích thước cố định và báo thay đổi. Không giữ khóa khi
gọi driver, I2C, socket, file, systemctl hoặc join. Như vậy không có vòng chờ
giữa khóa hàng đợi, khóa trạng thái và khóa driver. Mục tiêu là giữ mỗi khóa
ứng dụng dưới 1 ms mỗi lần. Em sẽ đo giá trị lớn nhất trên Pi từ lúc lấy được
khóa đến sát lúc nhả, loại thời gian ngủ trong `cond_wait` và ghi log sau khi nhả.

## 8. Tình huống lỗi và cách xử lý dự kiến

| Tình huống | Phương án |
|---|---|
| Sai mật khẩu hoặc không nhận được IP khi cấu hình | Quay lại AP, báo lỗi và giữ bản cấu hình từng hoạt động |
| Router tạm mất sóng | Thử lại mạng đã từng hoạt động, cho phép giữ nút để vào AP |
| Mất điện khi lưu Wi-Fi | Ghi file tạm cùng thư mục với quyền `0600`, gọi `fsync()` trên file, `rename()` nguyên tử rồi `fsync()` thư mục. Nếu ghi bản thử lỗi, giữ AP. Nếu lưu bản tốt lỗi, báo lỗi lưu và giữ kết nối hiện tại |
| File Wi-Fi hỏng khi boot | Dự kiến thêm dòng chú thích chứa phiên bản định dạng và SHA-256 của phần cấu hình trong cùng file. Kiểm tra cú pháp, phiên bản và checksum trước khi dùng. Bỏ bản lỗi, ưu tiên bản tốt gần nhất còn hợp lệ, nếu không có thì mở AP |
| HTTP sai dữ liệu hoặc gửi trùng cấu hình | Trả `400` hoặc `409` trước khi tác động đến driver hay cấu hình |
| Form đến từ phiên AP cũ | Hủy theo mục 7.1, không ghi file hoặc chuyển mạng |
| Không xác định được trạng thái unit | Áp dụng giới hạn thử lại ở mục 5.1. Chưa xác nhận chế độ cũ đã dừng thì không khởi động chế độ mới |
| Giữ nút khi đang điều khiển relay | Chặn lệnh mới, đợi lệnh đã nhận hoàn tất rồi chuyển mạng, giữ nguyên ngõ ra |
| Lệnh relay thất bại | Xóa cờ bận, giữ mask cũ và trả 503 |
| Gateway bị crash hoặc OOM kill | Khi mất tham chiếu cuối, VFS gọi `.release()` để dừng nháy, tắt LED và relay theo mục 4. Sau khi systemd khởi động lại gateway, `main` đọc `RELAY_GET_ALL` và kiểm tra mạng theo mục 5.1. Không tự bật lại tải |

## 9. Đối chiếu yêu cầu và kế hoạch kiểm thử

| ID | Yêu cầu | Mục thiết kế | Test case |
|---|---|---|---|
| P1-M1 | Nút dùng char driver, GPIO interrupt, giữ ≥5 giây | 3, 4.1, 5, 7 | TC-P1-01, TC-P1-02 |
| P1-M2 | LED dùng char driver, nháy 500 ms / ON / OFF | 3, 4.2 | TC-P1-03 |
| P1-M3 | Char driver bốn relay độc lập | 3, 4.3, 6 | TC-P1-04 |
| P1-M4 | Soft AP ↔ Station, điều khiển service | 2, 5, 7 | TC-P1-05, TC-P1-06 |
| P1-M5 | Web cấu hình Wi-Fi và bốn nút relay | 6 | TC-P1-05, TC-P1-07 |
| P1-M6 | Lưu Wi-Fi, tự kết nối sau reboot | 5, 8 | TC-P1-08 |
| P1-M7 | OLED hiển thị SSID và IP ở Station, SSID đang phát ở AP | 3, 5 | TC-P1-09, TC-P1-10 |
| P1-M8 | LED theo kết nối suốt vòng đời | 4.2, 5, 7 | TC-P1-03 |
| P1-M9 | systemd tự khởi động/restart | 2, 8 | TC-P1-11 |

Chạy đủ 11 ca trong `P1_TESTCASES_STUDENT.md` trên Pi 5. Với mỗi bước,
ghi mã ca, thời điểm UTC, thao tác, kết quả mong đợi, quan sát thực tế,
log và kết luận vào `docs/test_report.md`. Che mật khẩu bằng `***` và bỏ
body form khỏi log. Dùng `ktime_get_ns()` trong kernel và `CLOCK_MONOTONIC`
ở ứng dụng để đo khoảng thời gian. Lấy giờ UTC từ journal.

```bash
journalctl -b -k --utc -o short-iso-precise
journalctl -b -u 'smarthome-*.service' --utc -o short-iso-precise
systemctl show -p ActiveState -p SubState -p MainPID smarthome-gateway.service smarthome-softap@wlan0.service smarthome-station@wlan0.service
```

Đối chiếu trạng thái unit và PID trước/sau chuyển mạng hoặc restart với
thứ tự stop/start trong journal.
Đo GPIO22 trong ít nhất 10 chu kỳ. Ghi thời gian HIGH, LOW và khoảng cách
giữa hai cạnh lên liên tiếp, so với mục tiêu 250 ms, 250 ms và 500 ms.

**Các ca bổ sung đề xuất**

| Mã nội bộ | Thao tác | Kết quả mong đợi |
|---|---|---|
| TC-P1-04a | Dừng gateway. Dùng chương trình thử mở LED và relay, `dup()` mỗi fd, cho LED nháy và bật relay 2. Đóng lần lượt fd gốc rồi bản sao | Đóng fd gốc vẫn nháy và giữ relay ON. Đóng bản sao cuối thì relay OFF, cả ba kênh LED tắt và không nháy lại trong 2 giây quan sát |
| TC-P1-05a | Thử mạng mới có DHCP tạm tắt. Sau 10 giây ở trạng thái kết nối, giữ nút đủ 5 giây rồi bật lại DHCP | Gateway hủy lượt thử trước hạn 30 giây, dừng Station rồi phát lại AP. OLED giữ SSID AP dù có kết quả cũ đến muộn |
| TC-P1-05b | Tạm dừng `main` trước khi lấy hàng đợi, ngoài mutex. Gửi hai form, giữ nút đủ 5 giây rồi cho `main` chạy tiếp | Form đầu nhận 202, form sau nhận 409. Nút hủy form đầu và AP vẫn hoạt động |
| TC-P1-05c | Cho xác thực xong ở giây 25, giữ DHCP quá giây 30 | LED chưa được xanh lá. Gateway kết thúc lần thử ở hạn chung, không cộng thêm 30 giây |
| TC-P1-05d | Lần lượt mô phỏng lệnh start thiếu quyền, lệnh stop treo quá 3 giây và ba lần đọc trạng thái thất bại | Không lặp lệnh thiếu quyền. Thu hồi tiến trình treo, kiểm tra job còn lại. Sau hai lần thử lại vẫn lỗi thì báo lỗi, không chạy đồng thời AP và Station |
| TC-P1-05e | Đưa vào hàng đợi một form có ID hợp lệ nhưng số phiên AP cũ | Log có ID và lý do hủy. File Wi-Fi và các unit giữ nguyên, ô trống để nhận form mới |
| TC-P1-07a | Bật relay 2 trong lúc IP Station đổi | Sau khi cả hai cập nhật xong, bit 1 bật, ba bit khác giữ nguyên và OLED hiện IP mới |
| TC-P1-07b | Cho client gửi thiếu body POST rồi nhỏ giọt từng byte | Hết 3 giây đóng client, không gọi ioctl, client kế tiếp truy cập được |
| TC-P1-07c | Mô phỏng `ENTER_AP` ngay trước và ngay sau khi web đặt cờ bận. Lần thứ hai tạm giữ ioctl để quan sát thứ tự | Nếu `switch_pending` được đặt trước, trả 409 và không gọi ioctl. Nếu web nhận lệnh trước, mask được cập nhật theo kết quả ioctl trước khi dừng Station |
| TC-P1-08a | Dùng bản thử là cấu hình duy nhất, đổi một byte nhưng giữ nguyên checksum rồi reboot | Gateway ghi nhận lỗi kiểm tra, bỏ bản hỏng và vào AP |
| TC-P1-11a | Bật một relay, yêu cầu vào AP rồi làm tiến trình dừng bất thường trong lúc chuyển mạng | Relay giữ ON khi chỉ đổi mạng, về OFF khi fd cuối đóng. Sau restart, kiểm tra PID mới và đối chiếu mask với ngõ ra |

**Phần mở rộng dự kiến** nếu còn thời gian

- P1-N1 sẽ đặt thời hạn AP 5 phút và thử lại mạng tốt gần nhất nếu không có form đang xử lý.
- P1-N2 sẽ lưu thông tin đăng nhập riêng trong file quyền `0600`. Webserver
  kiểm tra `Authorization` theo HTTP Basic cho trang Station và `POST /relay`,
  trả 401 trước ioctl nếu thông tin sai hoặc thiếu. HTTP thuần không mã hóa thông tin này.
- P1-N3 sẽ hiển thị bốn bit relay trên OLED. P1-N4 sẽ ghi thời điểm, ID và
  trạng thái đích vào file lịch sử sau mỗi ioctl thành công.

## 10. Rủi ro em thấy khó nhất trong project này

Khó nhất là hủy kết nối Station đúng lúc người dùng yêu cầu vào AP
trên cùng `wlan0`. Em sẽ dùng TC-P1-05a để kiểm tra thứ tự dừng và khởi động
các service, đồng thời xác minh kết quả cũ không làm LED hoặc OLED báo sai.
