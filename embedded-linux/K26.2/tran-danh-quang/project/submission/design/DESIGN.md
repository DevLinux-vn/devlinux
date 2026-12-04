# DESIGN.md — Project 1: SmartHome Gateway — Embedded Linux Smart Home Gateway

**Học viên:** Trần Danh Quang (`tran-danh-quang`, GitHub `dquang05`)
**Ngày soạn:** 2026-11-29 | **Cập nhật:** 2026-12-01 | **Ngày nộp:** 2026-12-01
**Trạng thái:** hoàn thiện để nộp Design Gate; chưa được giảng viên phê duyệt, chưa triển khai.

Board đích Raspberry Pi 5 được phép thay Pi Zero W theo xác nhận của học viên.
Phạm vi ưu tiên P1-M1…M9. Nice-to-have chưa cam kết. Mọi mô tả dưới đây là thiết kế,
không phải kết quả build/runtime. Pi 5/Yocto hello từng chạy không chứng minh gateway đã chạy.
Chỉ bắt đầu viết code sau khi Design Gate đạt≥80 và được giảng viên phê duyệt.

**Phần cứng đã xác nhận bởi học viên:** OLED SSD1306 dùng I2C; module relay opto
nguồn 5 V tương thích tín hiệu điều khiển 3,3 V. Không còn vướng ngoại lệ OLED SPI.
**Đã chốt OLED:** tự viết kernel I2C client driver SSD1306, giao diện char riêng.
**Relay đã xác nhận:** HIGH = ON, LOW = OFF (GPIO_ACTIVE_HIGH).
**Thông số OLED xác nhận khi triển khai:** địa chỉ I2C 7-bit và kích thước panel được
khai báo bằng DT, kiểm tra trước chạy driver thật; không còn là điểm chặn nộp design.
Các hành vi thiết kế đã được học viên chốt. GPIO ở mục3 là phương án dự kiến,
chốt khi triển khai sau khi kiểm tra pinmux/wiring; giữ riêng GPIO14/15 cho UART.
Wi-Fi AP/Station chưa thử trên image P1; ghi đây là
rủi ro và kế hoạch kiểm chứng, không yêu cầu hoàn thành implementation để nộp design.

## 1. Kiến trúc tổng thể

Một gateway viết bằng C, chạy foreground dưới systemd. Ba driver char tự viết cho nút,
LED và bốn relay; thêm driver I2C char SSD1306 tự viết. GPIO/panel do DT khai báo.
Không dùng libgpiod/sysfs thay driver nộp bài.

```text
Điện thoại ─HTTP─> web_thread ─hàng đợi + eventfd─> main/controller
                     ↑ snapshot                       │
Nút ─GPIO IRQ─> btn driver ─read/poll LONG_PRESS────────┤
                                                      ├─ioctl─> LED / relay drivers
                                                      ├─job lệnh có deadline─> systemd/network tools
                                                      └─snapshot + condition─> display_thread ─> /dev/smarthome-gateway-oled ─> I2C driver tự viết ─> OLED
```

Main là nơi duy nhất quyết định trạng thái mạng, cấu hình và lệnh relay. HTTP không tự
start/stop service. LED nháy do delayed work trong driver, không cần thread polling LED.
Các lệnh mạng được chạy tuần tự dưới dạng child có deadline, main vẫn xử lý event giữa
các bước; không chặn main bằng system()/wait vô hạn. Không thêm MQTT/cloud/NAT.

Thư mục: `src/driver`, `src/app`, `devicetree`, `systemd`, `tests`, `yocto`, `docs`.
Phát triển trong repo riêng; chỉ chuyển snapshot và hồ sơ cần thiết sang devlinux để nộp.

### Nền tảng và cách build dự kiến

- Tận dụng revision Poky/BSP của yocto_lab đã kiểm chứng, ghi lại revision thực tế lúc build.
- Kernel baseline `6.12.58-v8-16k`, AArch64; phải xác minh lại config/API/Module.symvers
  của image P1. Không dùng headers kernel host để cross-build module cho Pi.
- Layer sản phẩm `meta-smarthome-gateway` dưới `yocto/`: image riêng, app/module/DT/unit và cấu hình mạng.
  Image P1 chọn systemd; baseline hello hiện dùng SysVinit nên cần tạo image mới.
- Giữ UART/lrzsz, htop; thêm hostapd, wpa_supplicant/wpa_cli, dnsmasq, DHCP client, ip/iw,
  kernel modules và firmware Wi-Fi cần thiết. Tên package/layer dependency kiểm tra từ metadata.
- yocto_lab giữ build/cache/toolchain. SDK dùng cho phát triển nhanh khi tương thích;
  recipe BitBake dùng toolchain của BitBake, không source SDK bên trong recipe.
