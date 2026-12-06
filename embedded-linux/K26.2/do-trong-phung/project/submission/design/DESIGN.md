# DESIGN.md — Project 1: IoT Gateway SmartHome

**Học viên:** Đỗ Trọng Phụng | **Ngày nộp:** 06/12/2026

> Bản tối ưu theo Design Gate Review (82/100 → PASS) và các vòng review tiếp theo. Giữ nguyên toàn bộ nội dung đã được đánh giá tốt; bổ sung: parent-child relationship, lý do chọn shared memory, deadlock analysis, TOCTOU scenario, pseudocode chi tiết cho `switch_to_softap_with_deadline()` / `switch_to_station_with_deadline()`, CRC32 boot check, signal handling response time, poll array, display_fault → LED SOS, join shutdown chi tiết, GPIO 40-pin mapping, HTTP recv buffer hội tụ, heartbeat examples, Testing Strategy.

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
       |              |              |       relay_fd_mutex
       |              |              |             |
       +--------------+              |       /dev/gw_relay
              |                      |             |
           wlan0              state_mutex     4 GPIO outputs
              |                      |
        Wi-Fi network             state_cond
Luồng dữ liệu giữa các thread:

text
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
1.2. Mô tả kiến trúc
gateway_app là một tiến trình C duy nhất, được systemd khởi chạy khi Raspberry Pi boot.

Chương trình gồm 1 main thread và tối đa 5 worker thread.

Parent-child relationship: Main thread tạo tất cả worker qua pthread_create(). Worker không spawn thêm thread con; mọi thao tác nặng đều làm trong thread hiện có. Các tiến trình hệ thống (hostapd, dnsmasq, wpa_supplicant, dhclient) được wifi_manager_thread spawn qua fork() + execvp() và reap bằng waitpid(); đây là các process con của gateway_app, không phải thread.

Main thread đóng vai trò supervisor: khởi tạo tài nguyên, tạo worker, giám sát hoạt động, tiếp nhận yêu cầu shutdown, join worker và giải phóng tài nguyên.

Các worker chia sẻ dữ liệu thông qua cấu trúc SystemState.

state_mutex bảo vệ toàn bộ dữ liệu dùng chung trong SystemState.

state_cond thông báo khi có yêu cầu chuyển đổi Wi-Fi từ button hoặc webserver.

relay_fd_mutex tuần tự hóa các thao tác ioctl trên file descriptor relay dùng chung.

Không giữ đồng thời state_mutex và relay_fd_mutex. Hai mutex được sử dụng trong hai critical section riêng biệt để tránh circular wait và deadlock.

wifi_manager_thread là thread duy nhất được phép thực hiện các lệnh hệ thống liên quan đến Wi-Fi.

Webserver chỉ tiếp nhận request và gửi yêu cầu cho Wi-Fi manager, không trực tiếp thực hiện quá trình kết nối Wi-Fi.

LED và màn hình chỉ đọc trạng thái hệ thống, không tự ý thay đổi trạng thái Wi-Fi.

Các driver nút nhấn, LED và relay được truy cập thông qua character device trong /dev.

Màn hình ST7789 sử dụng SPI0 thông qua /dev/spidev0.0.

Main thread là chủ sở hữu các tài nguyên dùng chung như file descriptor, GPIO line handle và display buffer. Worker chỉ mượn tài nguyên trong thời gian hoạt động, không tự ý đóng hoặc giải phóng chúng.

Khi đọc trạng thái để tạo HTTP response hoặc render TFT, thread lấy snapshot dưới state_mutex, sau đó nhả mutex trước khi xử lý dữ liệu hoặc thực hiện I/O. Dữ liệu sử dụng là bản sao nhất quán tại thời điểm đọc. Snapshot được lấy qua hàm dùng chung system_take_snapshot() (mục 7.2) để tránh copy thiếu/sai trường.

Nguyên tắc thiết kế:

Mỗi thread đảm nhiệm một nhóm chức năng riêng biệt.

Không giữ mutex trong lúc thực hiện I/O có thể block.

Không giữ đồng thời state_mutex và relay_fd_mutex.

Chỉ Wi-Fi manager được quyền chuyển đổi chế độ Wi-Fi.

Chỉ cập nhật trạng thái phần mềm sau khi thao tác phần cứng thành công.

Các thao tác I/O và chuyển đổi Wi-Fi phải có timeout.

Main thread chịu trách nhiệm quản lý vòng đời worker và tài nguyên.

Khi shutdown, các worker phải kết thúc trước khi main giải phóng tài nguyên.

Lý do chọn shared memory + mutex thay vì IPC (pipe/socket/message queue):

Single process: Toàn bộ thread sống trong cùng address space; SystemState là shared memory tự nhiên, không cần shm_open()/mmap().

Không marshalling: Nếu dùng pipe/queue, mỗi lần gửi phải encode toàn bộ SystemState (hoặc diff) rồi decode bên nhận → overhead CPU + copy không cần thiết. Shared memory cho phép đọc trực tiếp trường cần dùng.

Nhất quán dữ liệu: state_mutex bảo vệ toàn bộ struct, nên nhiều trường liên quan (wifi_state, ssid, ip) luôn được đọc/ghi cùng một critical section → snapshot nhất quán. Với pipe, mỗi message là một phần của state → dễ lệch giữa các phần.

Đơn giản hoá vòng đời: Không cần quản lý message queue FD, không cần đóng/mở queue khi shutdown. Worker chỉ cần đọc/ghi struct dưới mutex.

Broadcast dễ dàng: state_cond + pthread_cond_broadcast() đánh thức tất cả worker đang chờ (LED, display, webserver cùng chờ wifi_state thay đổi) chỉ với một lời gọi.

Đánh đổi: Phải tự quản lý mutex/cond, dễ race nếu không kỷ luật → đã có quy tắc đồng bộ mục 7.2 và watchdog mục 7.5 giám sát.

Deadlock analysis:

Hai mutex trong hệ thống: state_mutex và relay_fd_mutex.

Quy tắc bất biến: không giữ đồng thời cả hai. Webserver thực hiện ioctl relay trong critical section của relay_fd_mutex, unlock, rồi mới khóa state_mutex để update state (mục 6.5). Không có thread nào giữ state_mutex rồi xin relay_fd_mutex.

Không có circular wait → không deadlock.

pthread_cond_wait() tự nhả state_mutex khi chờ → không giữ mutex xuyên suốt I/O.

Watchdog (mục 7.5) phát hiện worker stale và shutdown có kiểm soát; nếu worker kẹt trong syscall, TimeoutStopSec=15 của systemd là backstop cuối cùng.

1.3. Cấu trúc dữ liệu dùng chung
c
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

typedef enum {
    WIFI_DISCONNECTED,
    WIFI_CONNECTING,
    WIFI_CONNECTED,
    WIFI_SOFT_AP
} wifi_state_t;

typedef enum {
    WIFI_FSM_BOOT,
    WIFI_FSM_IDLE,
    WIFI_FSM_SOFTAP_PENDING,
    WIFI_FSM_SOFTAP_ACTIVE,
    WIFI_FSM_STATION_PENDING,
    WIFI_FSM_STATION_CONNECTING,
    WIFI_FSM_STATION_ACTIVE
} wifi_fsm_state_t;

typedef struct {
    char ssid[33];
    char password[65];
} wifi_request_t;

enum {
    BTN_THREAD_INDEX = 0,
    WIFI_MANAGER_INDEX,
    LED_THREAD_INDEX,
    DISPLAY_THREAD_INDEX,
    WEBSERVER_THREAD_INDEX,
    WORKER_COUNT
};

typedef struct {
    wifi_state_t wifi_state;
    wifi_fsm_state_t wifi_fsm;

    char ssid[33];
    char ip[16];
    char ap_ssid[33];

    int relay_state[4];

    wifi_request_t request_wifi;
    bool wifi_config_pending;
    bool softap_requested;

    bool display_fault;
    bool display_enabled;
    bool running;

    struct timespec last_progress[WORKER_COUNT];

} system_state_t;
Ý nghĩa các trường:

Trường	Chức năng
wifi_state	Trạng thái Wi-Fi hiện tại (dùng cho LED/display)
wifi_fsm	Trạng thái state machine nội bộ của Wi-Fi manager
ssid	SSID Wi-Fi Station
ip	Địa chỉ IPv4 hiện tại
ap_ssid	SSID của Soft AP
relay_state[4]	Trạng thái ON/OFF của 4 relay
request_wifi	Cấu hình Wi-Fi mới nhận từ webserver
wifi_config_pending	Đánh dấu có yêu cầu cấu hình Wi-Fi mới
softap_requested	Đánh dấu yêu cầu chuyển sang Soft AP
display_fault	TFT lỗi runtime; display thread ngừng render nhưng vẫn heartbeat
display_enabled	TFT khởi tạo thành công; nếu false thì không tạo display_thread
running	Điều khiển vòng đời các worker
last_progress[5]	Timestamp theo dõi tiến triển của từng worker
Mọi thao tác đọc/ghi các trường trong SystemState đều phải thực hiện khi đang giữ state_mutex.

running sử dụng kiểu bool thông thường. Signal handler chỉ đặt biến volatile sig_atomic_t stop_requested; main thread sẽ xử lý yêu cầu shutdown và cập nhật running dưới mutex.

Các buffer chứa password phải được xóa sau khi xử lý xong. Không ghi SSID/password vào syslog hoặc HTTP response.

2. Danh sách Process/Thread
Tên	Loại	Vai trò	Tạo lúc nào	Kết thúc lúc nào	Giao tiếp với ai — qua kênh gì
gateway_app	Process	Khởi tạo tài nguyên, tạo và quản lý worker	systemd start	Sau khi toàn bộ worker join và cleanup	Các worker qua SystemState, mutex và condition variable
btn_thread	Thread	Đọc event GPIO, xác định nhấn giữ ≥5 giây	Sau khi mở btn_fd	Khi running=false	wifi_manager_thread qua softap_requested và state_cond
wifi_manager_thread	Thread	Quản lý Station/Soft AP, lưu cấu hình Wi-Fi	Sau khi khởi tạo tài nguyên	Sau khi dừng các tiến trình Wi-Fi con	Các thread qua SystemState, state_mutex, state_cond; fork+execvp các tiến trình Wi-Fi con
led_thread	Thread	Điều khiển LED theo trạng thái Wi-Fi	Sau khi mở led_fd	Khi running=false	Đọc wifi_state qua state_mutex, điều khiển /dev/gw_led
display_thread	Thread	Hiển thị SSID/IP trên TFT	Sau khi SPI và GPIO sẵn sàng	Khi running=false	Đọc snapshot SystemState, ghi dữ liệu qua SPI0
webserver_thread	Thread	Nhận HTTP request, cấu hình Wi-Fi và điều khiển relay	Sau khi socket listen thành công	Khi running=false	Wi-Fi manager qua state_cond; relay driver qua ioctl
2.1. Dữ liệu dùng chung giữa các thread
Thread	Dữ liệu đọc	Dữ liệu ghi
btn_thread	running	softap_requested
wifi_manager_thread	softap_requested, wifi_config_pending, request_wifi, running, wifi_fsm	wifi_state, wifi_fsm, ssid, ip, ap_ssid
led_thread	wifi_state, display_fault, running	last_progress
display_thread	wifi_state, ssid, ip, ap_ssid, relay_state, running	last_progress, display_fault
webserver_thread	wifi_state, wifi_fsm, relay_state, running	request_wifi, wifi_config_pending, relay_state sau ioctl thành công
2.2. Khởi tạo tài nguyên
Main thread thực hiện theo thứ tự:

