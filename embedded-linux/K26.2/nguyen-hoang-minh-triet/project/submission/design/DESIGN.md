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
        BTN["button_thread"] -->|ENTER_AP| Q["Cờ yêu cầu AP và một ô cấu hình"]
        WEB["sh_web_thread"] -->|WIFI_CONFIG| Q
        Q -->|queue_cond| MAIN["main"]
        MAIN -->|Wi-Fi, SSID, IP| S["Trạng thái chung"]
        WEB <-->|Trạng thái mạng và relay| S
        S -->|state_cond| LED["led_thread"]
        S -->|state_cond| OLED["sh_oled_thread"]
    end
    MAIN -->|systemd| NET["Soft AP hoặc Station"]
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

Dự kiến bật `smarthome-gateway.service` cùng hệ thống với `Restart=on-failure`.
Gateway có thể khởi động khi chưa có Wi-Fi.

1. `main` khởi tạo khóa và hàng đợi, mở lần lượt ba device nút, LED, relay
   và đọc `RELAY_GET_ALL` để lấy trạng thái ban đầu. Sau đó mở `/dev/i2c-1`
   và tạo socket lắng nghe `listen_fd` trên cổng 8080.
2. Khi đủ tài nguyên, `main` gọi `pthread_create()` lần lượt cho `button_thread`,
   `led_thread`, `sh_oled_thread` và `sh_web_thread`, rồi bắt đầu chọn chế độ mạng.
3. Khi nhận SIGTERM hoặc gặp lỗi khởi tạo, `main` đóng hàng đợi, đặt cờ dừng,
   đánh thức và `pthread_join()` các luồng đã tạo. Sau đó đóng các fd đã mở
   theo thứ tự ngược lại, từ `listen_fd` đến I2C, relay, LED và nút.
   Các fd đặt close-on-exec để tiến trình con
   không giữ thiết bị sau khi gateway thoát.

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

Dùng GPIO descriptor để lấy chân từ Device Tree. Mỗi thiết bị cho
phép một lần mở đồng thời. LED và relay sẽ được đặt OFF khi khởi tạo và khi
đóng descriptor cuối cùng.

| Thiết bị dự kiến | `open()` | `read()` / `poll()` | `write()` | `ioctl()` |
|---|---|---|---|---|
| `/dev/smarthome-btn` | Chỉ đọc | Chờ và nhận sự kiện giữ nút | Không dùng | Không dùng |
| `/dev/smarthome-led` | Đọc/ghi | Không dùng | Không dùng | `LED_SET`, `LED_GET` |
| `/dev/smarthome-relay` | Đọc/ghi | Không dùng | Không dùng | `RELAY_SET`, `RELAY_GET_ALL` |

### 4.1. Nút Smart Config

Driver sẽ nhận ngắt cạnh xuống khi nhấn và cạnh lên khi nhả. Em dự kiến chống
dội 30 ms, lưu thời điểm cạnh nhấn ổn định theo đồng hồ monotonic và hẹn
`delayed_work` tại mốc 5 giây. Nếu nút vẫn được giữ, driver phát một sự kiện
`BTN_LONG_PRESS` ngay khi đủ ngưỡng. Nhả sớm sẽ hủy lần đo. Nếu work chạy
muộn, nhánh nhả sẽ đối chiếu thời gian và cờ đã phát để tránh mất hoặc lặp sự kiện.

### 4.2. LED RGB

`led_thread` sẽ gửi màu và chế độ qua ioctl. Driver phụ trách nhịp nháy để
ứng dụng không phải liên tục ghi GPIO.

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
2. Khi người dùng giữ nút đủ 5 giây, `main` sẽ dừng `udhcpc` và `wpa_supplicant`,
   chờ chúng dừng hẳn rồi gán `192.168.4.1/24` cho `wlan0`.
3. `hostapd` sẽ phát mạng `Pi5_Smarthome` và `dnsmasq` cấp IP cho điện thoại.
   OLED hiển thị SSID của AP khi mạng sẵn sàng.
4. Người dùng mở `http://192.168.4.1:8080/` rồi nhập SSID và mật khẩu Wi-Fi nhà.
   Webserver gửi phản hồi trước khi chuyển yêu cầu cho `main`.
5. `main` sẽ lưu cấu hình thử, dừng `dnsmasq` và `hostapd`, bỏ IP AP rồi
   khởi động `wpa_supplicant` và `udhcpc`.
6. Khi Station kết nối thành công theo mục 5.1, gateway sẽ lưu bản cấu hình
   hoạt động gần nhất, bật LED xanh lá và hiển thị SSID cùng IPv4 trên OLED.