- Không yêu cầu QEMU cho kiểm chứng tích hợp; test phần cứng trên Pi 5 thật.

## 2. Danh sách Process/Thread

| Tên | Loại | Vai trò | Tạo / kết thúc | Giao tiếp |
| --- | --- | --- | --- | --- |
| main/controller | Main thread của process smarthome-gateway | Sở hữu state machine, queue, child job, theo dõi link/IP, nút, LED/relay và lưu cấu hình | systemd start / shutdown | poll nút, eventfd, timerfd, signalfd; publish snapshot |
| web_thread | pthread | HTTP tuần tự với giới hạn request/deadline; gửi yêu cầu và đọc snapshot | Sau init / được đánh thức khi dừng rồi join | Queue có mutex; eventfd; status snapshot |
| display_thread | pthread | Đọc snapshot và cập nhật OLED khi version thay đổi | Sau init / stop predicate rồi join | Mutex+condition; độc quyền giao tiếp OLED |
| Network command | Child ngắn hạn | Start/stop unit, truy vấn trạng thái mạng | posix_spawn theo từng bước / reap chính xác PID | argv cố định, exit status, output có giới hạn và deadline |
| hostapd, dnsmasq, wpa_supplicant, DHCP client | Process dịch vụ | Thực thi AP/Station theo chế độ | Unit được main điều phối / dừng khi đổi mode hoặc shutdown | Cấu hình và interface đã chọn |

Main giữ state authoritative; worker chỉ đọc bản snapshot riêng hoặc enqueue command.
Không truyền con trỏ tới bộ đệm stack HTTP cho main. Child không được thừa kế fd nhạy cảm;
signal mask/disposition cho child được đặt rõ bằng spawn attributes.

## 3. Resource Mapping — GPIO / I2C

Bảng dưới là phương án dự kiến để review kiến trúc, chưa phải sơ đồ đấu dây cuối.
GPIO/phandle, pinmux và tầng kích LED được chốt khi triển khai, trước khi cấp nguồn
ngoại vi; cập nhật bảng và overlay cùng nhau. Giữ nguyên ràng buộc UART GPIO14/15.

| Thiết bị | GPIO / chân vật lý header40 dự kiến | Khai báo | Trạng thái |
| --- | --- | --- | --- |
| Nút Smart Config | GPIO17 / pin11 | DT `button-gpios`, active-low, pull-up, nhấn về GND | Dự kiến, chốt khi triển khai |
| LED rời | GPIO27 / pin13 | DT `led-gpios`, polarity theo tầng kích | Dự kiến, có điện trở hạn dòng |
| Relay1 | GPIO22 / pin15 | DT relay index0 | GPIO dự kiến; polarity đã chốt HIGH=ON/LOW=OFF |
| Relay2 | GPIO23 / pin16 | DT relay index1 | Như trên |
| Relay3 | GPIO24 / pin18 | DT relay index2 | Như trên |
| Relay4 | GPIO25 / pin22 | DT relay index3 | Như trên |
| OLED SSD1306 I2C | SDA GPIO2/pin3; SCL GPIO3/pin5 | Bật I2C ARM/RP1, adapter runtime đối chiếu DT | I2C driver tự viết + DT node; địa chỉ/kích thước xác minh khi triển khai |
| UART CP2101 | GPIO14/TX pin8; GPIO15/RX pin10 | Giữ tuyến UART, không đưa vào overlay GPIO sản phẩm | Dành riêng theo yêu cầu học viên |

GPIO trong bảng là tên GPIO của header, pin là số chân vật lý, không phải số GPIO global
của Linux. Tránh cả GPIO7…11 để giữ SPI0 trống và GPIO0/1 dành ID bus. Phần GPIO đã đối
chiếu board DTS baseline: nhãn gpio trỏ RP1; triển khai lấy phandle/offset đúng tree đích.
Khi chốt pinmux sản phẩm, kiểm tra overlay đang bật và đo wiring; các GPIO dự kiến
có thể đổi mà không đổi hợp đồng driver/app. Nếu cần đổi kiến trúc hoặc hành vi đã duyệt,
cập nhật design và xin review lại phần thay đổi trước triển khai.

Không hardcode legacy global GPIO number. GPIO controller/phandle phải lấy từ DT Pi 5
đúng BSP; không sao chép controller của Zero W. OLED không mặc định địa chỉ 0x3c nếu chưa kiểm tra.
Học viên xác nhận relay nguồn 5 V nhận logic IN3,3V, **HIGH=ON/LOW=OFF**.
Bốn GPIO dùng GPIO_ACTIVE_HIGH trong DT; logical OFF tương ứng mức LOW. Kiểm tra dòng
và cách đấu nguồn/cách ly/mass theo module thực tế trước cấp nguồn. Chính sách phần mềm là bốn relay OFF lúc init/restart/dừng; phần cứng cần bias để
giữ OFF cả trước probe/mất nguồn Pi, không chỉ dựa vào chương trình.