Cài đặt signal handling cho SIGTERM và SIGINT.

Khởi tạo state_mutex, state_cond, relay_fd_mutex.

Khởi tạo SystemState, đặt running = true, display_enabled = false và display_buffer = NULL.

Khởi tạo timestamp ban đầu cho last_progress[] bằng CLOCK_MONOTONIC.

Đọc và kiểm tra file cấu hình Wi-Fi.

Mở /dev/gw_btn.

Mở /dev/gw_led.

Mở /dev/gw_relay.

Khởi tạo GPIO DC/RESET cho TFT bằng libgpiod.

Mở /dev/spidev0.0, cấu hình SPI mode, clock và bits-per-word.

Reset TFT và thực hiện chuỗi khởi tạo ST7789.

Chỉ khi SPI và GPIO khởi tạo thành công mới cấp phát display_buffer và đặt display_enabled = true.

Tạo TCP socket, bind và listen port 8080.

Tạo các worker thread theo thứ tự: btn_thread, wifi_manager_thread, led_thread, webserver_thread.

Nếu display_enabled = true, tạo thêm display_thread.

Timeline bootstrap TFT:

text
Main thread
    |
Open GPIO chip
    |
Request GPIO DC/RESET
    |
Open /dev/spidev0.0
    |
Configure SPI
    |
Reset ST7789
    |
Initialize display controller
    |
Allocate display_buffer
    |
display_enabled = true
    |
Create display_thread
Timeline Soft AP → Station (nối tiếp các bước):

text
wifi_manager_thread (sau khi nhận POST /wifi-config)
    |
[1] set_wifi_state(WIFI_CONNECTING, WIFI_FSM_STATION_PENDING)
    |       (heartbeat)
    |
[2] fork+execvp(systemctl stop hostapd); waitpid(timeout 2s)
    |
[3] fork+execvp(systemctl stop dnsmasq); waitpid(timeout 2s)
    |
[4] save_wifi_config(&req)  (atomic rename, fsync)
    |
[5] set_wifi_state(WIFI_CONNECTING, WIFI_FSM_STATION_CONNECTING)
    |       (heartbeat)
    |
[6] fork+execvp(systemctl start wpa_supplicant@wlan0)
    |
[7] fork+execvp(dhclient -1 wlan0) hoặc tương đương
    |
[8] poll loop (mỗi 1s) đến deadline 20s:
    |       wpa_cli status | grep wpa_state=COMPLETED
    |       ip -4 addr show wlan0 | grep inet
    |       (heartbeat sau mỗi vòng)
    |
[9] Nếu OK: set WIFI_CONNECTED + WIFI_FSM_STATION_ACTIVE
    |       update ssid/ip thực tế dưới mutex
    |
[10] Nếu timeout/lỗi:
        set WIFI_DISCONNECTED + WIFI_FSM_SOFTAP_PENDING
        cleanup station services
        switch_to_softap_with_deadline()
2.3. Quản lý file descriptor
File descriptor	Người mở	Thread sử dụng	Thời điểm đóng
btn_fd	Main	btn_thread	Sau khi join
led_fd	Main	led_thread	Sau khi join
relay_fd	Main	webserver_thread	Sau khi join webserver
spi_fd	Main	display_thread nếu display_enabled; nếu không thì chỉ main quản lý	Sau khi join display_thread nếu đã tạo, hoặc trong cleanup main nếu không tạo
listen_fd	Main	webserver_thread	Sau khi join webserver
Các FD chỉ được mở một lần lúc startup. Worker không tự ý mở hoặc đóng FD dùng chung. Main chỉ đóng FD sau khi các worker sử dụng FD đó đã kết thúc.

Quyền sở hữu và vòng đời tài nguyên:

Main thread là chủ sở hữu duy nhất của các file descriptor và tài nguyên được khởi tạo trong bootstrap.

btn_fd: main mở, btn_thread sử dụng, main đóng sau khi join btn_thread.

led_fd: main mở, led_thread sử dụng, main đóng sau khi join led_thread.

relay_fd: main mở, webserver_thread sử dụng, main đóng sau khi join webserver_thread.

spi_fd: main mở và cấu hình, display_thread chỉ mượn để truyền dữ liệu. Main đóng sau khi join display_thread.

listen_fd: main mở, webserver_thread sử dụng, main đóng sau khi join webserver_thread.

GPIO chip handle và GPIO line handle của TFT do main khởi tạo và quản lý vòng đời. display_thread chỉ mượn các handle này trong thời gian hoạt động.

display_buffer do main cấp phát và sở hữu. display_thread chỉ sử dụng buffer, không tự ý free().

Nếu TFT không khởi tạo được, main tự giải phóng các tài nguyên SPI/GPIO đã mở một phần. Nếu TFT gặp lỗi trong runtime, main vẫn giữ tài nguyên cho đến khi display_thread kết thúc và được join.

Không worker nào được tự ý đóng FD, release GPIO line handle hoặc giải phóng buffer do main sở hữu.

Cleanup khi worker crash / watchdog:

Nếu một worker bị crash (ví dụ segfault do lỗi driver) hoặc bị watchdog đánh dấu stale, main vẫn thực hiện shutdown có kiểm soát: đặt running = false, broadcast state_cond, join các worker còn lại, sau đó đóng FD và release GPIO handle.

Mục đích: tránh file descriptor leak và GPIO line handle leak — nếu không đóng, kernel giữ FD/handle đến khi process exit, và lần restart kế tiếp có thể không mở lại được (đặc biệt GPIO character device yêu cầu line không bị giữ bởi process khác).

Với các tiến trình Wi-Fi con (hostapd, dnsmasq, wpa_supplicant, dhclient), nếu wifi_manager_thread chết trước khi reap, main (sau khi join) thực hiện kill(SIGTERM) + waitpid() cưỡng bức để tránh zombie.

TimeoutStopSec=15 của systemd là backstop cuối cùng nếu main không thể thoát.

3. Resource Mapping — GPIO / I2C
Thiết kế sử dụng Raspberry Pi 3B, đánh số GPIO theo BCM và ghi kèm số chân vật lý trên đầu nối 40-pin.

Lưu ý về phần cứng hiển thị: Template có dòng OLED SSD1306/I2C làm ví dụ. Phần cứng được lựa chọn trong thiết kế này là TFT ST7789 2.8 inch, độ phân giải 240×320, giao tiếp SPI0; không sử dụng OLED SSD1306/I2C.

Lý do chọn TFT thay OLED (giải trình khi mentor hỏi):

Khả năng đọc khi cấu hình: Trong Soft AP, người dùng cần đọc SSID AP và địa chỉ 192.168.4.1:8080 trên màn hình. TFT 2.8" sáng hơn và diện tích hiển thị lớn hơn nhiều so với OLED 128×64.

Hiển thị đồng thời nhiều trường: TFT 240×320 đủ chỗ cho tiêu đề + SSID + IP ở font 12/16px; OLED 128×64 gần như chỉ đủ 2 dòng text.

Tận dụng SPI0 sẵn có: Raspberry Pi 3B có SPI0 ổn định, tốc độ đủ nhanh (8MHz khởi đầu) cho RGB565; tránh phụ thuộc bus I2C dùng chung.

Không mất tính năng relay/button: Các GPIO còn lại vẫn dư cho 4 relay, button và LED.

Sơ đồ chân vật lý 40-pin (các chân được dùng):

text
Physical pin layout (Raspberry Pi 3B, 40-pin header)

      3V3  (1) (2)  5V
    GPIO2  (3) (4)  5V
    GPIO3  (5) (6)  GND
    GPIO4  (7) (8)  GPIO14
      GND  (9) (10) GPIO15
   GPIO17 (11) (12) GPIO18      <-- Button (GPIO17, pin 11)
   GPIO27 (13) (14) GND         <-- LED    (GPIO27, pin 13)
   GPIO22 (15) (16) GPIO23
      3V3 (17) (18) GPIO24      <-- TFT RESET (GPIO24, pin 18)
   GPIO10 (19) (20) GND         <-- TFT MOSI  (GPIO10, pin 19)
   GPIO9  (21) (22) GPIO25      <-- TFT DC    (GPIO25, pin 22)
   GPIO11 (23) (24) GPIO8       <-- TFT SCLK  (GPIO11, pin 23)
      GND (25) (26) GPIO7       <-- TFT CS    (GPIO8,  pin 24)
    GPIO0 (27) (28) GPIO1
    GPIO5 (29) (30) GND         <-- Relay 1   (GPIO5,  pin 29)
    GPIO6 (31) (32) GPIO12      <-- Relay 2 (31), BLK optional (GPIO12, pin 32)
   GPIO13 (33) (34) GND         <-- Relay 3   (GPIO13, pin 33)
   GPIO19 (35) (36) GPIO16      <-- Relay 4   (GPIO16, pin 36)
   GPIO26 (37) (38) GPIO20
      GND (39) (40) GPIO21
Kiểm tra phần cứng trước khi chạy:

dmesg | grep -i bcm2835 để xác nhận GPIO/pinctrl controller được kernel nhận diện.

ls /dev/spidev0.0 xác nhận SPI0 đã bật (qua raspi-config hoặc dtparam=spi=on trong /boot/config.txt).

gpiodetect / gpioinfo xác nhận GPIO character device và line đã được request đúng.

cat /proc/device-tree/soc/gpio@7e200000/... hoặc dtc -I fs /proc/device-tree để kiểm tra overlay đã áp dụng.

Thiết bị	GPIO pin (dự kiến)	Cách khai báo	Ghi chú
Nút nhấn Smart Config	GPIO17, physical pin 11	Device Tree overlay	Input, active-low, GPIO IRQ hai cạnh
LED trạng thái	GPIO27, physical pin 13	Device Tree overlay	Output
Relay 1	GPIO5, physical pin 29	Device Tree overlay	Output, cấu hình polarity
Relay 2	GPIO6, physical pin 31	Device Tree overlay	Output, cấu hình polarity
Relay 3	GPIO13, physical pin 33	Device Tree overlay	Output, cấu hình polarity
Relay 4	GPIO16, physical pin 36	Device Tree overlay	Output, cấu hình polarity
TFT SCLK	GPIO11, physical pin 23	SPI0 Device Tree	SPI clock
TFT MOSI	GPIO10, physical pin 19	SPI0 Device Tree	SPI data
TFT CS	GPIO8, physical pin 24	SPI0 Device Tree	SPI chip select
TFT DC	GPIO25, physical pin 22	Device Tree overlay	Command/Data
TFT RESET	GPIO24, physical pin 18	Device Tree overlay	Reset
TFT BLK	GPIO12, physical pin 32	Device Tree overlay nếu cần	Backlight, tùy module thực tế
3.1. Cấu hình TFT ST7789
Loại màn hình: ST7789.

Kích thước: 2.8 inch.

Độ phân giải: 240×320.

Giao tiếp: SPI 4-wire.

SPI controller: SPI0.

Device node: /dev/spidev0.0.

Pixel format: RGB565.

SPI mode: Mode 0.

Bits per word: 8.

Clock khởi đầu: 8MHz.

display_thread sử dụng ioctl để cấu hình SPI mode, tốc độ clock và bits-per-word.