### 5.1. Điều kiện kết nối và thời hạn chờ

`main` gửi `systemctl --no-block`, sau đó kiểm tra trạng thái thực của unit.
Mỗi bước dừng hoặc khởi động service có hạn riêng 30 giây. Nếu chưa xác nhận
chế độ cũ đã dừng, gateway báo lỗi và không bật chế độ còn lại.

| Mốc thời gian | Việc `main` dự kiến thực hiện |
|---|---|
| Khi Station chuyển sang `active` | Đặt một hạn chung bằng `CLOCK_MONOTONIC` hiện tại cộng 30 giây cho cả xác thực và DHCP của cấu hình mới |
| Mỗi lần có sự kiện hoặc sau tối đa 250 ms chờ `queue_cond` | Xử lý dừng/hủy trước, kiểm tra hạn của bước hiện tại và xem đã đến lúc kiểm tra mạng chưa |
| Khoảng mỗi 1 giây | Nếu đang chờ Station, gọi `check_station_status()`. Nếu đang mở AP, kiểm tra hostapd báo `ENABLED`, IP AP và dnsmasq. Nếu đang online, kiểm tra mất liên kết hoặc thay đổi IP |
| Hết hạn thử cấu hình mới | Nếu chưa đủ cả hai điều kiện, dừng Station, quay lại AP và báo lỗi xác thực hoặc DHCP theo thông tin thu được |

`check_station_status()` sẽ đọc `wpa_cli -i wlan0 status` và dùng `getifaddrs()`
kiểm tra địa chỉ IPv4 trên `wlan0`. Cần đồng thời có `wpa_state=COMPLETED`
và địa chỉ unicast do DHCP cấp trong lượt Station hiện tại. Trước khi xin IP,
gateway dọn địa chỉ cũ. Loại `0.0.0.0`, loopback, link-local `169.254.0.0/16`
và IP AP `192.168.4.1`. Một địa chỉ khác trong `192.168.4.0/24` vẫn hợp lệ
nếu router nhà vừa cấp nó. Nếu xác thực xong ở giây 25, DHCP chỉ còn 5 giây.

### 5.2. Hủy kết nối khi giữ nút

Sự kiện `ENTER_AP` đánh thức `main` ngay cả khi chưa tới kỳ kiểm tra mạng.
`main` kiểm tra yêu cầu hủy trước mỗi bước và sau khi nhận kết quả lệnh,
trước khi lưu cấu hình tốt hoặc công bố kết nối. Khi hủy, `main` tăng số phiên
mạng, bỏ kết quả của phiên cũ và thực hiện lại bước 2–3. Nếu AP đã sẵn sàng,
gateway chỉ hủy form đang chờ. Thời gian chờ 250 ms không bao gồm thời gian
chạy lệnh hay ghi file. Webserver vẫn xử lý các kết nối TCP còn hoạt động.

## 6. Thiết kế webserver

Em dự kiến dùng socket TCP cổng 8080, xử lý tuần tự từng kết nối HTTP.
Trang cấu hình có hai ô nhập và nút kết nối. Trang điều khiển có bốn nút ON/OFF.

| Route dự kiến | Xử lý |
|---|---|
| `GET /` | Trả trang phù hợp với chế độ mạng |
| `POST /wifi-config` | Chỉ nhận ở AP, kiểm tra form rồi gửi yêu cầu qua hàng đợi |
| `POST /relay` | Chỉ nhận khi Station đã kết nối, kiểm tra ID và trạng thái rồi gọi trực tiếp `RELAY_SET` |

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
nhận form. Gửi xong,
nếu `request_id` còn khớp thì sao chép dữ liệu vào ô, đặt `queued` và báo
`queue_cond`. Nếu gửi lỗi, chỉ giải phóng chỗ mang đúng ID đó.

`main` xử lý theo thứ tự **dừng → ENTER_AP → WIFI_CONFIG**.

1. Khi đóng hàng đợi, từ chối yêu cầu mới và xóa dữ liệu chờ.
2. Nếu có yêu cầu về AP, luồng nút đặt `enter_ap`, tăng `request_id`, hủy ô
   cấu hình cũ và báo `queue_cond`. Dù web vừa gửi xong 202, ID cũ cũng
   không thể đưa cấu hình trở lại. Chặn form mới cho tới khi xử lý xong nút.
3. Chỉ khi không có hai điều kiện trên, `main` mới lấy bản sao cấu hình,
   nhả khóa và kiểm tra AP còn sẵn sàng, `request_generation` còn khớp phiên
   mạng. Ô vẫn bận đến khi hoàn tất hoặc hủy. Xóa mật khẩu sau khi dùng.