## 4. Thiết kế từng driver char device

ABI đề xuất dùng header UAPI chung với kiểu fixed-width, version/reserved kiểm tra rõ.
ioctl lạ trả ENOTTY; payload sai trả EINVAL; copy fault trả EFAULT; không đổi state khi request
bị từ chối. Đối chiếu layout AArch64 và API kernel đích trước triển khai.

### Nút `/dev/smarthome-gateway-btn`

- Một consumer mở độc quyền, open thêm trả EBUSY; không seek, không nhận write/ioctl không hỗ trợ.
- GPIO IRQ hai cạnh, threaded handler khi cần accessor có thể ngủ. Debounce bằng deferred work,
  dự kiến 20 ms và đo lại trên nút thật; không sleep 5 giây trong IRQ hoặc polling GPIO liên tục.
- Bắt đầu từ lần nhấn ổn định đã debounce, dùng monotonic timestamp/deadline 5 giây.
  Long-press work kiểm tra còn nhấn và cùng generation trước phát sự kiện, đúng một lần mỗi
  lần giữ. Nhả ổn định trước hạn hủy lần giữ. Học viên đã duyệt kích hoạt trong khi vẫn giữ đủ5s.
- `read()` lấy bản ghi cố định gồm sequence, monotonic timestamp và event type; len nhỏ hơn
  một record trả EINVAL, không dữ liệu thì block hoặc EAGAIN với O_NONBLOCK. `poll()` báo readable.
  Lỗi copy không dequeue record; userspace bỏ kết quả của read lỗi. Queue giới hạn 32 record,
  overflow có counter/sequence gap, không âm thầm đổi một lần giữ thành nhiều sự kiện.

### LED `/dev/smarthome-gateway-led`

- Một owner mở điều khiển; ioctl SET_MODE với OFF/ON/BLINK, GET_STATE trả mode đã đặt.
  Chu kỳ BLINK **500 ms đầy đủ = ON 250 ms + OFF 250 ms**, duty cycle 50%, theo người dùng.
- Delayed work chạy trong context có thể ngủ nếu GPIO provider yêu cầu; mutex bảo vệ mode/
  generation và không tái queue sau dừng. Đổi mode phải triệt tiêu tick cũ trước trạng thái mới.
- Khi owner cuối đóng: OFF. Không coi readback/GET_STATE là bằng chứng ánh sáng thật.

### Relay `/dev/smarthome-gateway-relay`

- Một owner điều khiển, ioctl SET_CHANNEL chứa channel 0…3 và value 0/1; validate trước
  commit. GET_STATE trả bitmap trạng thái logic đã ra lệnh, không khẳng định tiếp điểm đã đóng.
- Mutex tuần tự hóa thao tác; đổi một kênh giữ nguyên ba kênh khác. Không yêu cầu chuyển đồng
  thời bốn tiếp điểm. `GPIO_ACTIVE_LOW/HIGH` áp đúng một lần theo DT.
- Khi probe, owner cuối đóng, remove và shutdown: đưa cả bốn kênh OFF. SIGKILL app đóng fd
  nên release cũng đưa OFF; hardware pull/bias xử lý khoảng trước probe hoặc Pi mất nguồn.

### OLED và vòng đời chung

**Đã duyệt: kernel I2C client driver SSD1306 tự viết**, một display worker dùng
`/dev/smarthome-gateway-oled`. Driver đăng ký i2c_driver, bind node DT riêng, dùng bound i2c_client
và API kernel (không mở /dev/i2c-N từ kernel). Không bind driver SSD130x có sẵn hoặc dùng
i2c-dev song song cùng địa chỉ. Tham khảo session-18 nhưng kiểm tra lại API/lifetime/UAPI
cho kernel Pi 5 6.12; không chép nguyên bản baseline6.1 hoặc tuyên bố đã chạy.

App giữ font/render chữ thành bitmap page-layout SSD1306, kernel sở hữu init/power,
truyền command/data, buffer đã commit và trạng thái đồng bộ. Không đưa logic SSID/IP vào
kernel. Với SSID dài hoặc byte không có glyph, app wrap/cắt trong vùng SSID và dùng ký tự
thay thế có quy tắc, giữ nguyên vùng IP; không hứa toàn bộ UTF-8 khi font chưa hỗ trợ.