GPIO25 điều khiển DC, GPIO24 điều khiển RESET. Khi gửi command, DC ở mức 0; khi gửi data/pixel, DC ở mức 1.

Dung lượng một frame RGB565:

240
×
320
×
2
=
153600
 bytes
240×320×2=153600 bytes
Dữ liệu được gửi theo từng chunk tối đa 4096 bytes. Không sử dụng framebuffer /dev/fb* trong phương án này.

Quản lý GPIO DC/RESET:

GPIO25 (DC) và GPIO24 (RESET) được điều khiển bằng thư viện libgpiod thông qua GPIO character device, không sử dụng sysfs GPIO.

Main thread mở GPIO chip và request GPIO25, GPIO24 dưới dạng output.

Main thực hiện trình tự RESET ban đầu trong quá trình bootstrap TFT.

Sau khi khởi tạo thành công, main truyền các GPIO line handle vào display_context cho display_thread sử dụng.

display_thread sử dụng GPIO25 để chuyển đổi giữa command và data trong quá trình truyền SPI.

GPIO24 chỉ được điều khiển trong quá trình reset hoặc recovery nếu thiết kế có hỗ trợ.

Main giữ quyền sở hữu GPIO chip và line handle; display_thread chỉ mượn handle, không được release hoặc đóng chúng.

Vì chỉ display_thread điều khiển DC trong quá trình render thông thường nên không cần thêm mutex riêng cho GPIO DC.

Main chỉ release GPIO line handle và đóng GPIO chip sau khi display_thread đã join.

Phiên bản API libgpiod được lựa chọn phải tương thích với phiên bản thư viện có trong root filesystem của Raspberry Pi. Nếu GPIO character device hoặc libgpiod không khả dụng, TFT được xem là không khởi tạo được và hệ thống chuyển sang phương án fallback LED/UART.

3.2. Backlight BLK
Cấu hình BLK_ENABLED được xác định theo module TFT thực tế:

BLK_ENABLED = 0: chân BLK nối cố định 3.3V hoặc module tự bật backlight. Không khai báo GPIO12, không yêu cầu display_thread điều khiển BLK.

BLK_ENABLED = 1: chân BLK được đưa ra ngoài và nối GPIO12. Chỉ cấu hình khi mức điện áp/dòng phù hợp; display_thread bật BLK bằng GPIO output trong bước khởi tạo TFT và giữ bật ở cả Station lẫn Soft AP.

Không được mặc định GPIO12 đang nối BLK nếu chưa kiểm tra module thực tế.

Backlight phải hiển thị được ở cả Station và Soft AP vì người dùng cần nhìn SSID để cấu hình.

Ghi chú (nice-to-have, không bắt buộc): Có thể thêm idle timeout tắt backlight (ví dụ 10 phút không có hoạt động) để tiết kiệm điện khi thiết bị chạy lâu. Đây là tính năng mở rộng, không thuộc yêu cầu P1; nếu triển khai phải đảm bảo đánh thức lại khi có button event hoặc HTTP request.

3.3. Lưu ý điện áp
GPIO Raspberry Pi sử dụng logic 3.3V.

Không đưa trực tiếp tín hiệu 5V vào GPIO.

Relay module phải hỗ trợ mức điều khiển 3.3V hoặc có mạch đệm phù hợp.

Không cấp tải relay trực tiếp từ GPIO.

Phải xác định relay active-high hay active-low trước khi cấu hình driver.

4. Thiết kế từng driver char device
4.1. Button Driver — /dev/gw_btn (P1-M1)
Chức năng: Phát hiện thao tác nhấn giữ nút ít nhất 5 giây để chuyển gateway sang Soft AP.

Phần cứng:

GPIO17 cấu hình input.

Nút nhấn active-low, có điện trở kéo lên 3.3V.

GPIO được khai báo qua Device Tree overlay, không hardcode trực tiếp trong logic driver.

Cơ chế hoạt động:

Driver đăng ký interrupt theo cả hai cạnh.

Cạnh xuống: bắt đầu nhấn.

Cạnh lên: kết thúc nhấn.

Interrupt handler chỉ ghi nhận event và đánh thức wait queue.

Không thực hiện xử lý nặng hoặc sleep trong interrupt handler.

Userspace btn_thread tính thời gian giữ nút bằng timestamp monotonic từ hai event.

Các thao tác:

open(): mở character device.

read(): trả về event gồm mức GPIO, loại cạnh và timestamp monotonic.

write(): không sử dụng.

ioctl(): không bắt buộc trong phiên bản thiết kế này.

Pseudocode userspace:

c
if (event.type == GPIO_FALLING_EDGE) {
    press_time = event.timestamp;
}

if (event.type == GPIO_RISING_EDGE) {
    release_time = event.timestamp;

    if (release_time - press_time >= 5 seconds) {
        pthread_mutex_lock(&state_mutex);
        state.softap_requested = true;
        clock_gettime(CLOCK_MONOTONIC,
                      &state.last_progress[BTN_THREAD_INDEX]);
        pthread_cond_signal(&state_cond);
        pthread_mutex_unlock(&state_mutex);
    }
}

/* Heartbeat sau mỗi lần xử lý event hợp lệ */
pthread_mutex_lock(&state_mutex);
clock_gettime(CLOCK_MONOTONIC,
              &state.last_progress[BTN_THREAD_INDEX]);
pthread_mutex_unlock(&state_mutex);
Debounce (dùng ktime trong kernel):

Driver lưu ktime_t last_accepted_ts và cờ have_last_event; event đầu tiên luôn được chấp nhận để khởi tạo mốc.

Với event tiếp theo, tính delta_us = ktime_us_delta(evt_ts, last_accepted_ts).

Nếu delta_us < 20000 (20ms), loại bỏ event này và không cập nhật last_accepted_ts.

Nếu delta_us >= 20000, chấp nhận event, cập nhật last_accepted_ts = evt_ts và chuyển event xuống userspace.

btn_thread chỉ ghép cặp FALLING/RISING đã qua debounce; chỉ tính thời gian khi đã có cạnh FALLING hợp lệ tương ứng. Event sai thứ tự hoặc thiếu cặp bị bỏ qua, không tạo yêu cầu Soft AP.

Không sử dụng polling hoặc sleep để đo thời gian giữ; timestamp của cạnh nhấn hợp lệ được giữ nguyên.

4.2. LED Driver — /dev/gw_led (P1-M2)
GPIO27 được cấu hình output và khai báo qua Device Tree overlay.

Driver hỗ trợ 3 trạng thái:

Mode	Hoạt động
LED_OFF	Tắt LED
LED_ON	Sáng liên tục
LED_BLINK	Nháy chu kỳ 500ms
Trong chế độ BLINK:

ON: 250ms.

OFF: 250ms.

Driver sử dụng delayed work/workqueue hoặc timer để tạo nhịp nháy, không sử dụng busy-wait.

Các thao tác:

open(): mở character device.

write(): nhận mode LED_OFF, LED_ON, LED_BLINK.

read(): không bắt buộc.

ioctl(): không bắt buộc trong phiên bản thiết kế này.

Khi nhận mode mới, driver phải hủy lịch nháy cũ trước khi áp dụng trạng thái mới.

Ánh xạ trạng thái Wi-Fi sang LED:

Wi-Fi state	LED mode
WIFI_CONNECTING	LED_BLINK
WIFI_CONNECTED	LED_ON
WIFI_DISCONNECTED	LED_OFF
WIFI_SOFT_AP	LED_OFF
led_thread kiểm tra trạng thái mỗi 100ms và chỉ gửi lệnh xuống driver khi mode thay đổi.

LED SOS khi display_fault:

Khi display_fault == true (TFT lỗi runtime), led_thread chuyển LED sang chế độ SOS (nháy nhanh 100ms ON / 100ms OFF, dễ nhận biết) bất kể wifi_state. Người dùng có cảnh báo trực quan ngoài syslog. Khi display phục hồi (không hỗ trợ trong phiên bản này) hoặc sau khi systemd restart, LED trở về ánh xạ Wi-Fi.

Ánh xạ ưu tiên:

text
if (display_fault)        -> LED_SOS (nháy nhanh 100ms)
else if (wifi_state == CONNECTING) -> LED_BLINK
else if (wifi_state == CONNECTED)  -> LED_ON
else                                -> LED_OFF
4.3. Relay Driver — /dev/gw_relay (P1-M3)
Driver quản lý độc lập 4 GPIO:

GPIO5: Relay 1.

GPIO6: Relay 2.

GPIO13: Relay 3.

GPIO16: Relay 4.

Các GPIO được khai báo qua Device Tree overlay, không hardcode trong logic driver.

Driver cung cấp ioctl API:

c
#define GW_RELAY_IOC_SET \
    _IOW('R', 1, struct relay_ioctl_data)

#define GW_RELAY_IOC_GET \
    _IOWR('R', 2, struct relay_ioctl_data)

struct relay_ioctl_data {
    __u32 id;
    __u32 state;
};
Quy ước:

Parameter	Giá trị
Relay ID	1–4
OFF	0
ON	1
Các thao tác:

open(): mở character device.

release(): đóng character device.

read(): không bắt buộc.

write(): không sử dụng.

ioctl(): nhận lệnh SET/GET trạng thái relay.

Xử lý ioctl:

Nhận ioctl request.

Kiểm tra relay ID.

Kiểm tra state.

Ánh xạ ID tới GPIO tương ứng.

Chuyển logical ON/OFF thành mức điện vật lý theo polarity.

Cập nhật GPIO.

Trả kết quả cho userspace.

Nếu ID hoặc state không hợp lệ, driver trả -EINVAL. Nếu thao tác GPIO hoặc thiết bị gặp lỗi phần cứng, driver trả mã lỗi phù hợp (ví dụ -EIO) thay vì báo thành công.

Cấu hình polarity relay:

Polarity của relay được xác định theo module relay thực tế, không mặc định tất cả module đều active-high.

Nếu relay active-high, khai báo GPIO với GPIO_ACTIVE_HIGH.

Nếu relay active-low, khai báo GPIO với GPIO_ACTIVE_LOW.

Driver sử dụng GPIO descriptor API với giá trị logic ON/OFF, ví dụ gpiod_set_value_cansleep().

Với GPIO_ACTIVE_HIGH, logical ON tương ứng mức điện vật lý HIGH.

Với GPIO_ACTIVE_LOW, logical ON tương ứng mức điện vật lý LOW.

Logical OFF tương ứng mức điện vật lý ngược lại.

Nhờ sử dụng logical GPIO value, userspace chỉ cần gửi ON hoặc OFF mà không phải tự đảo mức GPIO theo polarity.

Trước khi triển khai, cần kiểm tra datasheet hoặc đo thử module relay để xác định mức kích hoạt thực tế. Nếu polarity không đúng, điều chỉnh thuộc tính GPIO trong Device Tree overlay, không thêm logic đảo mức vào webserver.

Yêu cầu an toàn:

Mỗi relay có trạng thái độc lập.

Không làm thay đổi trạng thái relay khác.

Khởi tạo tất cả relay ở trạng thái logical OFF.

Polarity được cấu hình theo module relay thực tế.

Webserver chỉ cập nhật relay_state[] sau khi ioctl thành công.

4.4. Display — TFT ST7789 2.8 inch (P1-M7)
Màn hình sử dụng độ phân giải 240×320, giao tiếp SPI 4-wire.

Sử dụng SPI0 của Raspberry Pi: SCLK = GPIO11, MOSI = GPIO10, CS = GPIO8.