### 7.2. Đánh thức và đọc trạng thái nhất quán

`main` cập nhật cùng lúc chế độ, SSID, IP và lỗi mạng. Luồng web chỉ cập nhật
`relay_mask`. Mỗi bên ghi xong các trường của mình sẽ tăng `state.version`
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

`main` cũng kiểm tra `while (!closed && !enter_ap && !queued)` dưới
`queue_mutex`. Mỗi vòng điều phối dùng hạn `CLOCK_MONOTONIC` hiện tại cộng 250 ms cho
`pthread_cond_timedwait()`. Thức giả không đặt lại hạn. Khi hết hạn, kiểm tra
lại các cờ trước khi chạy bước mạng đến kỳ theo mục 5.1.

### 7.3. Cập nhật relay và tránh deadlock

Sau khi khởi tạo, chỉ luồng web ghi relay. Ví dụ khi bật relay 2 trong lúc
`main` cập nhật IP, hai bên sẽ thực hiện như sau.

1. Web kiểm tra Station và cờ dừng dưới `state_mutex` rồi nhả khóa. Nếu đã
   chuyển chế độ, trả 409. Lệnh hợp lệ được phép hoàn tất nếu mạng đổi sau đó.
2. Web gọi `RELAY_SET(2, 1)`. Mutex trong driver bảo vệ cả GPIO và mask ở
   mục 4.3. Trong lúc này `main` có thể đọc mask cũ đã công bố và chỉ sửa IP.
3. Khi ioctl thành công, web lấy lại `state_mutex`, đặt bit 1 trên mask
   hiện tại, tăng phiên bản rồi broadcast. IP mới được giữ nguyên. Nếu ioctl
   lỗi, trả 503 và giữ mask cũ. Không bên nào ghi đè toàn bộ trạng thái từ
   bản sao cũ. Gửi lại lệnh đặt ON không đảo ngõ ra.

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
| Mất điện khi lưu Wi-Fi | Ghi file tạm cùng thư mục với quyền `0600`, gọi `fsync()` trên file, `rename()` nguyên tử rồi `fsync()` thư mục. Nếu ghi lỗi, giữ AP và báo lỗi lưu |
| File Wi-Fi hỏng khi boot | Dự kiến thêm dòng chú thích chứa phiên bản định dạng và SHA-256 của phần cấu hình trong cùng file. Kiểm tra cú pháp, phiên bản và checksum trước khi dùng. Bỏ bản lỗi, ưu tiên bản tốt gần nhất còn hợp lệ, nếu không có thì mở AP |
| HTTP sai dữ liệu hoặc gửi trùng cấu hình | Trả `400` hoặc `409` trước khi tác động đến driver hay cấu hình |
| Giữ nút khi relay đang bật | Giữ nguyên ngõ ra và chỉ chuyển chế độ mạng |
| Lệnh relay thất bại | Giữ bản sao trạng thái cũ và báo lỗi cho trình duyệt |
| Tiến trình bị crash hoặc bị OOM kill khi đang kết nối Station | Khi fd cuối đóng, driver đưa LED và relay về OFF. Sau khi systemd restart, `main` đọc `RELAY_GET_ALL`, kiểm tra lại service và kết nối. LED chỉ xanh lá khi đạt mục 5.1. Không tự bật lại tải từ bản lưu trước lỗi |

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
| TC-P1-05a | Thử mạng mới có DHCP tạm tắt. Sau 10 giây ở trạng thái kết nối, giữ nút đủ 5 giây rồi bật lại DHCP | Gateway hủy lượt thử trước hạn 30 giây, dừng Station rồi phát lại AP. OLED giữ SSID AP dù có kết quả cũ đến muộn |
| TC-P1-05b | Gửi hai form khi yêu cầu đầu còn chờ, sau đó giữ nút | Form thứ hai trả 409 nếu còn truy cập được AP. Nút vẫn được tiếp nhận và cấu hình cũ không ghi đè lượt mới |
| TC-P1-05c | Cho xác thực xong ở giây 25, giữ DHCP quá giây 30 | LED chưa được xanh lá. Gateway kết thúc lần thử ở hạn chung, không cộng thêm 30 giây |
| TC-P1-07a | Bật relay 2 trong lúc IP Station đổi | Sau khi cả hai cập nhật xong, bit 1 bật, ba bit khác giữ nguyên và OLED hiện IP mới |
| TC-P1-07b | Cho client gửi thiếu body POST rồi nhỏ giọt từng byte | Hết 3 giây đóng client, không gọi ioctl, client kế tiếp truy cập được |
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