- UAPI chung fixed-width: GET_INFO trả kích thước/capacity/power/synced; SET_POWER,
  CLEAR, UPLOAD_FRAME nhận payload bounded có length/reserved và bitmap tối đa1024byte.
  Kích thước frame phải khớp panel theo DT (128x64:1024byte, 128x32:512byte); không cho
  input userspace tùy ý đổi kích thước panel hay địa chỉ I2C. Chi tiết ioctl encoding chốt
  trong header khi triển khai. DT reg khai báo địa chỉ I2C7-bit, width/height khai báo hình
  học panel; giá trị cụ thể xác minh trước test target. Probe từ chối cấu hình thiếu hoặc
  không được hỗ trợ, không tự quét bus hoặc đoán địa chỉ; GET_INFO trả kích thước thực tế
  đã cấu hình để app tạo frame đúng. Không mặc định0x3c/128x64 là phần cứng đã xác minh.
- Một owner điều khiển để tránh các app thay frame lẫn nhau. Driver mutex bảo vệ chuỗi
  command/address/data, power/frame state và remove. Validate/copy toàn payload trước I/O;
  không commit software frame khi request bị từ chối hoặc transfer chưa hoàn tất.
- Kiểm tra adapter capability/quirks; tách frame theo giao thức SSD1306, mỗi transfer có
  control prefix đúng. Check byte count của i2c_master_send; short transfer không xử lý
  như stream bằng cách gửi nốt tail. Giữ errno có nghĩa; không retry vô hạn.
- Nếu cập nhật lỗi giữa chừng, màn có thể đã nhận một phần: đánh synced=false, không
  khẳng định cache cũ là ảnh vật lý còn nguyên. Display worker có retry/backoff hữu hạn;
  recovery init/address lại và gửi full frame mới nhất. Không giữ state_mutex khi ioctl.
- Nếu OLED không probe/mở được, startup vẫn có thể chạy mạng/relay và báo degraded; worker thử mở lại có backoff và stop predicate. Đây là ngoại lệ cho OLED so với
  driver GPIO bắt buộc ở startup. Test thực trên màn mới chứng minh M7, không chỉ ioctl0.

Vòng đời driver OLED tuân theo remove/refcount bên dưới; I2C work chỉ trong context được
ngủ, detach tuần tự hóa với giao dịch còn chạy và không giải phóng state còn open fd.

Mọi driver khởi tạo state/lock trước publish. Remove đánh dấu unavailable, chặn entry mới,
dừng IRQ và ngăn work requeue, cancel/drain ngoài lock mà worker cần, đánh thức reader.
Software state giữ reference cho fd còn mở; sau detach trả ENODEV/HUP, không truy cập GPIO
đã release. `.owner` không thay cho lifetime khi unbind. Cleanup probe lỗi theo tài nguyên
thực sự đã lấy. Không hỗ trợ forced unload.

## 5. Luồng Smart Config (Soft AP)

### State machine và LED/OLED

| State | LED | OLED | Chuyển trạng thái chính |
| --- | --- | --- | --- |
| BOOT | OFF đến khi xác minh kết nối | Đang khởi động | Station đã sẵn sàng và khớp cấu hình → STATION; cấu hình hợp lệ nhưng chưa kết nối → CONNECTING/BOOT_SAVED; thiếu/hỏng → DISCONNECTED |
| DISCONNECTED | OFF | Chưa kết nối | Chờ giữ nút → AP_STARTING; không tự lặp reconnect |
| AP_STARTING | OFF | Đang mở AP | IP/hostapd/DHCP sẵn sàng → AP_READY; lỗi/hết hạn → DISCONNECTED sau cleanup |
| AP_READY | OFF | SSID `trandanhquang`, có thể thêm IP AP | POST cấu hình hợp lệ → CONNECTING với lý do PROVISION |
| CONNECTING | BLINK | Đang kết nối, không hiện password | Association + IPv4 thành công → STATION; lỗi/hết hạn xử lý theo lý do bên dưới |
| STATION | ON | SSID thật và IPv4 hiện tại | Giữ nút → AP_STARTING; mất link/IP → OFF rồi CONNECTING với lý do RECOVER |

Mỗi lượt CONNECTING mang lý do và deadline monotonic riêng; kết quả thất bại không dùng
một nhánh fallback chung:

| Lý do | Hết hạn/lỗi association hoặc DHCP |
| --- | --- |
| BOOT_SAVED: kết nối lúc boot bằng cấu hình đã lưu | Dừng Station, mở AP; giữ file cấu hình cũ |
| PROVISION: thử cấu hình mới từ web | Dừng Station, quay AP để nhập lại; giữ cấu hình tốt trước đó |
| RECOVER: mất router/link/IP sau khi đã STATION | Thử lại một lượt30s; thất bại dừng DHCP/supplicant, dọn IP/route sở hữu, về DISCONNECTED/OFF chờ giữ nút |

BOOT đối chiếu trạng thái dịch vụ do gateway sở hữu trước khi chạy job mới. Nếu đã có
Station khớp cấu hình hợp lệ đã lưu, COMPLETED và IPv4 hợp lệ, nhận STATION và bật LED
ngay sau xác minh; nếu chưa, kết nối theo BOOT_SAVED. Không coi file cấu hình tồn tại là
bằng chứng đang kết nối. AP có điện thoại kết nối cũng không phải Station với Wi-Fi nhà.