GPIO25 điều khiển DC; GPIO24 điều khiển RESET.

GPIO12 chỉ điều khiển BLK khi BLK_ENABLED = 1 và module thực tế có chân BLK tương thích mức logic 3.3V.

Userspace display_thread sử dụng /dev/spidev0.0, được main mở và cấu hình SPI bằng ioctl trước khi tạo thread.

Khi gửi command, kéo DC xuống mức 0; khi gửi dữ liệu hoặc pixel, kéo DC lên mức 1.

RESET được điều khiển theo trình tự khởi tạo của ST7789.

Sau khi khởi tạo controller, thiết lập vùng ghi và gửi dữ liệu pixel RGB565.

Không sử dụng framebuffer /dev/fb* trong phương án này.

Nội dung hiển thị:

Station:

text
Wi-Fi Connected
SSID: <wifi_ssid>
IP: 192.168.x.x
Soft AP:

text
Smart Config
Connect to:
<ap_ssid>
192.168.4.1:8080
Font bitmap 16px cho tiêu đề.

Font bitmap 12px cho SSID/IP.

Snapshot trạng thái mỗi 200ms.

Chỉ redraw khi nội dung thay đổi để giảm SPI traffic.

display_thread chỉ được tạo khi display_enabled = true; buffer chỉ tồn tại trong trường hợp này.

Nếu màn hình lỗi trong runtime, display_thread khóa state_mutex, đặt display_fault = true, cập nhật last_progress, unlock, ghi log và ngừng gửi SPI. Thread tiếp tục vòng lặp heartbeat nhẹ mỗi 1 giây (cập nhật last_progress[DISPLAY_THREAD_INDEX] dưới state_mutex) cho đến khi shutdown để watchdog không nhầm lỗi TFT với worker bị treo; buffer vẫn do main sở hữu và chỉ được giải phóng sau khi join thread.

led_thread đọc display_fault và chuyển LED sang chế độ SOS (mục 4.2) để người dùng có cảnh báo trực quan.

Nếu màn hình lỗi ngay trong bootstrap, không tạo thread, không cấp phát buffer và tiếp tục vận hành gateway bằng LED/UART.

Quyền sở hữu display resource:

Sử dụng cấu trúc context để truyền tài nguyên hiển thị cho display_thread:

c
typedef struct {
    int spi_fd;
    void *display_buffer;
    size_t buffer_size;

    /* GPIO handles managed by main */
    struct gpiod_line *dc_line;
    struct gpiod_line *reset_line;
    struct gpiod_line *blk_line;
} display_context_t;
5. Luồng Smart Config (Soft AP)
5.0. State machine của Wi-Fi manager
Wi-Fi manager sử dụng wifi_fsm để kiểm soát thứ tự chuyển đổi và tránh xử lý chồng chéo:

text
WIFI_FSM_BOOT
    |
    +--(config hợp lệ)--> WIFI_FSM_STATION_CONNECTING
    |                           |
    |                           +--(thành công)--> WIFI_FSM_STATION_ACTIVE
    |                           |
    |                           +--(thất bại)----> WIFI_FSM_SOFTAP_PENDING
    |
    +--(không có config)--> WIFI_FSM_SOFTAP_PENDING
                                |
                                v
                        WIFI_FSM_SOFTAP_ACTIVE
                                |
                                |  (nhận POST /wifi-config)
                                v
                        WIFI_FSM_STATION_PENDING
                                |
                                v
                        WIFI_FSM_STATION_CONNECTING
                                |
                +---------------+---------------+
                |                               |
        (thành công)                       (thất bại)
                |                               |
                v                               v
        WIFI_FSM_STATION_ACTIVE         WIFI_FSM_SOFTAP_PENDING
                |
                |  (nhận softap_requested)
                v
        WIFI_FSM_SOFTAP_PENDING
                |
                v
        WIFI_FSM_SOFTAP_ACTIVE
5.1. Khởi động gateway
systemd khởi chạy gateway_app.

Main khởi tạo mutex, condition variable và các file descriptor.

Đọc file cấu hình Wi-Fi đã lưu.

Kiểm tra magic, version, độ dài trường và CRC32.

Nếu cấu hình hợp lệ, đặt trạng thái WIFI_CONNECTING, wifi_fsm = WIFI_FSM_STATION_CONNECTING.

Nếu chưa có cấu hình hoặc cấu hình lỗi, yêu cầu khởi động Soft AP (wifi_fsm = WIFI_FSM_SOFTAP_PENDING).

wifi_manager_thread thực hiện bootstrap Wi-Fi.

Nếu kết nối Station thành công, dưới state_mutex cập nhật SSID/IP, đặt WIFI_CONNECTED, wifi_fsm = WIFI_FSM_STATION_ACTIVE và cập nhật last_progress[WIFI_MANAGER_INDEX]; sau đó unlock để LED/display đọc trạng thái mới.

Nếu kết nối thất bại, đặt WIFI_DISCONNECTED, wifi_fsm = WIFI_FSM_SOFTAP_PENDING dưới state_mutex, cập nhật last_progress[WIFI_MANAGER_INDEX], rồi cleanup Station và chuyển sang Soft AP. Chỉ đặt WIFI_SOFT_AP, wifi_fsm = WIFI_FSM_SOFTAP_ACTIVE sau khi hostapd và dnsmasq đã khởi động thành công.

LED và màn hình được cập nhật theo trạng thái thực tế:

Connecting: LED nháy 500ms.

Connected: LED sáng liên tục.

Disconnected/Soft AP: LED tắt.

Display fault (bất kỳ trạng thái Wi-Fi): LED SOS (nháy nhanh).

5.2. Chuyển Station → Soft AP
Khi người dùng giữ nút ít nhất 5 giây:

GPIO17 phát sinh interrupt.

Driver /dev/gw_btn ghi nhận cạnh nhấn và cạnh thả.

btn_thread tính thời gian giữ bằng monotonic timestamp.

Nếu thời gian giữ ≥5 giây, đặt softap_requested = true.

Gửi tín hiệu qua state_cond.

wifi_manager_thread thức dậy và xử lý yêu cầu.

Đặt wifi_fsm = WIFI_FSM_SOFTAP_PENDING.

Gọi switch_to_softap_with_deadline() (pseudocode chi tiết ở mục 5.5).

SSID được tạo theo device ID, lấy từ 4 byte cuối của MAC address wlan0.

Ví dụ:

text
DevLinux_GW_a1b2c3d4
Mẫu cấu hình hostapd:

ini
interface=wlan0
driver=nl80211
ssid=DevLinux_GW_<device_id>
hw_mode=g
channel=6
auth_algs=1
wpa=0
Mẫu cấu hình dnsmasq:

ini
interface=wlan0
dhcp-range=192.168.4.2,192.168.4.20,255.255.255.0,24h
Người dùng kết nối vào Soft AP và truy cập:

text
http://192.168.4.1:8080
5.3. Chuyển Soft AP → Station
Khi nhận POST /wifi-config:

Webserver kiểm tra SSID/password.

Gửi request vào SystemState.

Đánh thức wifi_manager_thread.

Đặt wifi_fsm = WIFI_FSM_STATION_PENDING.

Gọi switch_to_station_with_deadline() (pseudocode chi tiết ở mục 5.5).

Điều kiện xác nhận Station thành công:

wpa_state=COMPLETED (lấy bằng wpa_cli -i wlan0 status, parse dòng wpa_state=...).

Interface wlan0 có IPv4 hợp lệ (lấy bằng ip -4 -o addr show dev wlan0, parse dòng có inet).

DHCP hoàn thành (kiểm tra process dhclient đã exit với status 0, hoặc wpa_cli đã trả về COMPLETED + IP đã có).

Không chỉ dựa vào wpa_state=COMPLETED, vì thiết bị có thể đã association nhưng chưa nhận được IP.

Cơ chế kiểm tra trong deadline 20s:

Vòng lặp poll với interval 1 giây, không exponential backoff (vì tổng deadline ngắn, 1s là hợp lý; nếu cần tối ưu CPU có thể 2s nhưng 1s đảm bảo phát hiện thành công sớm).

Mỗi vòng: kiểm tra wpa_state + IPv4; nếu OK → return 0.

Cập nhật heartbeat sau mỗi vòng để watchdog không nhầm là stale.

Nếu hết 20s → return -ETIMEDOUT.

Nếu dhclient exit với non-zero → return -EIO.

5.4. Timeout, retry và xử lý lỗi Wi-Fi
Sử dụng CLOCK_MONOTONIC kết hợp timerfd và poll() để kiểm soát timeout.

Hoạt động	Timeout
Khởi động hostapd	10 giây
Khởi động dnsmasq	10 giây
Kết nối Station và lấy DHCP	20 giây
Chờ tiến trình con dừng	2 giây
Chu kỳ kiểm tra shutdown	Tối đa 500ms
Cơ chế xử lý:

Nếu hostapd/dnsmasq không active đúng hạn, cleanup service đang chạy dở, chờ delay 500ms rồi retry tối đa 2 lần. Delay giúp tránh busy-loop và cho kernel/service kịp nhả tài nguyên.

Retry có backoff cố định: lần retry thứ 1 delay 500ms, lần retry thứ 2 delay 1000ms. Nếu vẫn thất bại, ghi log hostapd/dnsmasq startup failed after 2 retries, giữ WIFI_DISCONNECTED và không quảng bá Soft AP.

Nếu Station không có kết nối hoặc IP trước deadline 20 giây, đặt WIFI_DISCONNECTED, wifi_fsm = WIFI_FSM_SOFTAP_PENDING dưới state_mutex, cập nhật last_progress, sau đó dừng Station và chuyển lại Soft AP. Chỉ sau khi hostapd và dnsmasq active mới đặt WIFI_SOFT_AP/WIFI_FSM_SOFTAP_ACTIVE; nếu khởi tạo AP thất bại thì giữ WIFI_DISCONNECTED và ghi lỗi.

Không để hostapd và wpa_supplicant cùng hoạt động trên wlan0.

Mọi tiến trình con được quản lý bằng fork() + execvp().

Dùng waitpid() để kiểm tra exit status và reap tiến trình con.

Không sử dụng system() trong các thao tác cần kiểm tra kết quả.

Khi shutdown:

Gửi SIGTERM cho tiến trình con.

Chờ tối đa 2 giây.

Nếu chưa dừng, gửi SIGKILL.

Gọi waitpid() để thu hồi tiến trình.

5.5. Pseudocode chi tiết
Helper chung: run_cmd_with_timeout()

c
/* Chạy argv[] qua fork+execvp, chờ tối đa timeout_sec.
 * Trả 0 nếu exit code 0, -ETIMEDOUT nếu quá hạn, -EIO nếu exit != 0. */
int run_cmd_with_timeout(char *const argv[], int timeout_sec)
{
    pid_t pid = fork();
    if (pid == 0) {
        execvp(argv[0], argv);
        _exit(127);
    }
    if (pid < 0) return -errno;

    int status;
    for (int i = 0; i < timeout_sec * 10; i++) {
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid) {
            if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
                return 0;
            return -EIO;
        }
        if (r < 0) return -errno;
        usleep(100000); /* 100ms */
    }
    kill(pid, SIGTERM);
    waitpid(pid, &status, 0);
    return -ETIMEDOUT;
}
switch_to_softap_with_deadline()

