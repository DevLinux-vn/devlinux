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
                           v                                         v
+======================================================================================+
|                         MAIN PROCESS (smarthome_gateway)                             |
|                                                                                      |
|  +-----------------------+          +----------------------------------------+       |
|  |      main thread      |          |              wifi_thread               |       |
|  | - Init mutex/cond/dev |          | - cond_wait(wifi_cond)                 |       |
|  | - Spawn/Join threads  |          |   (timedwait 300s khi ở Soft AP)       |       |
|  | - sigwait(SIGINT/TERM)|          | - Atomic đọc/ghi wifi.conf             |       |
|  +-----------+-----------+          | - run_cmd() fork+setpgid+execvp():     |       |
|              | init / shutdown      |   hostapd, dnsmasq, wpa_supplicant,    |       |
|              v                      |   dhclient (timeout + kill -pgid)      |       |
|  +----------------------------------+-------------------+--------------------+       |
|  |                  Shared State (app_state_t struct)                        |       |
|  |  - mode, prev_mode (INIT / OFFLINE / CONNECTING / STATION / SOFT_AP)      |       |
|  |  - ssid, psk, ip_addr, ap_ssid, pending_cmd, relay_state[4], running      |       |
|  |  [Đồng bộ duy nhất: state_mtx + wifi_cond + ui_cond — không IPC ngoài]    |       |
|  +------+---------------+---------------+-------------------------------+----+       |
|         ^               |               |                               ^            |
| signal  |   cond_wait   |   cond_wait   | signal(wifi_cond)             |            |
| wifi_   |   (ui_cond)   |   (ui_cond)   | / đọc mode & relay_state      v            |
| cond    |  <-broadcast  |  <-broadcast  |                    +----------+----------+ |
|  +------+-----+  +------+-----+  +------+-----+              |  webserver_thread   | |
|  | btn_thread |  | led_thread |  | tft_thread |              |  webserver_thread   | |
|  |(giữ >= 5s) |  | (3 chế độ) |  |(SSID/IP/AP)|              | (WiFi form +        | |
|  +------+-----+  +------+-----+  +------+-----+              |  4 Relays, :8080)   | |
+=========|===============|===============|====================+----------+----------+==+
          | poll/read()   | ioctl/write() | ioctl/write()                 | ioctl()
 Userspace|               |               |                               |