Một job đổi mạng tại một thời điểm. Trong job, yêu cầu đổi mạng mới từ web trả busy;
sự kiện giữ nút được gộp thành tối đa một yêu cầu AP chờ, thực hiện sau cleanup của job.
Không chạy hai job chồng nhau; SIGTERM luôn có đường đánh thức main và ưu tiên shutdown.

### Theo dõi trạng thái mạng khi đang chạy

Main dùng timerfd kiểm tra trạng thái định kỳ dự kiến1s, qua job truy vấn không chặn:
`wpa_cli status` cho supplicant, `ip` cho IPv4 trên interface được chọn; output có giới hạn,
mỗi truy vấn deadline tối đa2s và không chạy chồng truy vấn cùng loại. Trong CONNECTING,
truy vấn dùng deadline còn lại của lượt kết nối, không kéo dài30s bằng các lần thử mới.
Đây là mục tiêu phản hồi phần mềm, không phải cam kết thời gian thực cứng; đo độ trễ thật
trên Pi. Giữ cùng cơ chế job/timerfd hiện có, chưa thêm thread giám sát mạng.

Đối chiếu SSID, wpa_state và IPv4 thuộc interface/lease hiện tại; bỏ địa chỉ AP hoặc
địa chỉ cũ, không chỉ kiểm tra có một địa chỉ IPv4 bất kỳ. Link mất hoặc IPv4 bị thu hồi
kích hoạt RECOVER; IP/SSID thay đổi hợp lệ cập nhật snapshot/version để OLED và web đổi
theo. Dịch vụ chết, truy vấn lỗi/hết hạn phải báo trạng thái chưa xác minh/degraded,
tắt LED khi không còn xác nhận kết nối và reconcile có hạn; không giữ STATION/ON vô hạn
dựa trên snapshot cũ. Trong AP, hostapd/DHCP lỗi làm mất AP_READY, cleanup và báo lỗi.

### Cấu hình dự kiến và trình tự

- Một interface Wi-Fi tích hợp, tên phát hiện từ target; không AP+STA đồng thời.
- AP SSID **trandanhquang**, 2,4 GHz/20 MHz; kênh 1/6/11 chọn theo thực tế và regulatory domain.
  WPA2-Personal/CCMP đã duyệt, mật khẩu riêng không đưa vào Git/design/log. Country VN nếu ở VN.
- AP IPv4 192.168.4.1/24, dnsmasq DHCP .2–.20; thay subnet nếu trùng mạng Station.
- Station DHCP bằng udhcpc; bắt đầu với WPA2-Personal. Không thêm manager khác tranh interface.
  Unit DHCP giữ process foreground để systemd theo dõi; hook bound/renew/deconfig quản lý
  IP/route/resolver do gateway sở hữu. Giữ renew trong Station, stop/deconfig khi rời mode.
- Image chỉ enable tự khởi động gateway; unit hostapd/dnsmasq/supplicant/DHCP dành riêng
  được gateway start/stop theo mode, không cùng tự chạy lúc boot. Kiểm tra và tắt quyền
  quản lý interface này của NetworkManager/ConnMan/networkd hoặc unit mặc định nếu có.
  Tên unit/cấu hình chốt theo metadata image; tránh dependency vòng giữa gateway và unit
  mà nó gọi. Unit active hoặc systemctl trả0 chưa đủ để kết luận mạng sẵn sàng.
- Station → AP: dừng DHCP client và supplicant, xác nhận dừng; dọn IP/route do gateway sở hữu;
  gán IP AP, start hostapd rồi dnsmasq. Chỉ AP_READY khi hostapd báo AP enabled,
  địa chỉ AP đúng và DHCP process/config sẵn sàng. Job AP_STARTING có hạn tổng dự kiến30s;
  lỗi/hết hạn cleanup về DISCONNECTED. Điện thoại nhận lease và truy cập HTTP là bằng
  chứng tích hợp cần đo trên phần cứng, không suy ra từ systemctl.
- AP → Station: gửi xong response HTTP theo deadline trước phá mạng; dừng dnsmasq/hostapd,
  dọn IP AP, tạo cấu hình candidate quyền 0600, start supplicant rồi DHCP client khi phù hợp.
  Thành công khi wpa_state COMPLETED và có IPv4 hợp lệ; Internet không phải điều kiện.
- Deadline CONNECTING dự kiến 30 giây bao trùm association/DHCP, không reset mỗi retry.
  Child mỗi bước có timeout không vượt deadline còn lại; reap đúng PID, TERM/KILL nếu cần.
  Các service dài hạn do systemd quản lý; không chỉ kill process systemctl rồi coi service đã dừng.