c
int switch_to_softap_with_deadline(void)
{
    int retry = 0;

    set_wifi_state(WIFI_DISCONNECTED, WIFI_FSM_SOFTAP_PENDING);

retry_ap:
    /* 1. Dừng wpa_supplicant */
    if (run_cmd_with_timeout(
            (char *[]){ "systemctl", "stop",
                        "wpa_supplicant@wlan0", NULL }, 2) != 0)
        syslog(LOG_WARNING, "wpa_supplicant stop failed");

    /* 2. Xoá IP cũ */
    run_cmd_with_timeout(
        (char *[]){ "ip", "addr", "flush", "dev", "wlan0", NULL }, 2);

    /* 3. Gán IP cho Soft AP */
    if (run_cmd_with_timeout(
            (char *[]){ "ip", "addr", "add",
                        "192.168.4.1/24", "dev", "wlan0", NULL }, 2) != 0) {
        syslog(LOG_ERR, "ip addr add failed");
        return -EIO;
    }

    /* 4. Khởi động hostapd */
    if (run_cmd_with_timeout(
            (char *[]){ "systemctl", "start", "hostapd", NULL }, 10) != 0) {
        syslog(LOG_ERR, "hostapd start failed");
        goto retry_or_fail;
    }

    /* 5. Khởi động dnsmasq */
    if (run_cmd_with_timeout(
            (char *[]){ "systemctl", "start", "dnsmasq", NULL }, 10) != 0) {
        syslog(LOG_ERR, "dnsmasq start failed");
        run_cmd_with_timeout(
            (char *[]){ "systemctl", "stop", "hostapd", NULL }, 2);
        goto retry_or_fail;
    }

    /* 6. Xác nhận cả hai active */
    if (run_cmd_with_timeout(
            (char *[]){ "systemctl", "is-active",
                        "--quiet", "hostapd", NULL }, 2) != 0 ||
        run_cmd_with_timeout(
            (char *[]){ "systemctl", "is-active",
                        "--quiet", "dnsmasq", NULL }, 2) != 0) {
        syslog(LOG_ERR, "hostapd/dnsmasq not active");
        goto retry_or_fail;
    }

    /* 7. Cập nhật trạng thái Soft AP */
    pthread_mutex_lock(&state_mutex);
    state.wifi_state = WIFI_SOFT_AP;
    state.wifi_fsm = WIFI_FSM_SOFTAP_ACTIVE;
    clock_gettime(CLOCK_MONOTONIC,
                  &state.last_progress[WIFI_MANAGER_INDEX]);
    pthread_mutex_unlock(&state_mutex);

    return 0;

retry_or_fail:
    if (++retry <= 2) {
        int delay_ms = (retry == 1) ? 500 : 1000;
        usleep(delay_ms * 1000);
        goto retry_ap;
    }
    syslog(LOG_ERR, "Soft AP startup failed after 2 retries");
    return -EIO;
}
switch_to_station_with_deadline(req)

c
int switch_to_station_with_deadline(const wifi_request_t *req)
{
    /* 1. Đặt state machine */
    set_wifi_state(WIFI_CONNECTING, WIFI_FSM_STATION_PENDING);

    /* 2. Dừng hostapd + dnsmasq */
    if (run_cmd_with_timeout(
            (char *[]){ "systemctl", "stop", "hostapd", NULL }, 2) != 0)
        syslog(LOG_WARNING, "hostapd stop failed");
    if (run_cmd_with_timeout(
            (char *[]){ "systemctl", "stop", "dnsmasq", NULL }, 2) != 0)
        syslog(LOG_WARNING, "dnsmasq stop failed");

    /* 3. Lưu config (atomic) */
    if (save_wifi_config(req) != 0) {
        syslog(LOG_ERR, "save_wifi_config failed");
        return -EIO;
    }

    /* 4. Cập nhật FSM + heartbeat */
    set_wifi_state(WIFI_CONNECTING, WIFI_FSM_STATION_CONNECTING);

    /* 5. Khởi động wpa_supplicant */
    if (run_cmd_with_timeout(
            (char *[]){ "systemctl", "start",
                        "wpa_supplicant@wlan0", NULL }, 5) != 0) {
        syslog(LOG_ERR, "wpa_supplicant start failed");
        return -EIO;
    }

    /* 6. Yêu cầu DHCP (chạy nền hoặc dùng wpa_cli) */
    if (run_cmd_with_timeout(
            (char *[]){ "dhclient", "-1", "wlan0", NULL }, 20) != 0) {
        syslog(LOG_ERR, "dhclient failed");
        return -EIO;
    }

    /* 7. Poll kiểm tra station state + IP trong deadline */
    struct timespec start, now;
    clock_gettime(CLOCK_MONOTONIC, &start);

    while (1) {
        /* wpa_state=COMPLETED? */
        int wpa_ok = check_wpa_state_completed("wlan0");

        /* Có IPv4 hợp lệ? */
        int ip_ok = check_ipv4_valid("wlan0");

        if (wpa_ok && ip_ok)
            return 0;

        clock_gettime(CLOCK_MONOTONIC, &now);
        double elapsed = (now.tv_sec - start.tv_sec)
                       + (now.tv_nsec - start.tv_nsec) / 1e9;
        if (elapsed >= 20.0)
            return -ETIMEDOUT;

        /* Heartbeat sau mỗi vòng */
        pthread_mutex_lock(&state_mutex);
        clock_gettime(CLOCK_MONOTONIC,
                      &state.last_progress[WIFI_MANAGER_INDEX]);
        pthread_mutex_unlock(&state_mutex);

        sleep(1); /* interval 1s */
    }
}
check_wpa_state_completed() và check_ipv4_valid() dùng popen() với wpa_cli -i wlan0 status / ip -4 -o addr show dev wlan0, parse output; hoặc dùng netlink nếu muốn tránh popen.

Vòng lặp xử lý request của Wi-Fi manager:

Chính sách request:

Nếu đồng thời có yêu cầu Soft AP và Wi-Fi config, ưu tiên Soft AP.

Yêu cầu Wi-Fi config được giữ lại cho vòng xử lý kế tiếp (không bị xóa).

Nếu có nhiều POST /wifi-config trước khi manager lấy request, áp dụng last request wins: request mới ghi đè request cũ trong state.request_wifi, wifi_config_pending vẫn true.

Kiểm soát khi pending đã bật: Khi wifi_config_pending == true, webserver từ chối POST mới bằng HTTP 409 Conflict và trả body thông báo "Đang xử lý cấu hình trước, vui lòng đợi". Điều này tránh ghi đè giữa lúc manager đang copy request_wifi ra biến local, đồng thời bảo vệ người dùng khỏi mất cấu hình do POST liên tiếp.

Không có timeout tự clear pending: pending chỉ được clear khi manager đã copy request ra biến local và xử lý xong. Nếu manager bị kẹt (watchdog phát hiện), toàn bộ hệ thống shutdown và systemd restart. Người dùng không cần chờ pending tự clear.

Sau khi manager copy request_wifi ra biến local và clear wifi_config_pending, webserver có thể nhận POST mới.

Không xóa request chưa được xử lý.

Không giữ state_mutex trong lúc thực hiện các lệnh hệ thống hoặc chờ Wi-Fi.

c
/* Bootstrap */
if (load_wifi_config(&boot_cfg) == 0) {
    set_wifi_state(WIFI_CONNECTING, WIFI_FSM_STATION_CONNECTING);

    if (connect_station_with_deadline(&boot_cfg, 20) == 0) {
        update_station_info_and_state(WIFI_CONNECTED,
                                      WIFI_FSM_STATION_ACTIVE);
    } else {
        set_wifi_state(WIFI_DISCONNECTED, WIFI_FSM_SOFTAP_PENDING);
        switch_to_softap_with_deadline();
    }
} else {
    set_wifi_state(WIFI_DISCONNECTED, WIFI_FSM_SOFTAP_PENDING);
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
        struct timespec wake_at;
        clock_gettime(CLOCK_MONOTONIC, &wake_at);
        wake_at.tv_sec += 5;
        pthread_cond_timedwait(&state_cond, &state_mutex, &wake_at);
        clock_gettime(CLOCK_MONOTONIC,
                      &state.last_progress[WIFI_MANAGER_INDEX]);
    }

    if (!state.running) {
        pthread_mutex_unlock(&state_mutex);
        break;
    }

    do_softap = state.softap_requested;
    state.softap_requested = false;

    if (!do_softap && state.wifi_config_pending) {
        req = state.request_wifi;
        secure_zero(&state.request_wifi, sizeof(state.request_wifi));
        state.wifi_config_pending = false;
        do_wifi_config = true;
    }

    pthread_mutex_unlock(&state_mutex);

    if (do_softap) {
        switch_to_softap_with_deadline();
    } else if (do_wifi_config) {
        int connect_result = switch_to_station_with_deadline(&req);

        if (connect_result == 0) {
            update_station_info_and_state(WIFI_CONNECTED,
                                          WIFI_FSM_STATION_ACTIVE);
        } else {
            set_wifi_state(WIFI_DISCONNECTED,
                           WIFI_FSM_SOFTAP_PENDING);
            switch_to_softap_with_deadline();
        }

        secure_zero(&req, sizeof(req));
    }
}
5.6. Lưu và tự kết nối lại Wi-Fi (P1-M6)
File cấu hình:

text
/etc/devlinux/wifi.conf
Quyền truy cập:

text
0600
Cấu trúc dữ liệu:

c
struct wifi_config_file {
    uint32_t magic;
    uint16_t version;
    uint16_t data_len;

    char ssid[33];
    char password[65];

    uint32_t crc32;
};
Trường	Chức năng
magic	Nhận diện file cấu hình hợp lệ
version	Phiên bản định dạng
data_len	Độ dài dữ liệu
ssid	Tên Wi-Fi
password	Mật khẩu Wi-Fi
crc32	Kiểm tra corruption
Giá trị magic:

c
#define WIFI_CONFIG_MAGIC 0x47575431
#define WIFI_CONFIG_VERSION 1
Quy trình ghi file:

So sánh cấu hình mới với cấu hình cũ.

Nếu không thay đổi, không ghi lại để giảm write wear trên SD card.

Tạo file tạm cùng filesystem.

Đặt permission 0600.

Ghi đầy đủ cấu trúc dữ liệu.

Gọi fsync(temp_fd).

Đóng file tạm.

rename() file tạm thành file chính.

Mở thư mục cha và gọi fsync(dir_fd).

Chỉ xác nhận lưu thành công khi các bước trên hoàn tất.

Quy trình kiểm tra lúc boot (ví dụ CRC32):