----------+---------------+---------------+-------------------------------+-------------
 Kernel   |               |               |                               |
          v               v               v                               v
   +------------+  +------------+  +-------------+                 +-------------+
   |/dev/gw_btn |  |/dev/gw_led |  | /dev/gw_tft |                 |/dev/gw_relay|
   |btn_driver.c|  |led_driver.c|  |tft_driver.c |                 |relay_driver |
   +------+-----+  +------+-----+  +------+------+                 +------+------+
          ^               |               |                               |
     GPIO IRQ        GPIO Output     SPI0 + DC/RST/BLK               4x GPIO Out
   (DT Overlay)     (DT Overlay)     (DT Overlay)                    (DT Overlay)
          |               v               v                               v
     [ Button ]        [ LED ]    [ TFT 1.54" ST7789 ]              [ 4x Relays ]
```

**Cơ chế giao tiếp (IPC):**
- Không sử dụng IPC ngoài process (không dùng named pipe/FIFO, Unix socket hay message queue ngoài tiến trình); toàn bộ giao tiếp giữa 5 worker thread diễn ra trong **1 tiến trình duy nhất** qua bộ nhớ chia sẻ `app_state_t` được bảo vệ bởi `state_mtx`, `wifi_cond` và `ui_cond` (riêng 1 self-pipe nội bộ `shutdown_pipe[2]` chỉ dùng để đánh thức `poll()` của `btn_thread` khi thoát chương trình).
- Trước khi `wifi_thread` gọi `fork()` trong `run_cmd()`, `state_mtx` **luôn đã được unlock**, và tiến trình con chỉ gọi hàm async-signal-safe `setpgid(0, 0)` + `execvp()` (hoặc `_exit(127)`), tuyệt đối không chạm vào `state_mtx`, `wifi_cond` hay `ui_cond`.

**Thứ tự khởi tạo (Startup):**
- `main` chặn `SIGINT`/`SIGTERM` bằng `pthread_sigmask(SIG_BLOCK, ...)` trước khi tạo thread (để mọi thread con thừa hưởng signal mask và chỉ `main` xử lý signal qua `sigwait()`) → tạo `shutdown_pipe[2]` → mở `/dev/gw_btn`, `/dev/gw_led`, `/dev/gw_relay`, `/dev/gw_tft` → khởi tạo `app_state_t`, `state_mtx`, `wifi_cond`, `ui_cond` → spawn **tuần tự**: `led_thread`, `tft_thread` (sẵn sàng hiển thị) → `wifi_thread` → `btn_thread` → `webserver_thread`.

**Shutdown Sequence & Resource Cleanup (7 bước tuần tự):**
Khi `systemd` gửi `SIGTERM` hoặc người dùng nhấn `Ctrl+C` (`SIGINT`), `main` nhận signal an toàn qua `sigwait()` (tránh gọi hàm không async-signal-safe như `pthread_mutex_lock()` bên trong async signal handler) và thực hiện đúng **7 bước tuần tự**:
1. **Đặt cờ dừng:** Khóa `state_mtx`, đặt `g_state.running = false`, mở khóa `state_mtx`.
2. **Đánh thức các thread chờ condition variable:** Gọi `pthread_cond_broadcast(&wifi_cond)` và `pthread_cond_broadcast(&ui_cond)` để `wifi_thread`, `led_thread`, `tft_thread` thoát khỏi `pthread_cond_wait()` / `pthread_cond_timedwait()`.
3. **Ngắt các lời gọi blocking I/O:**
   - Gọi **`shutdown(web_listen_fd, SHUT_RDWR)`** (trước khi `close()`) để `webserver_thread` lập tức thoát khỏi `accept()` blocking mà không bị treo.
   - Ghi 1 byte vào `shutdown_pipe[1]` để `btn_thread` (đang `poll()` trên `{btn_fd, shutdown_pipe[0]}`) thoát vòng chờ sạch sẽ mà không cần dùng `pthread_cancel()`.
4. **Join tuần tự toàn bộ 5 worker thread** theo thứ tự ngược lại với lúc khởi tạo (`webserver_thread` → `btn_thread` → `wifi_thread` → `led_thread` → `tft_thread`) bằng `pthread_join()` (có thể dùng `pthread_timedjoin_np()` timeout 5 giây làm lớp phòng hộ tránh treo vĩnh viễn nếu một thread gặp lỗi phần cứng).
5. **Đóng toàn bộ File Descriptor (Userspace):** Sau khi mọi worker thread đã kết thúc hoàn toàn (đảm bảo không còn thread nào dùng FD), lần lượt gọi `close(web_listen_fd)`, `close(btn_fd)`, `close(led_fd)`, `close(relay_fd)`, `close(tft_fd)`, `close(shutdown_pipe[0])`, `close(shutdown_pipe[1])`.
6. **Giải phóng tài nguyên phần cứng (Kernel-space trong `remove()` của cả 4 driver):** Khi unload module (`rmmod`) hoặc unbind thiết bị, hàm `remove()` của từng driver (`btn_driver`, `led_driver`, `relay_driver`, `tft_driver`) hủy IRQ (`devm_free_irq`), dừng đồng bộ mọi kernel timer (`del_timer_sync`), đưa LED và 4 relay về mức OFF an toàn, riêng `tft_driver` gửi lệnh `DISPOFF`/`SLPIN` và tắt đèn nền (`BLK=0`), hủy device node (`device_destroy`, `class_destroy`, `cdev_del`, `unregister_chrdev_region`), và giải phóng toàn bộ GPIO descriptor (bao gồm `DC`/`RST`/`BLK` của TFT — các chân lấy bằng `devm_gpiod_get*` tự động được kernel thu hồi tương đương `gpiod_put()` / `gpiod_put_array()` qua cơ chế `devres`).
7. **Hủy đồng bộ:** Gọi `pthread_cond_destroy(&wifi_cond)`, `pthread_cond_destroy(&ui_cond)`, `pthread_mutex_destroy(&state_mtx)`.

```c
/* Shutdown sequence trong main thread sau khi sigwait(&sigset, &sig) trả về */
static void gateway_shutdown(void) {
    pthread_mutex_lock(&state_mtx);
    g_state.running = false;
    pthread_mutex_unlock(&state_mtx);

    /* 1. Đánh thức wifi_thread, led_thread, tft_thread */
    pthread_cond_broadcast(&wifi_cond);
    pthread_cond_broadcast(&ui_cond);

    /* 2. Thoát accept() của webserver_thread và poll() của btn_thread */
    if (web_listen_fd >= 0) {
        shutdown(web_listen_fd, SHUT_RDWR);
    }
    if (shutdown_pipe[1] >= 0) {
        uint8_t wake = 1;
        (void)write(shutdown_pipe[1], &wake, sizeof(wake));
    }

    /* 3. Join tuần tự từng thread theo thứ tự ngược lúc khởi tạo */
    pthread_join(tid_web, NULL);
    pthread_join(tid_btn, NULL);
    pthread_join(tid_wifi, NULL);
    pthread_join(tid_led, NULL);
    pthread_join(tid_tft, NULL);

    /* 4. Đóng toàn bộ FD khi đã chắc chắn không còn thread sử dụng */
    close_if_valid(&web_listen_fd);
    close_if_valid(&btn_fd);
    close_if_valid(&led_fd);
    close_if_valid(&relay_fd);
    close_if_valid(&tft_fd);
    close_if_valid(&shutdown_pipe[0]);
    close_if_valid(&shutdown_pipe[1]);

    /* 5. Hủy condvar và mutex */
    pthread_cond_destroy(&wifi_cond);
    pthread_cond_destroy(&ui_cond);
    pthread_mutex_destroy(&state_mtx);
}
```

## 2. Danh sách Process/Thread (bắt buộc, liệt kê từng cái cụ thể)

Chương trình chạy dưới dạng **1 tiến trình chính** (`smarthome_gateway`) được quản lý bởi **`systemd`** (`devlinux-gateway.service` với `Restart=always`, `RestartSec=3`, `After=network.target`, `WantedBy=multi-user.target` để tự khởi động cùng hệ thống và tự restart khi crash/`kill -9`). Bên trong tiến trình gồm `main` và 5 worker thread:

| Tên | Loại (process/thread) | Vai trò | Tạo lúc nào | Kết thúc lúc nào | Giao tiếp với ai — qua kênh gì |
|---|---|---|---|---|---|
| `main` | process (main thread) | Khởi tạo `app_state_t`/mutex/cond, mở các device node, spawn 5 worker thread, chờ signal `SIGINT`/`SIGTERM` để shutdown an toàn | Khi `systemd` khởi chạy service lúc boot | Khi nhận `SIGTERM`/`SIGINT`, sau khi đặt `running = false`, đánh thức và `pthread_join()` hết các thread | Giao tiếp với `systemd` (signal); khởi tạo `app_state_t` dùng chung cho toàn bộ thread |
| `btn_thread` | thread | `poll()` trên `{/dev/gw_btn, shutdown_pipe[0]}` và `read()` sự kiện nhấn giữ nút ≥ 5s; khi có sự kiện thì kích hoạt chuyển sang Soft AP | Lúc `main` khởi tạo | Khi `running == false` và nhận tín hiệu đánh thức qua `shutdown_pipe[0]` | Đọc từ `btn_driver` (`/dev/gw_btn`); ghi `pending_cmd.type = CMD_ENTER_AP` vào `app_state_t` (qua `state_mtx`) và signal `wifi_cond` tới `wifi_thread` |
| `wifi_thread` | thread | Quản lý state machine WiFi: lúc khởi động đọc file cấu hình để tự kết nối lại; nhận lệnh từ `wifi_cond` (hoặc `timedwait` 300s khi ở Soft AP) để chuyển đổi Soft AP ↔ Station qua `run_cmd()` (`fork()+execvp()` với timeout); theo dõi kết nối & fallback về Soft AP nếu sai password | Lúc `main` khởi tạo | Khi `running == false` và được đánh thức qua `wifi_cond` | Nhận `pending_cmd` từ `btn_thread` và `webserver_thread` qua `app_state_t` + `wifi_cond`; cập nhật `mode`/`ssid`/`ip_addr` và broadcast `ui_cond` tới `led_thread` & `tft_thread`; đọc/ghi file `/etc/gateway/wifi.conf` và `/etc/wpa_supplicant/wpa_supplicant.conf` |
| `led_thread` | thread | Theo dõi `mode` trong `app_state_t` (chờ `ui_cond`), ánh xạ realtime xuống `/dev/gw_led`: `MODE_OFFLINE`/`MODE_SOFT_AP` → `LED_OFF`, `MODE_CONNECTING` → `LED_BLINK_500MS`, `MODE_STATION` → `LED_ON` | Lúc `main` khởi tạo | Khi `running == false` và được đánh thức qua `ui_cond` | Đọc `mode` từ `app_state_t` (qua `state_mtx` + `ui_cond`); gửi `ioctl()`/`write()` tới `led_driver` (`/dev/gw_led`) |
| `tft_thread` | thread | Theo dõi `mode`, `ssid`, `ip_addr`, `ap_ssid` trong `app_state_t` (chờ `ui_cond`), vẽ giao diện 240×240 RGB565 trên màn hình TFT 1.54" SPI ST7789 tương ứng 2 chế độ Station (SSID + IP) và Soft AP (AP SSID + IP `192.168.4.1:8080`) | Lúc `main` khởi tạo | Khi `running == false` và được đánh thức qua `ui_cond` | Đọc `mode`, `ssid`, `ip_addr`, `ap_ssid` từ `app_state_t` (qua `state_mtx` + `ui_cond`); ghi framebuffer RGB565 và `ioctl()` xuống `tft_driver` (`/dev/gw_tft`) |
| `webserver_thread` | thread | Lắng nghe socket TCP (port `8080`, `accept` blocking); phục vụ trang nhập WiFi khi ở Soft AP và trang điều khiển 4 relay khi ở Station (không gọi lệnh hệ thống) | Lúc `main` khởi tạo | Khi `running == false` (đóng listening socket để thoát `accept`) | Đọc `mode`, `relay_state[4]` từ `app_state_t`; ghi `pending_cmd` (`CMD_CONNECT_STA`, `ssid`, `psk`) + signal `wifi_cond` tới `wifi_thread`; gọi `ioctl()` tới `relay_driver` (`/dev/gw_relay`) và cập nhật `relay_state[4]` |

**Chi tiết dữ liệu dùng chung mỗi thread đọc/ghi (đối chiếu Mục 7):**
- `main`: **Ghi** khởi tạo toàn bộ `app_state_t`, **Ghi** `running = false` khi shutdown.
- `btn_thread`: **Đọc** `running`, `mode`; **Ghi** `pending_cmd.type = CMD_ENTER_AP`.
- `wifi_thread`: **Đọc** `running`, `pending_cmd`, `prev_mode`; **Ghi** `mode`, `prev_mode`, `ssid`, `psk`, `ip_addr`, `ap_ssid`, `pending_cmd.type = CMD_NONE`.
- `led_thread`: **Đọc** `running`, `mode`.
- `tft_thread`: **Đọc** `running`, `mode`, `ssid`, `ip_addr`, `ap_ssid`.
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

## 3. Resource Mapping — GPIO / SPI

Mapping chân dự kiến trên **Raspberry Pi 3 Model B (BCM2837, header 40-pin J8)** — sử dụng `SPI0` cho màn hình **TFT 1.54" SPI ST7789 (240×240, RGB565)**, tránh xung đột UART `GPIO14/15` và giữ trống `I2C1` (`GPIO2/3`) để dự phòng mở rộng. Toàn bộ chân GPIO và thiết bị SPI không hardcode trong driver mà lấy qua Device Tree overlay (`compatible = "brcm,bcm2837", "brcm,bcm2835"`) thông qua `gpiod` API (`devm_gpiod_get*`) và `spi_driver`:

| Thiết bị | GPIO pin (dự kiến) | Cách khai báo | Ghi chú |
|---|---|---|---|
| Nút nhấn Smart Config | BCM `GPIO5` (Pin 29) | Device Tree overlay (`devicetree/gw-devices-overlay.dts`) | Input, pull-up nội (`GPIO_ACTIVE_LOW`), kích hoạt ngắt 2 cạnh (rising/falling) |
| LED trạng thái | BCM `GPIO6` (Pin 31) | Device Tree overlay (`devicetree/gw-devices-overlay.dts`) | Output (`GPIO_ACTIVE_HIGH`), mắc nối tiếp điện trở hạn dòng 220Ω–330Ω |
| Relay 1 | BCM `GPIO17` (Pin 11) | Device Tree overlay (`devicetree/gw-devices-overlay.dts`) | Output (`relay-gpios` index 0), khởi tạo mặc định OFF |
| Relay 2 | BCM `GPIO27` (Pin 13) | Device Tree overlay (`devicetree/gw-devices-overlay.dts`) | Output (`relay-gpios` index 1), khởi tạo mặc định OFF |
| Relay 3 | BCM `GPIO22` (Pin 15) | Device Tree overlay (`devicetree/gw-devices-overlay.dts`) | Output (`relay-gpios` index 2), khởi tạo mặc định OFF |
| Relay 4 | BCM `GPIO23` (Pin 16) | Device Tree overlay (`devicetree/gw-devices-overlay.dts`) | Output (`relay-gpios` index 3), khởi tạo mặc định OFF |
| TFT 1.54" ST7789 (SPI0) | `GPIO10` (`SPI0_MOSI` / SDA, Pin 19), `GPIO11` (`SPI0_SCLK` / SCL, Pin 23), `GPIO8` (`SPI0_CE0` / CS, Pin 24) | Bật `spi0` (`dtparam=spi=on`), node `st7789@0` dưới `&spi0` (`devicetree/gw-devices-overlay.dts`) | 240×240 RGB565, tần số tối đa `32 MHz`; `GPIO8` dùng cho module 8-pin có CS (nếu module 7-pin không có chân CS thì bỏ CS và cấu hình SPI Mode 3 `CPOL=1, CPHA=1`) |
| TFT DC (Data/Command) | BCM `GPIO24` (Pin 18) | Device Tree overlay (`dc-gpios` trong `st7789@0`) | Output (`GPIO_ACTIVE_HIGH`): `0` = command, `1` = data |
| TFT RST (Reset) | BCM `GPIO25` (Pin 22) | Device Tree overlay (`reset-gpios` trong `st7789@0`) | Output (`GPIO_ACTIVE_LOW`): xung reset cứng khi khởi tạo / phục hồi lỗi |
| TFT BLK (Backlight) | BCM `GPIO18` (Pin 12) | Device Tree overlay (`blk-gpios` trong `st7789@0`) | Output (`GPIO_ACTIVE_HIGH`, mặc định ON; có thể nối 3.3V nếu không cần điều khiển tắt/mở đèn nền) |

## 4. Thiết kế từng driver char device

Gồm **4 driver** ký tự (Character Device): 3 **Platform Driver** GPIO cho nút nhấn/LED/relay và **1 SPI Driver** (`tft_driver.c`) cho màn hình TFT 1.54" ST7789 — toàn bộ đều nhận tài nguyên GPIO/SPI từ Device Tree overlay trong `probe()` và giải phóng sạch trong `remove()`.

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
  + read(): chặn bằng `wait_event_interruptible(btn_wq, long_press_event != 0 || removing)`. Khi có sự kiện,
    reset cờ và trả về userspace 1 byte/event code (VD: `BTN_EVENT_SMARTCONFIG = 1`).
  + poll(): dùng `poll_wait(filp, &btn_wq, wait)` trả `EPOLLIN` khi có sự kiện, giúp `btn_thread` chờ song song
    với `shutdown_pipe[0]` để thoát sạch khi shutdown.
  + write() / ioctl(): `write()` trả `-EINVAL`; `ioctl()` hỗ trợ `BTN_IOC_GET_STATE` để kiểm thử.
- Cleanup trong `remove()`: đặt `removing = true` dưới `spinlock`, gọi `devm_free_irq()`, `del_timer_sync()`
  cho cả `debounce_timer` và `hold_timer`, `wake_up_interruptible_all(&btn_wq)`, hủy char device (`device_destroy`,
  `class_destroy`, `cdev_del`, `unregister_chrdev_region`); GPIO tự động giải phóng qua `devm_gpiod_get()` (`gpiod_put()`).

2. Driver LED trạng thái — led_driver.c (/dev/gw_led)
- Cơ chế nháy 500ms: dùng kernel `timer_list` (`blink_timer`) trong driver để đảo mức LED mỗi 250ms
  (chu kỳ 500ms: 250ms ON / 250ms OFF), giúp nhịp nháy chính xác và userspace không phải loop sleep.
- Hỗ trợ 3 chế độ (enum): `LED_OFF = 0`, `LED_ON = 1`, `LED_BLINK_500MS = 2`.
  Ánh xạ trạng thái WiFi: `MODE_OFFLINE` / `MODE_SOFT_AP` -> `LED_OFF`; `MODE_CONNECTING` -> `LED_BLINK_500MS`;
  `MODE_STATION` -> `LED_ON`.
- File operations:
  + open() / release(): cấp quyền truy cập device, bảo vệ bằng `mutex` nội bộ trong driver.
  + ioctl():
      * `LED_IOC_SET_MODE`: nhận mode (0/1/2).
        - `LED_OFF`: hủy `blink_timer` (`del_timer_sync`), `gpiod_set_value(led_gpiod, 0)`.
        - `LED_ON`: hủy `blink_timer` (`del_timer_sync`), `gpiod_set_value(led_gpiod, 1)`.
        - `LED_BLINK_500MS`: bật `blink_timer` chu kỳ 250ms/nửa chu kỳ.
      * `LED_IOC_GET_MODE`: trả về mode hiện tại của LED.
  + write(): hỗ trợ ghi chuỗi `"0"`, `"1"`, `"2"` (tiện test nhanh bằng `echo` từ shell).
  + read(): trả về chuỗi mode hiện tại (`"0\n"`, `"1\n"`, `"2\n"`).
- Cleanup trong `remove()`: đặt `removing = true`, gọi `del_timer_sync(&blink_timer)`, tắt LED (`gpiod_set_value(0)`),
  hủy char device (`device_destroy`, `class_destroy`, `cdev_del`, `unregister_chrdev_region`), `mutex_destroy()`;
  GPIO tự động giải phóng qua `devm_gpiod_get()` (`gpiod_put()`).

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
- Cleanup trong `remove()`: tắt an toàn cả 4 relay về OFF, hủy char device (`device_destroy`, `class_destroy`,
  `cdev_del`, `unregister_chrdev_region`), `mutex_destroy()`; 4 chân GPIO tự động giải phóng qua `devm_gpiod_get_array()`
  (`gpiod_put_array()`).

4. Driver màn hình TFT 1.54" SPI ST7789 — tft_driver.c (/dev/gw_tft)
- Kiến trúc: `struct spi_driver` khớp `compatible = "devlinux,gw-st7789"` dưới node `&spi0` trong DT overlay;
  lấy `dc-gpios`, `reset-gpios`, `blk-gpios` bằng `devm_gpiod_get*()`. Bảo vệ truy cập SPI/GPIO bằng `struct mutex`.
- Khởi tạo trong `probe()`:
  + Reset cứng màn hình qua `RST` (kéo active 20ms -> release, chờ 120ms).
  + Gửi chuỗi lệnh khởi tạo ST7789 qua `spi_sync()`: `SWRESET` (0x01) -> `SLPOUT` (0x11) -> `COLMOD` (0x3A = 0x55, RGB565)
    -> `MADCTL` (0x36, hướng hiển thị) -> `INVON` (0x21) -> `DISPON` (0x29).
  + Bật đèn nền `BLK = 1` và đăng ký char device `/dev/gw_tft`.
- File operations:
  + open() / release(): mở/đóng thiết bị.
  + write(): nhận framebuffer RGB565 từ userspace (`240×240×2 = 115200` bytes), gửi cửa sổ `CASET` (0x2A),
    `RASET` (0x2B), `RAMWR` (0x2C) rồi truyền dữ liệu theo từng chunk 4096 bytes qua `spi_sync()` (tránh vượt giới hạn
    buffer SPI kernel). Trả về số byte đã ghi hoặc mã lỗi âm nếu truyền SPI thất bại.
  + ioctl():
      * `TFT_IOC_CLEAR`: xóa toàn màn hình theo màu RGB565 16-bit truyền từ userspace.
      * `TFT_IOC_SET_BACKLIGHT`: bật/tắt đèn nền `BLK` (0 = OFF, 1 = ON).
      * `TFT_IOC_RESET`: reset cứng và chạy lại chuỗi khởi tạo ST7789 để phục hồi khi lỗi truyền/lỏng dây.
- Cleanup trong `remove()`: gửi `DISPOFF` (0x28) và `SLPIN` (0x10), tắt `BLK` (`gpiod_set_value(0)`),
  hủy char device (`device_destroy`, `class_destroy`, `cdev_del`, `unregister_chrdev_region`), `mutex_destroy()`;
  các GPIO `DC`/`RST`/`BLK` tự động giải phóng qua `devm_gpiod_get*()` (`gpiod_put()`).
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
   - `wifi_thread` kiểm tra xem đã có kết nối WiFi sẵn trên `wlan0` chưa (`wpa_cli -i wlan0 status` có `wpa_state=COMPLETED` và có IPv4). Nếu có sẵn → đặt `mode = MODE_STATION`, cập nhật `ssid`/`ip_addr`, broadcast `ui_cond` (LED sáng ngay, TFT ST7789 hiển thị SSID + IP).
   - Nếu chưa có kết nối nhưng tồn tại file cấu hình đã lưu (`/etc/gateway/wifi.conf`) → chuyển sang bước kết nối Station (bước 6) ngay mà không cần vào Soft AP.
   - Nếu chưa có file cấu hình → đặt `mode = MODE_OFFLINE`, broadcast `ui_cond` (LED tắt).
2. **Kích hoạt Smart Config (`Station/Offline → Soft AP`):**
   - Người dùng nhấn giữ nút Smart Config ≥ 5 giây → `btn_driver` đánh thức `btn_thread`.
   - `btn_thread` khóa `state_mtx`, đặt `pending_cmd.type = CMD_ENTER_AP`, signal `wifi_cond`.
3. **Chuyển `wlan0` sang chế độ Soft AP:**
   - `wifi_thread` nhận `CMD_ENTER_AP`, lưu `prev_mode = mode`, đặt `mode = MODE_SOFT_AP`, broadcast `ui_cond` (LED tắt, TFT ST7789 hiển thị tên mạng `DevLinux_GW_<device_id>` và IP `192.168.4.1:8080`).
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
   - **Nếu thành công:** lưu chính thức vào `/etc/gateway/wifi.conf`, cập nhật `ssid`/`ip_addr`, đặt `mode = MODE_STATION`, broadcast `ui_cond` (**LED sáng liên tục**, **TFT ST7789 hiển thị SSID + IP mới**).

**Cách chuyển đổi `hostapd` ↔ `wpa_supplicant` & hàm wrapper `run_cmd()` (chống treo & chống zombie):**
Mọi lệnh hệ thống đều do `wifi_thread` gọi qua hàm wrapper **`int run_cmd(char *const argv[], int timeout_sec)`** sử dụng `fork()` + `setpgid()` + `execvp()` (không dùng `system()` để kiểm soát chính xác exit code và tránh hoàn toàn shell injection khi SSID/password chứa ký tự đặc biệt):
- `fork()`: tiến trình con lập tức gọi **`setpgid(0, 0)`** để tách thành process group riêng (`pgid == pid`) rồi gọi `execvp(argv[0], argv)`; nếu `execvp` thất bại gọi `_exit(127)`.
- Tiến trình cha theo dõi bằng **vòng lặp `waitpid(pid, &status, WNOHANG)`** (mỗi vòng ngủ 50ms, so sánh với mốc `clock_gettime(CLOCK_MONOTONIC)`) đến tối đa `timeout_sec` (`10s` cho `systemctl`/`ip`, `20s` cho `dhclient`) để không bao giờ bỏ lỡ exit code.
- Nếu quá `timeout_sec`: gửi **`kill(-pid, SIGTERM)`** tới toàn bộ process group (bao gồm cả subprocess do tiến trình con sinh ra như `dhclient-script`), tiếp tục vòng `waitpid(pid, &status, WNOHANG)` trong 1 giây; nếu vẫn chưa thoát thì gửi **`kill(-pid, SIGKILL)`** để cascade ngắt toàn bộ cây subprocess; cuối cùng luôn gọi `waitpid(pid, &status, 0)` để thu dọn triệt để → **không bao giờ treo vô hạn và không để lại zombie process** (không cài `SIGCHLD` handler chung hay `SIG_IGN` để tránh tranh chấp với `waitpid`).
- Kiểm tra exit code chính xác: `WIFEXITED(status) ? WEXITSTATUS(status) : -1`.

**Ghi file cấu hình an toàn (`safe_write_config()`) & sinh `wpa_supplicant.conf` chống injection:**
- Mọi thao tác ghi `/etc/gateway/wifi.conf` và `/etc/wpa_supplicant/wpa_supplicant.conf` dùng helper **atomic write** với quyền `0600` (bảo vệ mật khẩu WiFi):
```c
static int safe_write_config(const char *path, const char *content, size_t len) {
    char tmp_path[256];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -1;
    if (write_all(fd, content, len) < 0 || fsync(fd) < 0) {
        close(fd);
        unlink(tmp_path);
        return -1;
    }
    if (close(fd) < 0 || rename(tmp_path, path) < 0) {
        unlink(tmp_path);
        return -1;
    }
    fsync_parent_dir(path); /* fsync() thư mục chứa file + sync() đảm bảo commit metadata */
    sync();
    return 0;
}
```
- **Sinh `/etc/wpa_supplicant/wpa_supplicant.conf` an toàn:**
  - Nếu WiFi có mật khẩu (`8 <= strlen(psk) <= 63`): gọi trực tiếp **`wpa_passphrase`** qua `fork()+execvp()` với `argv = {"wpa_passphrase", ssid, psk, NULL}` (không qua shell, không ghép chuỗi lệnh) và đọc stdout qua pipe để lấy block `network={...}` có sẵn PSK dạng hex 256-bit (không lưu plaintext password), sau đó ghi bằng `safe_write_config()`.
  - Nếu WiFi mở (`psk` rỗng): escape nghiêm ngặt ký tự `\` thành `\\` và `"` thành `\"` trong `ssid`, ghi block `network={ ssid="<escaped>" key_mgmt=NONE }` bằng `safe_write_config()`.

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
  4. Ghi cấu hình mới vào `/etc/wpa_supplicant/wpa_supplicant.conf` (qua `wpa_passphrase` + `safe_write_config()`)
  5. `systemctl start wpa_supplicant@wlan0`
  6. `dhclient wlan0` (`timeout_sec = 20`)

**Xử lý khi kết nối wifi thất bại (sai password / AP không tồn tại):**
- Nếu sau **20 giây** `wpa_cli status` không đạt `wpa_state=COMPLETED` (hoặc thấy `WRONG_KEY`/không nhận được IP):
  1. Dừng `wpa_supplicant@wlan0`, không ghi đè file cấu hình WiFi hợp lệ cũ (nếu đang test cấu hình mới).
  2. Tự động chuyển ngược lại chế độ **Soft AP** (gọi lại quy trình Station → Soft AP), đặt `mode = MODE_SOFT_AP`, broadcast `ui_cond` (LED tắt, TFT ST7789 hiện lại SSID Soft AP) để người dùng kết nối lại và nhập lại mật khẩu.
  3. Ghi log lỗi chi tiết (lý do timeout/sai mật khẩu) ra `stderr`/journald.

**Timeout tự thoát Soft AP (`P1-N1`, 5 phút = 300s):**
- Khi ở `MODE_SOFT_AP`, `wifi_thread` chờ lệnh qua `pthread_cond_timedwait(&wifi_cond, &state_mtx, &deadline)` với `deadline = now + 300s` (dùng `CLOCK_MONOTONIC` qua `pthread_condattr_setclock`, reset lại deadline khi người dùng tương tác HTTP nếu cần).
- Nếu hết 5 phút mà không nhận được `POST /wifi-config` (`ETIMEDOUT` → xử lý như `CMD_AP_TIMEOUT`), `wifi_thread` tự động tắt `dnsmasq`/`hostapd` và khôi phục trạng thái trước đó: nếu tồn tại `/etc/gateway/wifi.conf` hợp lệ thì chuyển sang `MODE_CONNECTING` để kết nối lại WiFi cũ, ngược lại chuyển về `MODE_OFFLINE`.
- *Kịch bản test manual kiểm chứng `P1-N1`:* Nhấn giữ nút ≥ 5s để vào Soft AP → không gửi `POST /wifi-config` → chờ đủ 300s (hoặc chạy binary với cờ `--ap-timeout 30` khi kiểm thử nhanh) → xác nhận qua CLI `systemctl is-active hostapd dnsmasq` trả `inactive`, log `journalctl` ghi nhận `AP timeout`, và gateway tự quay về `MODE_STATION` (nếu có `/etc/gateway/wifi.conf`) hoặc `MODE_OFFLINE` (LED tắt).

## 6. Thiết kế Webserver

- **Giao thức & Quản lý bộ nhớ/FD kết nối:** Tự viết **HTTP/1.1 thô qua TCP socket thuần** (`socket`, `setsockopt(SO_REUSEADDR)`, `bind`, `listen`, `accept`, `recv`, `send`, `close`), lắng nghe trên `0.0.0.0:8080`, đặt cả `SO_RCVTIMEO = 5s` và `SO_SNDTIMEO = 5s` tránh client treo socket mãi. Không dùng framework web ngoài; HTML của 2 trang được nhúng trực tiếp dạng hằng chuỗi C. Mỗi kết nối dùng **buffer cố định trên stack** (`char req_buf[4096]`, không `malloc()` theo từng request) và luôn đóng `client_fd` tại một nhãn thoát duy nhất (`cleanup: close(client_fd);`) ở mọi nhánh thành công/lỗi → **không memory leak, không rò rỉ FD từ connection cũ**.
- **Parser HTTP & validate URL-decode chặt chẽ:**
  - Tách request line lấy `METHOD` và `PATH`.
  - Với `POST`: tìm header `Content-Length` (không phân biệt hoa/thường), parse số nguyên nghiêm ngặt: nếu `Content-Length > 4096` trả về **`413 Payload Too Large`**; nếu âm hoặc sai định dạng trả về **`400 Bad Request`**. Đọc vòng lặp cho đủ số byte body; parse `application/x-www-form-urlencoded` (tách từng cặp theo `&`, mỗi cặp phải có đúng 1 dấu `=` phân tách `key` và `value`; nếu xuất hiện `=` dư chưa encode trong phần giá trị hoặc cặp rỗng/trùng khóa → từ chối **`400 Bad Request`**).
  - Trong `url_decode()`: khi gặp ký tự `%`, bắt buộc còn ít nhất 2 ký tự tiếp theo và cả 2 đều thỏa `isxdigit()`; nếu gặp `%GG`, `%0` cụt ở cuối chuỗi, ký tự `&`/`=`/`%` thô sai cú pháp, hoặc byte sau decode là ký tự điều khiển (`\0`, `\r`, `\n`, `< 0x20`, `0x7F`) → từ chối ngay với **`400 Bad Request`**.
  - Với `POST /wifi-config`: bắt buộc body phải chứa **đủ cả 2 khóa `ssid` và `password`** (`found_ssid && found_psk`; nếu thiếu bất kỳ khóa nào → trả ngay **`400 Bad Request`**; cho phép giá trị `password=` rỗng với WiFi mở nhưng không chấp nhận thiếu hoàn toàn khóa `password`).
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
| `mode`, `prev_mode` (`INIT`, `OFFLINE`, `CONNECTING`, `STATION`, `SOFT_AP`) | `wifi_thread` (W), `main` (W), `btn_thread` (R), `led_thread` (R), `tft_thread` (R), `webserver_thread` (R) | `pthread_mutex_t state_mtx` + `pthread_cond_t ui_cond` (broadcast khi `mode` đổi) |
| `ssid`, `psk`, `ip_addr`, `ap_ssid` | `wifi_thread` (W), `tft_thread` (R), `webserver_thread` (R) | `state_mtx` + `ui_cond` (broadcast khi `ssid`/`ip_addr` đổi); `tft_thread` copy bản sao local trong vùng khóa rồi mới unlock và ghi SPI xuống TFT ST7789 |
| `pending_cmd` (`type`, `ssid[33]`, `psk[64]`) | `btn_thread` (W), `webserver_thread` (W), `wifi_thread` (R/W) | `state_mtx` + `pthread_cond_t wifi_cond` (signal để đánh thức `wifi_thread`); `wifi_thread` copy sang biến local, reset `type = CMD_NONE` rồi unlock ngay trước khi chạy `run_cmd()` |
| `relay_state[4]` | `main` (W lúc init), `webserver_thread` (R/W) | `state_mtx` (bảo vệ nhất quán nếu mở rộng TFT ST7789 hiển thị thêm trạng thái relay) |
| `running` (cờ thoát chương trình) | `main` (W khi nhận `SIGINT`/`SIGTERM`), tất cả worker thread (R) | `state_mtx` + broadcast cả `wifi_cond` và `ui_cond` khi `running = false` |
| Trạng thái phần cứng bên trong kernel (`btn_driver`, `led_driver`, `relay_driver`, `tft_driver`) | Interrupt handler / Kernel timer vs `read`/`write`/`ioctl` | `spinlock_t` (cho phần chia sẻ với IRQ/timer ở `btn_driver`, `led_driver`) và `struct mutex` (cho `ioctl`/`write` ở `relay_driver`, `led_driver`, `tft_driver`) |

**Quy tắc tránh Deadlock & giữ lock ngắn:**
- Chỉ có **1 mutex chính (`state_mtx`)** ở userspace → không tồn tại vòng chờ lock (lock ordering violation).
- **Tuyệt đối không giữ `state_mtx` khi thực hiện I/O chậm** (`run_cmd()`, `accept()`, `recv()`, ghi SPI TFT ST7789, `read()` blocking `/dev/gw_btn`): luôn **lock → copy/cập nhật dữ liệu nhanh → unlock → rồi mới thực thi I/O**.

**Pseudo-code mẫu thứ tự Lock / Unlock:**
```c
/* 1. btn_thread (producer): dùng poll() trên {btn_fd, shutdown_pipe[0]}, không giữ lock khi chờ */
struct pollfd pfds[2] = { { .fd = btn_fd, .events = POLLIN }, { .fd = shutdown_pipe[0], .events = POLLIN } };
if (poll(pfds, 2, -1) > 0 && (pfds[0].revents & POLLIN)) {
    uint8_t ev = 0;
    if (read(btn_fd, &ev, sizeof(ev)) == sizeof(ev) && ev == BTN_EVENT_SMARTCONFIG) {
        pthread_mutex_lock(&state_mtx);
        if (g_state.mode != MODE_SOFT_AP) {
            g_state.pending_cmd.type = CMD_ENTER_AP;
            pthread_cond_signal(&wifi_cond);
        }
        pthread_mutex_unlock(&state_mtx);
    }
}

/* 2. tft_thread (consumer copy-then-I/O): copy ra biến stack trước khi ghi SPI */
pthread_mutex_lock(&state_mtx);
while (g_state.running && !is_tft_dirty(&g_state, &last_drawn)) {
    pthread_cond_wait(&ui_cond, &state_mtx);
}
if (!g_state.running) { pthread_mutex_unlock(&state_mtx); break; }
sys_mode_t local_mode = g_state.mode;
char local_ssid[33], local_ip[16], local_ap_ssid[33];
memcpy(local_ssid, g_state.ssid, sizeof(local_ssid));
memcpy(local_ip, g_state.ip_addr, sizeof(local_ip));
memcpy(local_ap_ssid, g_state.ap_ssid, sizeof(local_ap_ssid));
pthread_mutex_unlock(&state_mtx);
if (tft_render(tft_fd, local_mode, local_ssid, local_ip, local_ap_ssid) < 0) {
    perror("tft_render"); /* lỗi SPI tạm thời: ghi log, bỏ qua khung hình, không crash */
}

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
| Sai password wifi khi Smart Config | `wifi_thread` chờ tối đa 20s kiểm tra `wpa_cli status`; nếu không đạt `COMPLETED`/không có IP → dừng `wpa_supplicant@wlan0`, không lưu cấu hình sai, tự quay lại chế độ **Soft AP** (LED tắt, TFT ST7789 hiện lại AP SSID) để người dùng nhập lại |
| Mất điện giữa lúc đang ghi file cấu hình wifi | Dùng hàm `safe_write_config()` (Mục 5): ghi file tạm (`/etc/gateway/wifi.conf.tmp`, mode `0600`), gọi `fsync(fd)` → `close(fd)` → `rename()` đè lên file chính → `fsync()` thư mục chứa file + `sync()`; tránh file bị cắt cụt (corrupt) khi sập nguồn đột ngột |
| Webserver nhận request không hợp lệ hoặc client ngắt đột ngột | Kiểm tra `Content-Length > 4096` trả **`413 Payload Too Large`**, đặt `SO_RCVTIMEO = 5s` & `SO_SNDTIMEO = 5s` chống slowloris; từ chối URL-decode lỗi (`%GG`, `%0` cụt, `=`/`&`/`%` thô chưa encode), thiếu khóa bắt buộc `ssid` hoặc `password` (hoặc khóa trùng), ký tự điều khiển `\r\n`/`\0`, `SSID` rỗng/`> 32` byte, `PSK` khác rỗng ngoài `8..63` byte, hoặc `relay id` ngoài `1..4` bằng **`400 Bad Request`**; sai path/method trả `404`/`405`. Dùng buffer cố định trên stack (không `malloc()`) và luôn `close(client_fd)` ở mọi nhánh thoát → không leak RAM/FD |
| Ở chế độ Soft AP quá lâu không ai cấu hình (5 phút) | `pthread_cond_timedwait` hết hạn (300s) → tự động tắt `dnsmasq`/`hostapd`, khôi phục kết nối từ `/etc/gateway/wifi.conf` nếu có hoặc chuyển về `MODE_OFFLINE` (`P1-N1`, có kịch bản test CLI ở Mục 5) |
| Lệnh hệ thống (`dhclient`, `systemctl`) bị treo hoặc sinh subprocess con | `run_cmd(argv, timeout_sec)` gọi `setpgid(0, 0)` ở tiến trình con, theo dõi bằng vòng lặp `waitpid(pid, &status, WNOHANG)` (50ms/lần); khi quá timeout gửi `kill(-pid, SIGTERM)` → chờ 1s → `kill(-pid, SIGKILL)` (cascade ngắt toàn bộ cây subprocess) → `waitpid(pid, &status, 0)` thu dọn sạch, không treo và không sinh zombie process |
| Nhấn giữ nút trong lúc relay đang bật | Nút nhấn chỉ kích hoạt chuyển chế độ WiFi (`CMD_ENTER_AP`), **không tự reset hay làm sai lệch trạng thái 4 relay đang bật** (driver nút nhấn và driver relay độc lập nhau; trong lúc ở Soft AP web không hiện trang relay, khi kết nối lại Station web hiển thị đúng trạng thái thực tế đọc từ `relay_state`/driver) |
| Nhấn giữ nút khi đã ở chế độ Soft AP hoặc đang kết nối WiFi | Nếu đang ở `MODE_SOFT_AP` thì bỏ qua `CMD_ENTER_AP` (tránh restart `hostapd`/`dnsmasq` vô ích). Nếu đang ở `MODE_CONNECTING`, cho phép hủy quá trình kết nối đang treo và chuyển ngay về Soft AP |
| SSID/Password chứa ký tự đặc biệt (`&`, `%`, `=`, `"`, `\`, khoảng trắng) | Webserver URL-decode đúng `%XX` và `+`; khi ghi `wpa_supplicant.conf` gọi trực tiếp `wpa_passphrase` qua `fork()+execvp()` (không qua shell) cho WPA2-PSK, hoặc escape `"`/`\` cho WiFi mở, sau đó ghi bằng `safe_write_config()` |
| Tiến trình nhận `SIGTERM`/`SIGINT` hoặc bị `kill -9` | Khi `SIGTERM`/`SIGINT`: `main` bắt qua `sigwait()`, thực hiện đủ 7 bước Shutdown Sequence (Mục 1: đặt `running=false`, broadcast condvar, `shutdown(web_listen_fd, SHUT_RDWR)` + ghi `shutdown_pipe`, `pthread_join()` tuần tự, đóng toàn bộ FD, hủy mutex/cond). Khi `kill -9`/crash: `devlinux-gateway.service` (`Restart=always`, `RestartSec=3`) tự khởi động lại và khôi phục kết nối từ `/etc/gateway/wifi.conf` |
| Màn hình TFT 1.54" SPI ST7789 bị lỏng dây/lỗi truyền SPI | `tft_thread` luôn kiểm tra kết quả `write(tft_fd, ...)`: `if (write(tft_fd, fb, len) != (ssize_t)len) { perror("tft_write"); return -1; }` — chỉ ghi log cảnh báo và bỏ qua khung hình đó, có thể gọi `ioctl(tft_fd, TFT_IOC_RESET)` để khởi tạo lại màn hình và tự vẽ lại ở lần cập nhật kế tiếp, không làm crash toàn bộ gateway |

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
| P1-M7 | Màn hình hiển thị đúng 2 trạng thái | Mục 1, 2, 3, 4, 5, 7, 8 | Dùng màn hình **TFT 1.54" SPI ST7789** thay OLED SSD1306 (`tft_thread` + `tft_driver.c`, `/dev/gw_tft`, SPI0, 240×240 RGB565), hiển thị đầy đủ SSID + IP (Station) và AP SSID + IP AP (Soft AP) |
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