- Sai password/lỗi DHCP trong BOOT_SAVED/PROVISION: stop Station rồi phục hồi AP,
  giữ cấu hình tốt trước đó; RECOVER hết hạn về DISCONNECTED như bảng fallback.
  Timeout stop service không cho phép start mode đối nghịch; báo lỗi và reconcile
  có hạn thay vì gây hai manager cùng chạy. Không log secret khi báo lỗi.

### Credentials và lưu cấu hình

File bền vững dự kiến `/var/lib/smarthome-gateway/wifi.conf`; thư mục root0700, file0600.
Candidate/cấu hình supplicant tạm ở thư mục riêng root0700 dưới `/run/smarthome-gateway`,
file0600. Backend serialize SSID thành byte/hex và password theo cú pháp supplicant hoặc
dẫn xuất PSK đúng thuật toán backend; không nội suy trực tiếp dữ liệu form vào dòng cấu
hình. Kiểm tra ký tự quote/backslash/CR/LF, không đưa secret vào argv, log hay status.
Phạm vi đầu tiên là SSID1…32byte và WPA2-Personal passphrase8…63 ký tự ASCII in được; không
cam kết Enterprise/WPA3-only. Bộ đệm credentials chỉ tồn tại theo vòng đời cần thiết.

Chỉ commit cấu hình mới sau association + IPv4 thành công: ghi file tạm cùng filesystem
với file bền vững, quyền0600, fsync file, rename rồi fsync thư mục; kiểm tra mọi lỗi.
Candidate sai password/DHCP thất bại không thay thế cấu hình tốt trước đó. Phân biệt:

- Kết nối thành công nhưng lỗi ghi/fsync hoặc rename chưa thay thế file đích: giữ file cũ, tiếp tục Station
  bằng credentials hiện hành trong RAM, báo `persistence_error`/chưa lưu. Người dùng có
  thể vào AP để cấu hình lại; không tự báo đã hoàn tất provisioning hoặc hứa reboot dùng
  mạng mới. Việc đổi mạng đã thành công không bị diễn giải thành lỗi association.
- Rename thành công nhưng fsync thư mục lỗi: file mới có thể đã hiển thị nhưng độ bền
  sau mất điện chưa xác nhận. Báo `persistence_uncertain`, không khẳng định file cũ còn
  nguyên hoặc rollback đã thành công; giữ dịch vụ Station và yêu cầu kiểm chứng/lưu lại.
- Chỉ báo provisioning hoàn tất khi kết nối và commit đều thành công. `GET /status`
  tách network state khỏi persistence state, không chứa credentials; lỗi lưu không đổi
  LED ON khi Station thực tế vẫn kết nối. Reboot dùng file hợp lệ thực sự đọc được,
  không dùng candidate trong /run; thiếu/hỏng về DISCONNECTED.

Quy trình tăng độ bền, không tuyên bố bảo đảm mọi tình huống mất điện. Test lỗi trước và
sau rename riêng; không suy ra giữ được bản cũ cho mọi điểm lỗi của một lần commit.

## 6. Thiết kế Webserver

HTTP/1.1 tối thiểu qua TCP port 8080, một request mỗi connection và đóng sau response.
Một web worker xử lý tuần tự; không framework, không cần epoll nhiều client ở phạm vi này.

| Endpoint | Vai trò |
| --- | --- |
| GET / | Form SSID/password trong AP; bốn nút ON/OFF trong Station |
| GET /status | Snapshot mạng, IP, relay, request/persistence status; tuyệt đối không password |
| POST /wifi-config | Chỉ trong AP, validate form rồi gửi yêu cầu đổi mạng |
| POST /relay | Chỉ trong Station; id 1…4 và state on/off, đổi sang channel0…3 trong main |

Header tối đa 4 KiB, body 1 KiB, tổng deadline request dự kiến 5 giây. Đọc đủ framing qua
nhiều recv; từ chối Transfer-Encoding/chunked, Content-Length trùng/không hợp lệ hoặc quá lớn,
embedded NUL, method/route sai. Decode percent/+ một lần; validate SSID1…32byte và
WPA2 passphrase8…63 ký tự ASCII in được như mục5. Không nối input vào shell hoặc nội suy
credentials vào cú pháp cấu hình mà không serialize theo backend.
Escape HTML/JSON; cấm CR/LF injection. Response có Content-Length, Connection: close;
send loop giữ offset/deadline, MSG_NOSIGNAL hoặc chính sách SIGPIPE rõ ràng.