c
int load_wifi_config(wifi_request_t *out)
{
    struct wifi_config_file cfg;
    int fd = open("/etc/devlinux/wifi.conf", O_RDONLY);
    if (fd < 0) return -ENOENT;

    if (read(fd, &cfg, sizeof(cfg)) != (ssize_t)sizeof(cfg)) {
        close(fd);
        return -EINVAL;
    }
    close(fd);

    /* 1. Kiểm tra magic */
    if (cfg.magic != WIFI_CONFIG_MAGIC) {
        syslog(LOG_ERR, "wifi.conf: bad magic");
        backup_bad_config();
        return -EINVAL;
    }

    /* 2. Kiểm tra version */
    if (cfg.version != WIFI_CONFIG_VERSION) {
        syslog(LOG_ERR, "wifi.conf: unsupported version");
        backup_bad_config();
        return -EINVAL;
    }

    /* 3. Kiểm tra data_len */
    if (cfg.data_len > sizeof(cfg.ssid) + sizeof(cfg.password)) {
        syslog(LOG_ERR, "wifi.conf: bad data_len");
        backup_bad_config();
        return -EINVAL;
    }

    /* 4. Kiểm tra null terminator */
    if (cfg.ssid[32] != '\0' || cfg.password[64] != '\0') {
        syslog(LOG_ERR, "wifi.conf: missing null terminator");
        backup_bad_config();
        return -EINVAL;
    }

    /* 5. Tính và so sánh CRC32
     * CRC32(magic + version + data_len + ssid + password) */
    uint32_t crc = 0;
    crc = crc32(crc, (void *)&cfg.magic, sizeof(cfg.magic));
    crc = crc32(crc, (void *)&cfg.version, sizeof(cfg.version));
    crc = crc32(crc, (void *)&cfg.data_len, sizeof(cfg.data_len));
    crc = crc32(crc, (void *)cfg.ssid, sizeof(cfg.ssid));
    crc = crc32(crc, (void *)cfg.password, sizeof(cfg.password));

    if (crc != cfg.crc32) {
        syslog(LOG_ERR, "wifi.conf: CRC mismatch (0x%x != 0x%x)",
               crc, cfg.crc32);
        backup_bad_config();
        secure_zero(&cfg, sizeof(cfg));
        return -EINVAL;
    }

    memcpy(out->ssid, cfg.ssid, sizeof(cfg.ssid));
    memcpy(out->password, cfg.password, sizeof(cfg.password));
    secure_zero(&cfg, sizeof(cfg));
    return 0;
}
File backup:

text
/etc/devlinux/wifi.conf.bak
Nếu backup cũ tồn tại, đổi tên thành .bak.1 trước khi lưu bản mới nhất.

CRC32 chỉ phát hiện corruption ngoài ý muốn, không phải phương pháp mã hóa password. File vẫn cần permission 0600 và quyền truy cập root.

6. Thiết kế Webserver
6.1. Giao thức, poll array và vòng lặp accept
HTTP thô trên TCP socket bằng C.

Không sử dụng Flask, Express hoặc framework web.

Bind port 8080.

Listen và accept tuần tự.

Bind 0.0.0.0:8080 để truy cập qua Soft AP và Station.

Mỗi response gồm status line, header và body.

Có Content-Length và Connection: close.

Webserver sử dụng poll() trên một poll array gồm:

listen_fd (POLLIN): có kết nối mới.

Khi đang xử lý client: thêm client_fd vào array với POLLIN để đọc request, timeout 500ms.

Timeout 500ms đảm bảo thread có thể thoát khi shutdown (kiểm tra running mỗi vòng poll).

c
struct pollfd fds[2];
fds[0].fd = listen_fd;
fds[0].events = POLLIN;

while (running) {
    int n = poll(fds, 1, 500);
    if (n < 0) {
        if (errno == EINTR) continue;
        break;
    }
    if (n == 0) continue; /* timeout: kiểm tra running */

    if (fds[0].revents & POLLIN) {
        int client_fd = accept(listen_fd, NULL, NULL);
        if (client_fd < 0) continue;
        handle_client(client_fd); /* đọc request, xử lý, trả response */
        close(client_fd);
    }
}
Trong handle_client(), dùng thêm poll() với timeout 500ms trên client_fd để đọc request có kiểm soát, kết hợp timeout tổng 5 giây/request.

Giới hạn request:

Thành phần	Giới hạn
HTTP header	2048 bytes
HTTP body	4096 bytes
SSID	1–32 bytes
Password	Tối đa 64 bytes
Timeout mỗi lần đọc	2 giây
Tổng thời gian request	5 giây
6.2. HTTP parser
Parser thực hiện:

Đọc request line.

Tách METHOD và PATH.

Đọc header lần lượt đến dòng trống "" (empty line) — tối đa 2048 bytes.

Tìm dòng Content-Length: N (parse số).

Đọc body theo buffer hội tụ (pseudocode):

c
char body_buf[4096];
size_t total = 0;

while (total < (size_t)N && total < sizeof(body_buf)) {
    ssize_t n = read(client_fd, body_buf + total,
                     sizeof(body_buf) - total);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK)
            continue; /* đã set timeout 2s trên socket */
        return 400;  /* lỗi đọc */
    }
    if (n == 0) {
        /* client đóng giữa chừng */
        if (total < (size_t)N) return 400;
        break;
    }
    total += n;
}

if (total > sizeof(body_buf)) return 413;
if (total < (size_t)N)        return 400;
Decode URL-encoded form.

Validate dữ liệu.

Trả response phù hợp.

Đối với application/x-www-form-urlencoded:

Tách các trường bằng &.

Tách key/value bằng =.

Decode %XX.

Decode + thành khoảng trắng.

Các mã HTTP:

Status	Ý nghĩa
200 OK	Request thành công
400 Bad Request	Request sai định dạng
404 Not Found	Endpoint không tồn tại
409 Conflict	wifi-config đang pending, chưa xử lý xong
413 Payload Too Large	Body vượt giới hạn
500 Internal Server Error	Lỗi thao tác driver hoặc xử lý nội bộ
6.3. Danh sách endpoint
Method	Endpoint	Chế độ	Chức năng
GET	/	Soft AP	Hiển thị form cấu hình Wi-Fi
POST	/wifi-config	Soft AP	Gửi cấu hình Wi-Fi mới
GET	/	Station	Hiển thị trạng thái 4 relay
POST	/relay/1	Station	Điều khiển relay 1
POST	/relay/2	Station	Điều khiển relay 2
POST	/relay/3	Station	Điều khiển relay 3
POST	/relay/4	Station	Điều khiển relay 4
Body relay:

text
state=on
hoặc:

text
state=off
6.4. Giao tiếp với Wi-Fi manager
Khi nhận POST /wifi-config:

Validate SSID/password.

Khóa state_mutex.

Nếu wifi_config_pending == true: unlock và trả 409 Conflict (không ghi đè request đang chờ).

Copy dữ liệu vào state.request_wifi.

Đặt wifi_config_pending = true.

Gọi pthread_cond_signal().

Unlock mutex.

Trả HTTP response thông báo đang xử lý.

Webserver không gọi systemctl, không tự khởi động wpa_supplicant và không chờ quá trình kết nối Wi-Fi.

6.5. Giao tiếp với relay driver
Main mở /dev/gw_relay đúng một lần lúc startup và giữ FD trong suốt vòng đời ứng dụng.

Pseudocode xử lý POST /relay/N:

c
int relay_handle_request(int relay_id, int logical_on)
{
    struct relay_ioctl_data data = {
        .id = relay_id,
        .state = logical_on ? 1 : 0
    };

    /* Step 1: hardware ioctl dưới relay_fd_mutex */
    pthread_mutex_lock(&relay_fd_mutex);
    int ret = ioctl(relay_fd, GW_RELAY_IOC_SET, &data);
    pthread_mutex_unlock(&relay_fd_mutex);

    if (ret < 0) {
        if (errno == EINVAL) return 400;
        return 500;
    }

    /* Step 2: chỉ update software state sau khi ioctl thành công */
    pthread_mutex_lock(&state_mutex);
    state.relay_state[relay_id - 1] = logical_on;
    pthread_mutex_unlock(&state_mutex);

    /* Step 3: tạo HTTP response bằng snapshot mới, không giữ mutex */
    return 200;
}
Thứ tự bắt buộc: relay_fd_mutex (ioctl) → unlock → state_mutex (update state) → unlock → ghi HTTP response. Không giữ state_mutex trong lúc ghi socket.

6.6. HTML giao diện
Soft AP — Form cấu hình Wi-Fi

html
<form method="POST" action="/wifi-config">
  <label>Wi-Fi SSID</label>
  <input name="ssid" maxlength="32" required>

  <label>Password</label>
  <input name="password" type="password" maxlength="64">

  <button type="submit">OK</button>
</form>
Station — Điều khiển relay

html
<form method="POST" action="/relay/1">
  <select name="state">
    <option value="on">ON</option>
    <option value="off">OFF</option>
  </select>

  <button type="submit">Relay 1</button>
</form>
Tạo tương tự cho relay 2, 3 và 4.

HTML được nhúng dưới dạng hằng chuỗi C, không cần file HTML riêng hoặc template engine.

Không phản hồi password về trình duyệt và không ghi password vào log.

7. Đồng bộ hoá & Race Condition
7.1. Bảng dữ liệu dùng chung
Dữ liệu/tài nguyên dùng chung	Thread truy cập	Cách đồng bộ
wifi_state, wifi_fsm	wifi_manager_thread ghi; LED/display/web đọc	state_mutex
ssid, ip, ap_ssid	wifi_manager_thread ghi; display/web đọc	state_mutex; đọc bằng snapshot
relay_state[4]	Web ghi sau ioctl thành công; display đọc	state_mutex
softap_requested	Button ghi; Wi-Fi manager đọc	state_mutex + state_cond
wifi_config_pending	Web ghi; Wi-Fi manager đọc	state_mutex + state_cond
request_wifi	Web ghi; Wi-Fi manager đọc	state_mutex
running	Main ghi; worker đọc	state_mutex
relay_fd	Main mở; web sử dụng	relay_fd_mutex
Wi-Fi services	Wi-Fi manager	Single-thread ownership
7.2. Quy tắc đồng bộ và TOCTOU
Không đọc hoặc ghi dữ liệu dùng chung nếu chưa khóa state_mutex.

Khi cần hiển thị hoặc gửi HTTP response, copy snapshot vào biến cục bộ rồi unlock mutex.

Không giữ mutex khi gọi lệnh hệ thống, chờ Wi-Fi, đọc/ghi socket hoặc thao tác phần cứng có thể block.

Tất cả pthread_cond_wait() và pthread_cond_timedwait() phải nằm trong vòng while kiểm tra predicate để xử lý spurious wakeup và timeout.

Không gọi mutex, cấp phát bộ nhớ hoặc hàm có thể block trong interrupt handler.

Mọi ioctl trên relay_fd được bảo vệ bởi relay_fd_mutex.

Không cập nhật relay_state[] trước khi ioctl thành công.

Không đóng FD khi worker còn sử dụng.

Main là chủ sở hữu tài nguyên; worker chỉ mượn tài nguyên trong thời gian hoạt động.

Không giữ đồng thời state_mutex và relay_fd_mutex.

TOCTOU — Time-of-check-to-time-of-use:

Scenario: Webserver thread A đọc relay_state[0] == 0 (OFF) dưới state_mutex, unlock. Ngay sau đó, một HTTP request khác (nếu có nhiều client) hoặc một update từ display/web khác cập nhật relay_state[0] = 1 (ON). Thread A render HTTP response dùng giá trị cũ 0 → response hiển thị relay OFF, nhưng thực tế relay ON.

Giải pháp: Mỗi lần tạo response, thread A gọi system_take_snapshot() để copy toàn bộ trạng thái liên quan (wifi_state, wifi_fsm, ssid, ip, ap_ssid, relay_state[4]) dưới một critical section duy nhất, sau đó unlock và chỉ dùng snapshot. Snapshot là ảnh chụp nhất quán tại một thời điểm; request kế tiếp lấy snapshot mới.

Lợi ích: Tránh lỗi "đọc nửa này, ghi nửa kia" và tránh phải giữ mutex xuyên suốt I/O.

