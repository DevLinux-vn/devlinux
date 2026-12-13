# Đề xuất thiết kế — IoT Gateway SmartHome

**Học viên** Nguyen Hoang Minh Triet · **Ngày nộp** 13/12/2026 
**Phần cứng** Raspberry Pi 5

Xây dựng gateway có thể nhận cấu hình Wi-Fi từ điện thoại và điều khiển
bốn relay trong mạng nội bộ. Trọng tâm là ba character driver tự viết cho nút nhấn,
LED RGB và relay. Phần web sẽ dùng giao diện đơn giản để thao tác với thiết bị.

## 1. Kiến trúc tổng thể

Một tiến trình C gồm luồng chính và bốn luồng phụ. Chỉ luồng chính được
đổi chế độ Wi-Fi để tránh hai luồng cùng điều khiển `wlan0`.

```mermaid
flowchart TB
    B["Nút nhấn → btn_driver"] -->|read / poll| BTN
    C["Điện thoại"] <-->|HTTP| WEB
    subgraph APP["smarthome-gateway"]
        BTN["button_thread"] -->|ENTER_AP| Q["Hàng đợi"]
        WEB["sh_web_thread"] -->|WIFI_CONFIG| Q
        Q --> MAIN["main"]
        MAIN -->|Wi-Fi, SSID, IP| S["Trạng thái chung"]
        WEB <-->|Trạng thái mạng và relay| S
        S --> LED["led_thread"]
        S --> OLED["sh_oled_thread"]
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
   đánh thức và `pthread_join()` các luồng đã tạo. Sau đó mới đóng `listen_fd`,
   fd I2C và các fd driver đã mở. Các fd đặt close-on-exec để tiến trình con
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

GPIO5 dùng pull-up nội. LED RGB chung GND và bốn relay đều kích mức cao.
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

Driver sẽ nhận ngắt cạnh xuống khi nhấn và cạnh lên khi nhả, chống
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
trạng thái để ứng dụng có thể đọc lại mức logic đã đặt.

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
6. Chỉ khi `wpa_state=COMPLETED` và Station có IPv4 hợp lệ, gateway mới lưu
   mạng này làm cấu hình hoạt động gần nhất và hiển thị SSID cùng IP trên OLED.
   Nếu cấu hình mới thất bại sau tối đa 30 giây, gateway sẽ quay lại AP.

**Cách chờ kết nối và hủy lượt thử**

`main` sẽ điều phối theo từng bước, gửi lệnh `systemctl --no-block` và kiểm tra
trạng thái unit trước khi chuyển bước. Sau khi Station khởi động, `main` đặt
hạn 30 giây cho cấu hình mới. Khoảng mỗi giây, luồng này gọi
`wpa_cli -i wlan0 status` và kiểm tra IPv4 trên `wlan0`, loại IP còn sót của AP.
Mỗi lệnh có thời hạn riêng. Giữa các bước, `main` chờ `queue_cond` tối đa 250 ms.
Việc ghi file hoặc chờ lệnh có thể làm chậm một vòng xử lý. Luồng web vẫn có
thể trả lời các client còn kết nối trong lúc Station chờ xác thực hoặc DHCP.

Trước mỗi bước và trước khi công bố kết nối, `main` kiểm tra cờ `enter_ap`.
Nếu có yêu cầu, `main` hủy lượt thử, tăng số phiên mạng, dừng DHCP client
và Station rồi trở về bước 3 sau khi xác nhận đã dừng và gán IP AP.
Kết quả đến muộn của phiên cũ sẽ bị bỏ qua, kể cả khi báo kết nối thành công.

## 6. Thiết kế webserver

Dùng socket TCP cổng 8080, xử lý tuần tự từng kết nối HTTP.
Trang cấu hình có hai ô nhập và nút kết nối. Trang điều khiển có bốn nút ON/OFF.

| Route dự kiến | Xử lý |
|---|---|
| `GET /` | Trả trang phù hợp với chế độ mạng |
| `POST /wifi-config` | Chỉ nhận ở AP, kiểm tra form rồi gửi yêu cầu qua hàng đợi |
| `POST /relay` | Chỉ nhận khi Station đã kết nối, kiểm tra ID và trạng thái rồi gọi trực tiếp `RELAY_SET` |

Form Wi-Fi dùng `application/x-www-form-urlencoded` với hai trường `ssid` và
`password`. Webserver giữ chỗ cho cấu hình hợp lệ, gửi `202 Accepted` kèm trang
chờ hướng dẫn chuyển về Wi-Fi nhà, rồi mới đưa dữ liệu cho `main`. Nếu gửi lỗi,
webserver hủy chỗ giữ. Mã 202 chỉ xác nhận gateway đã tiếp nhận yêu cầu.

Mỗi lần `accept()`, luồng web xử lý một request rồi đóng `client_fd` dù thành công,
lỗi hay hết thời gian chờ. Luồng này dùng `poll()` có timeout để kiểm tra cờ dừng.
Các POST relay được xử lý tuần tự qua ioctl trực tiếp, không chiếm hàng đợi Wi-Fi.
Chỉ cập nhật trạng thái sau ioctl thành công. Gửi lại cùng lệnh ON/OFF sẽ giữ
nguyên trạng thái đích.

## 7. Đồng bộ hoá và race condition

| Tài nguyên | Cách bảo vệ dự kiến |
|---|---|
| Chế độ mạng, SSID, IP, trạng thái relay và cờ dừng | `state_mutex` bảo vệ dữ liệu. LED và OLED chờ `state_cond` rồi sao chép trạng thái trước khi xuất ra thiết bị |
| Hàng đợi từ nút và webserver | `queue_mutex` bảo vệ thao tác thêm/lấy và cờ đang xử lý cấu hình. `queue_cond` đánh thức `main` |
| Lần giữ nút, chế độ nháy và ngõ ra relay | Mỗi driver dùng khóa riêng để phối hợp xử lý ngắt dạng threaded IRQ, work và ioctl tương ứng |

**Giới hạn hàng đợi và dữ liệu truyền**

| Sự kiện | Dữ liệu dự kiến | Khi đã có yêu cầu |
|---|---|---|
| `ENTER_AP` | Một cờ `bool enter_ap` dành riêng cho nút | Gộp các lần nhấn trùng. Nút được ưu tiên và hủy cấu hình đang chờ |
| `WIFI_CONFIG` | Một ô gồm `uint64_t request_id`, `uint64_t request_generation`, `char ssid[33]`, `char password[65]` và `bool open` | Nếu ô đang được giữ, đã xếp hàng hoặc đang xử lý, trả HTTP 409 ngay |

Kiểm tra và giữ chỗ trong cùng một lần khóa `queue_mutex`. Khi có yêu cầu về AP,
luồng nút tăng `request_id` để vô hiệu hóa chỗ giữ cũ. Luồng web chỉ được chuyển
bản sao cấu hình nếu ID còn khớp. `main` kiểm tra lại phiên mạng và chế độ AP
trước khi dùng dữ liệu. Bên giữ bản sao xóa mật khẩu khi xử lý xong hoặc hủy.

**Đánh thức và kiểm tra điều kiện**

- Luồng nút đặt `enter_ap` hoặc luồng web đặt `queued` sau khi sao chép xong
  dữ liệu rồi đánh thức `main` qua `queue_cond`. Dưới `queue_mutex`, `main`
  chờ trong vòng `while (!closed && !enter_ap && !queued)`. Hết hạn thì quay
  lại kiểm tra mạng. Nếu nhiều sự kiện cùng đến, ưu tiên dừng, về AP rồi cấu hình.
- Khi mạng thay đổi, `main` ghi chế độ, SSID và IP cùng lúc. Khi relay đổi,
  web chỉ ghi các bit relay. Bên ghi tăng `version` và broadcast `state_cond`
  dưới `state_mutex`. LED và OLED đọc bản đầu tiên rồi chờ trong vòng
  `while (!stop && version == seen_version)`. Mỗi luồng giữ phiên bản riêng
  để phát hiện thay đổi trong lúc xuất dữ liệu và xử lý được đánh thức giả.
- Khi dừng, `main` đặt từng cờ và broadcast cả hai condition variable dưới
  khóa tương ứng. Các luồng không giữ đồng thời hai mutex và nhả khóa trước
  khi gọi ioctl, truyền I2C, ghi file hoặc chờ service.

## 8. Tình huống lỗi và cách xử lý dự kiến

| Tình huống | Phương án |
|---|---|
| Sai mật khẩu hoặc không nhận được IP khi cấu hình | Quay lại AP, báo lỗi và giữ bản cấu hình từng hoạt động |
| Router tạm mất sóng | Thử lại mạng đã từng hoạt động, cho phép giữ nút để vào AP |
| Mất điện khi lưu Wi-Fi | Ghi file tạm quyền `0600`, đồng bộ xuống đĩa rồi đổi tên nguyên tử và đồng bộ thư mục. Khi boot chỉ đọc file hợp lệ |
| HTTP sai dữ liệu hoặc gửi trùng cấu hình | Trả `400` hoặc `409` trước khi tác động đến driver hay cấu hình |
| Giữ nút khi relay đang bật | Giữ nguyên ngõ ra và chỉ chuyển chế độ mạng |
| Lệnh relay thất bại | Giữ bản sao trạng thái cũ và báo lỗi cho trình duyệt |
| Gateway bị dừng do lỗi | systemd sẽ khởi động lại tiến trình. Driver đưa LED và relay về OFF khi đóng descriptor cuối cùng |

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

Chạy đủ trong [danh sách kiểm thử](P1_TESTCASES_STUDENT.md) trên Pi 5.
Với mỗi ca, ghi thời điểm, thao tác, kết quả quan sát và log liên quan vào
`docs/test_report.md`. Dự kiến dùng `journalctl -b -k` để xem log driver và
`journalctl -b -u smarthome-gateway.service` để đối chiếu log ứng dụng với
trạng thái thực tế của nút, LED, relay và OLED.

Đo thời gian giữ nút bằng `ktime_get_ns()` trong kernel và tính timeout bằng
`CLOCK_MONOTONIC` trong ứng dụng. Khi xuất log, thêm `--utc -o short-iso-precise`
vào cả hai lệnh để đối chiếu thời điểm theo UTC. Không ghi mật khẩu vào log.

**Các ca bổ sung đề xuất**

| Mã nội bộ | Thao tác | Kết quả mong đợi |
|---|---|---|
| TC-P1-05a | Thử mạng mới có DHCP tạm tắt. Sau 10 giây ở trạng thái kết nối, giữ nút đủ 5 giây rồi bật lại DHCP | Gateway hủy lượt thử trước hạn 30 giây, dừng Station rồi phát lại AP. OLED giữ SSID AP dù có kết quả cũ đến muộn |
| TC-P1-05b | Gửi hai form khi yêu cầu đầu còn chờ, sau đó giữ nút | Form thứ hai trả 409 nếu còn truy cập được AP. Nút vẫn được tiếp nhận và cấu hình cũ không ghi đè lượt mới |
| TC-P1-11a | Bật một relay, yêu cầu vào AP rồi làm tiến trình dừng bất thường trong lúc chuyển mạng | Relay giữ ON khi chỉ đổi mạng, về OFF khi fd cuối đóng. Sau restart, kiểm tra PID mới và đối chiếu mask với ngõ ra |

**Phần mở rộng dự kiến** nếu còn thời gian

- P1-N1 sẽ đặt thời hạn AP 5 phút và thử lại mạng tốt gần nhất nếu không có form đang xử lý.
- P1-N2 sẽ lưu thông tin đăng nhập riêng trong file quyền `0600`. Webserver
  kiểm tra `Authorization` theo HTTP Basic cho trang Station và `POST /relay`,
  trả 401 trước ioctl nếu thông tin sai hoặc thiếu. HTTP thuần không mã hóa thông tin này.
- P1-N3 sẽ hiển thị bốn bit relay trên OLED. P1-N4 sẽ ghi thời điểm, ID và
  trạng thái đích vào file lịch sử sau mỗi ioctl thành công.
  
## 10. Rủi ro em thấy khó nhất trong project này

Việc chuyển Soft AP và Station trên cùng `wlan0` khi người dùng
giữ nút đúng lúc gateway đang kết nối. Em dự kiến thử riêng tình huống này
và kiểm tra thứ tự dừng, chạy các service qua journal trước khi ghép với giao diện web.