Queue 16 command, full trả503. Reserve một slot trước nhận command; trả202 nghĩa đã nhận,
không khẳng định relay/mạng đã đổi. Với Wi-Fi, worker đánh dấu command ready và đánh thức main
sau khi response hoàn tất hoặc send hết hạn; UI báo mất mạng là bình thường khi đổi mode.
Relay có request id/status trong snapshot, UI kiểm tra kết quả qua GET/status. Ghi rõ lỗi
driver thành failed chứ không trả thành công dựa trên send socket. UI phân biệt đã
kết nối/đã lưu và nhắc kết nối lại mạng/AP tương ứng khi gateway đổi mode; mất kết nối
HTTP không chứng minh job thất bại. Không log mật khẩu/body Wi-Fi.
Web chỉ truy cập trong LAN/AP; xác thực trang relay là Nice-to-have, không tự tuyên bố production-ready.

## 7. Đồng bộ hoá & Race Condition

| Dữ liệu/tài nguyên | Owner và đồng bộ |
| --- | --- |
| State mạng/relay authoritative | Chỉ main ghi; state_mutex bảo vệ snapshot/version đọc bởi worker |
| Command queue và request lifecycle | queue_mutex; data copy sở hữu riêng, slot chỉ publish khi initialized; eventfd wakeup |
| OLED update | display worker độc quyền fd; condition wait bằng while(version chưa đổi && !stopping) |
| Stop state | Bảo vệ bằng mutex; broadcast condition, wakeup fd tới main/web, không chỉ gán cờ |
| Child/network job | Main quản lý PID, step, deadline; không worker khác reap hoặc điều khiển mạng |
| GPIO/work/IRQ | Lock kernel và generation riêng từng device, không dùng pthread trong kernel |

Không giữ state/queue mutex khi gọi service, ioctl, I2C, socket hoặc join. Không giữ đồng thời
hai mutex nếu có thể snapshot rồi release. Main poll event giữa các bước job; worker không
đợi vô hạn kết quả main. Display dùng snapshot mới nhất; lỗi hiển thị không sửa state mạng.

### Startup, shutdown và systemd

Chặn SIGINT/SIGTERM trước tạo worker; main nhận bằng signalfd. Mở fd CLOEXEC, init locks,
queue và thiết bị trước publish; kiểm tra pthread return codes. Thiếu worker/driver bắt buộc
thì fail startup, đánh thức/join những worker đã tạo và đóng tài nguyên hợp lệ.

Unit dự kiến `smarthome-gateway.service`, Type=simple, foreground, Restart=on-failure, RestartSec=2s,
start-rate limit để tránh crash loop, TimeoutStopSec dự kiến20s. Unit dependency/module-load
phải kiểm tra trên image; After không tự chứng minh thiết bị hoặc Wi-Fi đã ready.
Main không tự daemonize. Quyền GPIO/network đủ cho lab, không ghi credentials vào ExecStart.
Các unit mạng dành riêng không tự enable, tránh hai thành phần tranh interface; startup
reconcile dịch vụ/IP sở hữu trước nhận lệnh. Deadline từng unit phải nằm trong ngân sách
job/shutdown, không dựa vào timeout mặc định dài hơn TimeoutStopSec của gateway.

SIGTERM: ngừng nhận lệnh, wake/shutdown socket worker, hủy job có hạn, OFF relay/LED, dừng
dịch vụ mạng do app sở hữu, broadcast stop/join worker, đóng fd. OLED/bus operation phải có
timeout backend hữu hạn được kiểm tra; join thất bại không coi thread đã chết để free state.
Hết thời hạn process dừng theo systemd, không báo shutdown sạch nếu không thực hiện xong.
SIGKILL: không chạy cleanup userspace; driver release OFF và lần restart reconcile services/IP
trước chuyển mode. Test riêng cả graceful stop và crash restart.

## 8. Edge Case / Failure Handling và test plan