Snapshot dùng chung:

c
typedef struct {
    wifi_state_t wifi_state;
    wifi_fsm_state_t wifi_fsm;
    char ssid[33];
    char ip[16];
    char ap_ssid[33];
    int relay_state[4];
} system_snapshot_t;

void system_take_snapshot(system_snapshot_t *snap)
{
    pthread_mutex_lock(&state_mutex);

    snap->wifi_state = state.wifi_state;
    snap->wifi_fsm = state.wifi_fsm;

    memcpy(snap->ssid, state.ssid, sizeof(snap->ssid));
    memcpy(snap->ip, state.ip, sizeof(snap->ip));
    memcpy(snap->ap_ssid, state.ap_ssid, sizeof(snap->ap_ssid));

    memcpy(snap->relay_state, state.relay_state,
           sizeof(snap->relay_state));

    pthread_mutex_unlock(&state_mutex);
}
Webserver gọi system_take_snapshot() trước khi tạo HTTP response.

display_thread gọi system_take_snapshot() trước khi render TFT.

Sau khi có snapshot, không đọc trực tiếp SystemState nữa.

Nhờ hàm dùng chung, tránh được lỗi copy thiếu trường hoặc sai trường khi thêm trường mới vào SystemState.

7.3. Sử dụng condition variable
c
pthread_mutex_lock(&state_mutex);

while (state.running &&
       !state.softap_requested &&
       !state.wifi_config_pending) {

    struct timespec wake_at;
    clock_gettime(CLOCK_MONOTONIC, &wake_at);
    wake_at.tv_sec += 5;
    pthread_cond_timedwait(&state_cond, &state_mutex, &wake_at);
    clock_gettime(CLOCK_MONOTONIC,
                  &state.last_progress[WIFI_MANAGER_INDEX]);
}

if (!state.running) {
    pthread_mutex_unlock(&state_mutex);
    return NULL;
}

/* Copy request vào biến local */

pthread_mutex_unlock(&state_mutex);

/* Xử lý request sau khi unlock */
pthread_cond_timedwait() tự động nhả mutex khi chờ và khóa lại mutex trước khi trả về. Condition variable được khởi tạo với clock CLOCK_MONOTONIC bằng pthread_condattr_setclock() để deadline cùng hệ thời gian với watchdog. Timeout 5 giây giúp Wi-Fi manager cập nhật heartbeat kể cả khi không có request.

Do đó, luôn kiểm tra lại điều kiện trong while, không sử dụng if đơn lẻ.

7.4. Bảo vệ relay file descriptor
relay_fd chỉ được main mở một lần lúc startup.

webserver_thread là worker duy nhất sử dụng relay_fd trong thiết kế hiện tại.

Mọi ioctl được tuần tự hóa bởi relay_fd_mutex.

Main chỉ đóng FD sau khi webserver_thread đã join.

Không cho phép worker khác tự mở hoặc đóng FD.

Driver kernel vẫn phải có cơ chế bảo vệ GPIO nội bộ; mutex userspace không thay thế việc đồng bộ bên trong driver.

Quy tắc sử dụng mutex:

Không giữ đồng thời state_mutex và relay_fd_mutex.

Khi điều khiển relay, webserver thực hiện ioctl trong critical section của relay_fd_mutex, sau đó nhả mutex. Chỉ khi ioctl thành công mới khóa state_mutex để cập nhật trạng thái phần mềm.

Cách tổ chức này bảo đảm không giữ state_mutex trong lúc thao tác phần cứng và không tạo circular wait giữa hai mutex.

7.5. Watchdog
Main thread đóng vai trò supervisor, không cần tạo thêm watchdog thread thứ sáu.

Ngay sau khi khởi tạo SystemState, main lấy CLOCK_MONOTONIC và khởi tạo các last_progress[i] để watchdog không coi worker mới tạo là stale trước lần cập nhật đầu tiên.

Các chỉ số được định nghĩa bằng:

BTN_THREAD_INDEX

WIFI_MANAGER_INDEX

LED_THREAD_INDEX

DISPLAY_THREAD_INDEX

WEBSERVER_THREAD_INDEX

Main chỉ kiểm tra worker đã tạo thành công. Nếu display_enabled = false thì bỏ qua DISPLAY_THREAD_INDEX.

Mỗi worker cập nhật timestamp của chính nó dưới state_mutex khi hoàn thành một bước tiến triển thực sự.

Ví dụ cập nhật heartbeat:

Worker	Thời điểm cập nhật heartbeat
btn_thread	Sau khi xử lý event (cặp FALLING/RISING hoặc loại bỏ bounce) hoặc sau mỗi chu kỳ poll
wifi_manager_thread	Sau bootstrap, sau mỗi bước chuyển Wi-Fi và sau mỗi lần timed wait 5s
led_thread	Sau khi kiểm tra trạng thái và hoàn thành chu kỳ điều khiển LED 100ms
display_thread	Sau khi hoàn thành snapshot/render hoặc mỗi 1 giây khi display_fault
webserver_thread	Sau khi hoàn thành request hoặc chu kỳ poll socket
Code mẫu led_thread cập nhật heartbeat sau mỗi chu kỳ:

c
while (1) {
    pthread_mutex_lock(&state_mutex);
    int running = state.running;
    wifi_state_t ws = state.wifi_state;
    bool dfault = state.display_fault;
    clock_gettime(CLOCK_MONOTONIC,
                  &state.last_progress[LED_THREAD_INDEX]);
    pthread_mutex_unlock(&state_mutex);

    if (!running) break;

    int target_mode = dfault ? LED_SOS
                    : (ws == WIFI_CONNECTING) ? LED_BLINK
                    : (ws == WIFI_CONNECTED)  ? LED_ON
                                              : LED_OFF;
    if (target_mode != current_mode) {
        write(led_fd, &target_mode, sizeof(target_mode));
        current_mode = target_mode;
    }
    usleep(100 * 1000); /* 100ms */
}
Cơ chế giám sát:

Main kiểm tra watchdog mỗi 5 giây.

Ngưỡng stale mặc định: 30 giây.

Các worker có vòng lặp I/O cập nhật heartbeat theo chu kỳ poll/timer.

Wi-Fi manager cập nhật heartbeat sau mỗi lần timed wait 5 giây.

Các thao tác Wi-Fi, socket và driver phải có timeout để worker có cơ hội quay lại kiểm tra running.

Không coi một worker đang thực hiện thao tác có deadline hợp lệ là bị treo nếu heartbeat vẫn được cập nhật theo các mốc tiến triển đã định nghĩa.

Nếu worker không tiến triển vượt ngưỡng:

Ghi log LOG_ERR qua syslog.

Đánh dấu fatal_worker_stall = true.

Yêu cầu shutdown hợp tác.

Main đặt running = false và broadcast state_cond.

Join các worker đã tạo.

Thoát với mã lỗi khác 0 để systemd restart service theo cấu hình.

Watchdog không sử dụng pthread_cancel() để cưỡng bức kết thúc worker vì worker có thể đang giữ mutex hoặc đang sử dụng FD.

Signal handling:

Signal handler của SIGTERM/SIGINT chỉ thực hiện:

c
volatile sig_atomic_t stop_requested = 1;
8. Edge Case / Failure Handling dự kiến
Tình huống	Cách xử lý dự kiến
Sai password Wi-Fi khi Smart Config	Station timeout 20 giây, cleanup và fallback Soft AP
Mất điện giữa lúc đang ghi file cấu hình Wi-Fi	Ghi file tạm, fsync() file, rename() nguyên tử và fsync() thư mục cha; kiểm tra CRC32 lúc boot
Webserver nhận request không hợp lệ	Validate METHOD/PATH/body; trả 400, 404 hoặc 413 phù hợp
POST /wifi-config khi đang pending	Trả 409 Conflict, không ghi đè request đang chờ
Nhấn giữ nút trong lúc relay đang bật	Chỉ gửi yêu cầu chuyển Soft AP; không thay đổi trạng thái relay. Relay giữ trạng thái hiện tại cho đến khi có lệnh điều khiển mới hoặc hệ thống shutdown
GPIO button bounce	Debounce 20ms bằng ktime, không phát sinh request giả
Nhấn nút dưới 5 giây	Không chuyển Soft AP
Nhấn giữ nút ≥5 giây	Đặt softap_requested và đánh thức Wi-Fi manager
hostapd không khởi động	Timeout 10 giây, cleanup, delay 500ms/1000ms, retry tối đa 2 lần
dnsmasq không khởi động	Cleanup service, retry có giới hạn và backoff
hostapd và wpa_supplicant xung đột	Wi-Fi manager dừng service cũ trước khi khởi động service mới
DHCP không cấp IP	Timeout 20 giây, fallback Soft AP
ioctl() relay trả EINVAL	Không update relay_state[], log ID/state không hợp lệ và trả HTTP 400
ioctl() relay trả EIO hoặc lỗi phần cứng	Không update relay_state[], log lỗi driver/GPIO và trả HTTP 500
Relay ID không hợp lệ	Driver trả -EINVAL
Hai request relay đồng thời	Serialize ioctl bằng relay_fd_mutex
Relay active-low	Cấu hình polarity theo phần cứng thực tế
SPI không tồn tại lúc boot	Retry 5 lần, sau đó fallback sang LED/UART
TFT không phản hồi	Ghi log, disable display và tiếp tục vận hành gateway; display_thread heartbeat mỗi 1 giây; LED chuyển SOS
HTTP body vượt 4096 bytes	Trả HTTP 413
HTTP request sai định dạng	Trả HTTP 400
Endpoint không tồn tại	Trả HTTP 404
Client gửi dữ liệu quá chậm	Timeout socket 2 giây/lần đọc, 5 giây/request
Nhiều cấu hình Wi-Fi liên tiếp	Last request wins; POST khi pending bị từ chối bằng 409
File config sai magic/version/CRC	Không sử dụng cấu hình, backup file lỗi và vào Soft AP
SIGTERM khi đang chuyển Wi-Fi	Dừng tiến trình con, kết thúc worker, join rồi cleanup
Worker không tiến triển	Watchdog ghi log, shutdown có kiểm soát và để systemd restart
Bootstrap Station thành công	Cập nhật SSID/IP, WIFI_CONNECTED, WIFI_FSM_STATION_ACTIVE và last_progress dưới state_mutex
Station thất bại khi boot hoặc cấu hình mới	Đặt WIFI_DISCONNECTED/WIFI_FSM_SOFTAP_PENDING, cleanup Station; chỉ đặt WIFI_SOFT_AP/WIFI_FSM_SOFTAP_ACTIVE khi AP đã active
SPI hoặc GPIO DC/RESET lỗi khi bootstrap	Retry tối đa 5 lần; display_enabled=false, không cấp phát buffer/không tạo display_thread; tiếp tục bằng LED/UART
BLK không có GPIO điều khiển	Đặt BLK_ENABLED=0; backlight theo kết nối cố định của module, không cần GPIO12
BLK nối GPIO12	Đặt BLK_ENABLED=1; bật GPIO12 trong khởi tạo TFT và giữ sáng ở cả hai mode
Display fault runtime	display_fault = true; LED chuyển SOS; display_thread heartbeat 1s để watchdog không nhầm
8.1. Shutdown sequence
Signal handler chỉ đặt:

c
volatile sig_atomic_t stop_requested = 1;
Không gọi mutex, printf, close hoặc hàm không async-signal-safe trong signal handler.

Signal handling response time:

