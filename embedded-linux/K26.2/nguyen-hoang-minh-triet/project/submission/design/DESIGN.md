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

Dự kiến bật `smarthome-gateway.service` cùng hệ thống, đặt `Restart=on-failure`
và cho phép khởi động khi chưa có mạng. Khi dừng, `main` sẽ đánh thức các luồng,
chờ chúng kết thúc bằng `pthread_join()` rồi đóng các thiết bị.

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

## 6. Thiết kế webserver

Em dự kiến dùng socket TCP cổng 8080, xử lý tuần tự từng kết nối HTTP.
Trang cấu hình có hai ô nhập và nút kết nối. Trang điều khiển có bốn nút ON/OFF.

| Route dự kiến | Xử lý |
|---|---|
| `GET /` | Trả trang phù hợp với chế độ mạng |
| `POST /wifi-config` | Chỉ nhận ở AP, kiểm tra form rồi gửi yêu cầu qua hàng đợi |
| `POST /relay` | Chỉ nhận khi Station đã kết nối, kiểm tra ID và trạng thái rồi gọi trực tiếp `RELAY_SET` |

Webserver sẽ cập nhật trạng thái relay sau khi ioctl thành công. Gửi lại
cùng lệnh ON hoặc OFF sẽ giữ nguyên trạng thái đích.

## 7. Đồng bộ hoá và race condition

| Tài nguyên | Cách bảo vệ dự kiến |
|---|---|
| Chế độ mạng, SSID, IP, trạng thái relay và cờ dừng | `state_mutex` bảo vệ dữ liệu. LED và OLED chờ `state_cond` rồi sao chép trạng thái trước khi xuất ra thiết bị |
| Hàng đợi từ nút và webserver | `queue_mutex` bảo vệ thao tác thêm/lấy và cờ đang xử lý cấu hình. `queue_cond` đánh thức `main` |
| Lần giữ nút, chế độ nháy và ngõ ra relay | Mỗi driver dùng khóa riêng để phối hợp xử lý ngắt dạng threaded IRQ, work và ioctl tương ứng |

Các luồng sẽ nhả khóa trước khi gọi ioctl, truyền I2C hoặc chờ service.
Nếu người dùng yêu cầu vào AP khi đang thử Station, `main` sẽ hủy lượt thử và
bỏ qua kết quả đến muộn của lượt đó.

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

Nếu còn thời gian, dự kiến bổ sung tự thoát AP, xác thực trang relay,
hiển thị trạng thái relay trên OLED và lưu lịch sử bật/tắt (P1-N1 đến P1-N4).

## 10. Rủi ro em thấy khó nhất trong project này

Việc chuyển Soft AP và Station trên cùng `wlan0` khi người dùng
giữ nút đúng lúc gateway đang kết nối. Em dự kiến thử riêng tình huống này
và kiểm tra thứ tự dừng, chạy các service qua journal trước khi ghép với giao diện web.