| Tình huống | Thiết kế xử lý và cách kiểm chứng |
| --- | --- |
| Sai password / DHCP không cấp IP | BOOT_SAVED/PROVISION: stop Station, về AP, giữ cấu hình tốt; đo deadline và thử lại từ điện thoại |
| Router mất / IP thay đổi | Kiểm tra link/IP thật, cập nhật LED/OLED; RECOVER30s thất bại về DISCONNECTED, xác nhận không tự mở AP hoặc tự nối vô hạn |
| Kết nối thành công nhưng lưu lỗi | Giữ Station, báo persistence_error hoặc persistence_uncertain theo điểm lỗi; xác minh file trước/sau rename và hành vi reboot |
| Dịch vụ AP chết / boot có manager tranh interface | Không báo AP_READY giả; cleanup/reconcile có hạn, kiểm tra unit enablement và quyền sở hữu interface |
| Không có cấu hình / file hỏng | OFF/chưa kết nối; giữ nút vào AP; không parse thành shell hoặc crash |
| Mất điện khi ghi cấu hình | File tạm+fsync+rename, giữ bản cũ đến commit; thử fault injection ghi/fsync/rename, test power cycle có kiểm soát |
| Request HTTP chia nhỏ/quá lớn/chậm | Framing/bounds/deadline, lỗi4xx/timeout; test socket thật, không chỉ curl request bình thường |
| Giữ nút khi relay đang ON | Chỉ đổi mạng, giữ relay đến OFF command/shutdown; test từng kênh trước/sau chuyển mode |
| Bounce/ngưỡng5s/giữ nhiều lần | Debounce/generation/một event mỗi hold; đo 1–2s, ngay dưới/trên5s và giữ dài |
| Driver lỗi/unbind khi fd mở | Không UAF, ENODEV/HUP, OFF nếu còn điều khiển được; target test khi được cho phép |
| Process chết / restart | FD release OFF; systemd restart và reconcile trạng thái mạng còn sót; SIGKILL thực có timestamp |
| OLED lỗi hoặc bus treo | Worker báo degraded, backoff hữu hạn, không giữ state lock; không báo M7 PASS khi không hiển thị |
| Queue đầy/lệnh trùng/đổi mạng liên tiếp | Bounded queue/503/busy, không mất silently và không chạy hai job mạng |
| GPIO dự kiến / sai polarity hoặc wiring | Chốt GPIO/overlay khi triển khai; giữ UART14/15, kiểm tra cực tính HIGH=ON, OFF lúc boot và nguồn/bias thực tế trước test |

### Kiểm thử bắt buộc trên Pi 5 thật

| Test | Requirement | Bằng chứng dự kiến |
| --- | --- | --- |
| TC-P1-01,02 | M1 | Timestamp IRQ/long press và thay đổi mode; nhấn ngắn không kích hoạt |
| TC-P1-03 | M2,M8 | Ba state LED, đo ON250/OFF250; sai số đặt sau đo khả năng workqueue, không dùng log ioctl làm phép đo ánh sáng |
| TC-P1-04 | M3 | 4 kênh ON/OFF độc lập, quan sát/đo tiếp điểm chứ không chỉ LED module |
| TC-P1-05,06 | M4,M5 | Điện thoại nhận DHCP, formHTTP, đúng password vào Station, sai quay AP với thời gian/log |
| TC-P1-07 | M5 | Bốn nút web đổi đúng kênh và report lỗi thật nếu driver từ chối |
| TC-P1-08 | M6 | Reboot/power cycle, SSID/IP thực tế và cấu hình còn đúng |
| TC-P1-09,10 | M7 | Quan sát OLED thật: Station SSID+IP; AP trandanhquang |
| TC-P1-11 | M9 | Sau reboot unit tự chạy; SIGKILL→restart, journal và PID/timestamp thật |

Build warnings, incremental/parallel build, ioctl boundaries, concurrent requests, invalid config
và startup failure có test riêng. Host fixtures cho parser/state machine hỗ trợ kiểm chứng;
không thay GPIO/I2C/firmware test trên target. Fault injection phải có marker chứng minh path
đã chạy; timeout và cleanup cho từng test. Chưa có kết quả nào ở thời điểm viết design.

Giữ raw logs đầy đủ; docs/test_report.md ghi lệnh/điều kiện/output thật và excerpt có nguồn,
không bịa log để giống mẫu. Không đảo thứ tự sự kiện; không đưa password vào báo cáo.
Demo video hai luồng cho mentor theo đề, không dùng thay text evidence.

## 9. Bảng đối chiếu Requirement Coverage

| Requirement | Thiết kế | Test |
| --- | --- | --- |
| P1-M1 | Mục4 nút IRQ/debounce/long press, mục7 lifecycle | TC01,02 |
| P1-M2 | Mục4 LED ioctl/work, chu kỳ500ms đã chốt | TC03 |
| P1-M3 | Mục3/4 relay độc lập, polarity/OFF | TC04 |
| P1-M4 | Mục5 AP↔Station/deadline/fallback | TC05,06 |
| P1-M5 | Mục6 HTTP/form/relay | TC05,07 |
| P1-M6 | Mục5 candidate/commit/durable config/reboot | TC08 |
| P1-M7 | Mục3/4 OLED và mục5 snapshot nội dung | TC09,10; custom I2C driver + bitmap từ app |
| P1-M8 | Mục5 mapping trạng thái LED và mục7 snapshot | TC03 |
| P1-M9 | Mục7 systemd boot/restart/shutdown | TC11 |

## 10. Rủi ro khó nhất

Chuyển AP/Station phải đồng bộ dịch vụ, IP và HTTP response trong khi vẫn có timeout/shutdown.
GPIO dự kiến sẽ chốt khi triển khai; pinmux Pi 5 và lifetime IRQ/work cần kiểm chứng đúng BSP.
Custom I2C driver OLED và relay active-high đã chốt; panel được cấu hình DT và xác minh cùng Wi-Fi khi triển khai.