Main không sleep blocking 5 giây mà dùng clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next_check, NULL).

Khi SIGTERM đến, nanosleep trả EINTR → main break ngay khỏi vòng sleep và kiểm tra stop_requested.

Vì vậy shutdown response time ≤ 1 giây (thời gian tối đa để nanosleep bị ngắt phụ thuộc kernel, thực tế < 100ms).

Trong khi chờ pthread_cond_timedwait ở worker, state_cond được broadcast → worker thức ngay và kiểm tra running.

Trong khi chờ poll() ở webserver, timeout 500ms đảm bảo worker thức muộn nhất 500ms sau khi running = false.

Main thread — Supervisor shutdown:

Main thread là nơi duy nhất thực hiện trình tự shutdown. Signal handler không trực tiếp dừng worker hoặc giải phóng tài nguyên.

Main thực hiện:

Kiểm tra stop_requested hoặc fatal_worker_stall.

Khóa state_mutex.

Đặt state.running = false.

Xóa các request Wi-Fi chưa xử lý.

Xóa password trong state.request_wifi bằng secure_zero().

Gọi pthread_cond_broadcast(&state_cond).

Unlock state_mutex.

Dừng các tiến trình Wi-Fi con (nếu còn) bằng SIGTERM + waitpid() timeout 2s, sau đó SIGKILL nếu cần. Việc này có thể giao cho wifi_manager_thread tự làm trong vòng lặp của nó; nếu wifi_manager_thread đã chết, main làm trực tiếp.

Join từng worker với timeout 10 giây (pthread_timedjoin_np()).

Nếu worker không thoát trong 10s, ghi log cảnh báo worker X không thoát sau 10s, có thể deadlock, sau đó vẫn gọi pthread_join() blocking để đảm bảo không free tài nguyên khi worker còn dùng. Nếu vẫn không thoát, main thoát với mã lỗi và để systemd restart qua TimeoutStopSec=15.

Giải phóng tài nguyên (đóng FD, release GPIO, free display_buffer) chỉ sau khi tất cả worker đã join.

Pseudocode main thread:

c
int main(void)
{
    bool btn_created = false;
    bool wifi_created = false;
    bool led_created = false;
    bool display_created = false;
    bool web_created = false;

    /* Initialize signal handling, mutexes, condition variable,
       SystemState and all required resources. */

    /* Create workers and set each *_created flag only
       after pthread_create() succeeds. */

    while (!stop_requested && !fatal_worker_stall) {
        struct timespec next_check;

        clock_gettime(CLOCK_MONOTONIC, &next_check);
        next_check.tv_sec += 5;

        while (!stop_requested && !fatal_worker_stall) {
            int ret = clock_nanosleep(CLOCK_MONOTONIC,
                                      TIMER_ABSTIME,
                                      &next_check,
                                      NULL);
            if (ret == EINTR) break;
            if (ret != 0) break;
            break;
        }

        if (stop_requested || fatal_worker_stall) break;

        watchdog_check_workers();
    }

    pthread_mutex_lock(&state_mutex);
    state.running = false;
    state.wifi_config_pending = false;
    state.softap_requested = false;
    secure_zero(&state.request_wifi, sizeof(state.request_wifi));
    pthread_cond_broadcast(&state_cond);
    pthread_mutex_unlock(&state_mutex);

    /* Join with bounded timeout, then blocking join as fallback. */
    if (btn_created)     join_with_warn(btn_tid, "btn_thread");
    if (wifi_created)    join_with_warn(wifi_tid, "wifi_manager_thread");
    if (led_created)     join_with_warn(led_tid, "led_thread");
    if (display_created) join_with_warn(display_tid, "display_thread");
    if (web_created)     join_with_warn(web_tid, "webserver_thread");

    /* Release resources only after all workers have joined. */
    if (btn_fd >= 0) close(btn_fd);
    if (led_fd >= 0) close(led_fd);
    if (relay_fd >= 0) close(relay_fd);
    if (listen_fd >= 0) close(listen_fd);
    if (display_enabled) {
        if (spi_fd >= 0) close(spi_fd);
        gpiod_line_release(dc_line);
        gpiod_line_release(reset_line);
        if (blk_line) gpiod_line_release(blk_line);
        gpiod_chip_close(gpio_chip);
        free(display_buffer);
    }

    return fatal_worker_stall ? 1 : 0;
}
join_with_warn():

c
void join_with_warn(pthread_t tid, const char *name)
{
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += 10;

    int ret = pthread_timedjoin_np(tid, NULL, &deadline);
    if (ret == ETIMEDOUT) {
        syslog(LOG_WARNING,
               "%s không thoát sau 10s, có thể deadlock", name);
        pthread_join(tid, NULL);  /* blocking fallback */
    }
}
Nguyên tắc:

Không đóng FD trước khi thread sử dụng nó kết thúc.

Không giải phóng buffer khi display thread vẫn đang render.

Không destroy mutex khi vẫn có thread đang sử dụng.

Không dùng pthread_cancel() làm cơ chế shutdown chính.

Ưu tiên shutdown hợp tác và I/O có timeout.

spidev là syscall đồng bộ; userspace không thể đảm bảo ngắt cưỡng bức mọi trường hợp syscall bị kẹt trong kernel. TimeoutStopSec=15 của systemd là giới hạn bảo vệ bên ngoài nếu quá trình shutdown không hoàn thành.

9. Bảng đối chiếu Requirement Coverage
Requirement ID	Mô tả ngắn	Đề cập ở mục	Ghi chú
P1-M1	Driver nút nhấn, GPIO interrupt, giữ ≥5s	2, 3, 4.1, 5.2	GPIO17 IRQ hai cạnh; userspace đo thời gian bằng monotonic timestamp; debounce 20ms bằng ktime
P1-M2	Driver LED 3 trạng thái	2, 3, 4.2, 5.1	OFF / ON / BLINK 500ms; timer/workqueue; thêm LED SOS khi display_fault
P1-M3	Driver 4 relay	2, 3, 4.3, 6.5	GPIO5/6/13/16; ioctl điều khiển độc lập; kiểm tra ID
P1-M4	Chuyển đổi Soft AP ↔ Station	1, 2, 5.0–5.5	Wi-Fi manager quản lý hostapd, dnsmasq, wpa_supplicant; timeout, retry có backoff, fallback; state machine rõ ràng; pseudocode chi tiết
P1-M5	Webserver (config Wi-Fi + điều khiển relay)	1, 2, 6	HTTP thô qua TCP socket; form Wi-Fi và 4 endpoint relay; recv buffer hội tụ; poll array; 409 khi pending
P1-M6	Lưu Wi-Fi, tự kết nối lại	5.1, 5.3, 5.6, 8	Atomic rename, fsync, magic, version, CRC32; tự kết nối khi boot; ví dụ CRC32 boot check
P1-M7	Màn hình hiển thị đúng 2 trạng thái	1, 2, 3, 4.4	TFT ST7789 SPI0: Station hiển thị SSID/IP; Soft AP hiển thị SSID AP và địa chỉ cấu hình
P1-M8	LED phản ánh đúng trạng thái realtime	2, 4.2, 5.1	Connecting: nháy; Connected: sáng; Disconnected/Soft AP: tắt; Display fault: SOS
P1-M9	systemd service	1, 2, 8	Tự khởi động, xử lý SIGTERM, join worker có timeout, cleanup và restart khi lỗi
10. Testing Strategy
Ngoài yêu cầu M1–M9, chiến lược test được khuyến nghị để phát hiện bug sớm:

10.1. Test driver độc lập trước khi ghép toàn bộ:

Button driver: Compile module, load bằng insmod/modprobe; kiểm tra /dev/gw_btn xuất hiện; dùng chương trình userspace nhỏ đọc event; nhấn nút và quan sát timestamp monotonic + loại cạnh.

LED driver: echo 0/1/2 > /dev/gw_led hoặc chương trình nhỏ ghi mode; quan sát LED GPIO27 sáng/tắt/nháy.

Relay driver: Chương trình nhỏ gọi ioctl(GW_RELAY_IOC_SET) với 4 relay; đo điện áp/nghe click relay. Kiểm tra EINVAL khi ID=0/5.

Display: Chương trình nhỏ mở /dev/spidev0.0, gửi chuỗi khởi tạo ST7789, fill màu đỏ/xanh/lá để xác nhận màu RGB565 đúng. Kiểm tra DC/RESET timing bằng oscilloscope hoặc logic analyzer nếu có.

10.2. Test chuyển Wi-Fi trên console (không qua app):

Từ shell: systemctl stop wpa_supplicant@wlan0, ip addr add 192.168.4.1/24 dev wlan0, systemctl start hostapd, systemctl start dnsmasq; kết nối điện thoại vào SSID, ping 192.168.4.1.

Ngược lại: systemctl stop hostapd dnsmasq, systemctl start wpa_supplicant@wlan0, dhclient -1 wlan0, wpa_cli status, ip -4 addr show wlan0.

Ghi lại thời gian từng bước để hiệu chỉnh timeout trong code (10s/20s có phù hợp không).

10.3. Test webserver bằng curl trước khi ghép:

curl -v http://192.168.4.1:8080/ (Soft AP) — nhận form HTML.

curl -v -d "ssid=test&password=12345678" http://192.168.4.1:8080/wifi-config — kiểm tra 200/409.

curl -v -d "state=on" http://192.168.4.1:8080/relay/1 — kiểm tra relay click + response.

curl -v -d "state=invalid" ... — kiểm tra 400.

curl -v --data-binary @bigfile ... — kiểm tra 413.

10.4. Test tích hợp:

Chạy gateway_app dưới systemd; dùng journalctl -u devlinux-gateway -f theo dõi log.

Test kịch bản: boot không có config → Soft AP; cấu hình qua web → Station; giữ nút 5s → Soft AP; mất Wi-Fi → reconnect.

Test shutdown: systemctl stop devlinux-gateway; đo thời gian thoát; kiểm tra không có FD leak (lsof -p <pid> trước khi thoát).

Test watchdog: tạm thời gây kẹt một worker (ví dụ thêm sleep(60) vào led_thread), quan sát main phát hiện stale sau 30s và shutdown.

Test TFT fault: ngắt dây MOSI hoặc SPI clock trong runtime; quan sát display_fault=true, LED SOS, gateway vẫn phục vụ HTTP.

11. Rủi ro em thấy khó nhất trong project này
Rủi ro lớn nhất là chuyển đổi ổn định giữa Soft AP và Station, đặc biệt khi Wi-Fi sai mật khẩu hoặc DHCP không cấp được IP; cần kiểm soát timeout, retry có backoff, dừng đúng các service và fallback về Soft AP. State machine wifi_fsm giúp kiểm soát thứ tự chuyển đổi và tránh xử lý chồng chéo. Phần driver GPIO interrupt và đồng bộ trạng thái giữa các thread cũng cần kiểm thử kỹ để tránh race condition; snapshot dùng chung system_take_snapshot() giúp giảm lỗi copy. Với màn hình ST7789, cần kiểm tra đúng trình tự khởi tạo, SPI mode, tốc độ clock, định dạng RGB565 và timing của các chân DC/RESET để tránh màn hình trắng hoặc hiển thị sai màu. Cuối cùng, việc đảm bảo shutdown êm (không leak FD/GPIO, không để zombie process Wi-Fi) đòi hỏi test kỹ với nhiều kịch bản SIGTERM/SIGINT.