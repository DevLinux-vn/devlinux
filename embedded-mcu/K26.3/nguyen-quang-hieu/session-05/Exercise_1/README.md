# Homework session-05: UART dieu khien LED

## Doc code theo thu tu

Mo main/main.c va bat dau tu app_main() o cuoi file:

1. init_led(): khoi tao LED va tat LED.
2. init_uart(): cai UART0 va tao queue nhan su kien.
3. uart_task(): cho su kien, doc tung ky tu.
4. handle_character(): ghep ky tu, xu ly Enter va Backspace/DEL.
5. process_command(): so sanh lenh va goi set_led() de doi mau.

Vi du: go R, E, D, Enter -> buffer chua "RED" -> LED do.
Queue chua thong bao su kien; byte nhan duoc nam trong buffer cua driver UART.
Task chi doc khi co UART_DATA, khong polling lien tuc.

## Ket noi va cau hinh

- Board dang gia dinh la ESP32-S3 DevKitC-1 v1.0, LED GPIO48.
- Neu board v1.1: sua LED_GPIO trong main.c thanh 38 va cap nhat comment revision.
- Cam hai cap USB: cong USB native de nap/log, cong CP2102N de nhap lenh UART0.
- Terminal UART: 115200, 8-N-1, no flow control, tat local echo.
- Trong menuconfig, chon Component config -> ESP System Settings -> Channel
  for console output -> USB Serial/JTAG Controller. sdkconfig.defaults da dat
  mac dinh nay cho project moi; hay kiem tra neu da co sdkconfig cu.

## Build trong terminal ESP-IDF

```sh
idf.py set-target esp32s3
idf.py menuconfig
idf.py build
idf.py -p <NATIVE_USB_COM> flash monitor
```

## Kiem thu tren board

- Reset: LED tat.
- Nhap LED_ON, LED_OFF, RED, GREEN, BLUE roi Enter: LED doi mau dung.
- Nhap UNKNOWN: log canh bao tren USB, LED giu nguyen.
- Go REDX, Backspace, Enter: LED do. Thu lai voi DEL.
- Backspace/DEL khi dong rong: khong xoa lui qua dau dong.
- Thu Enter dang CR, LF, CRLF: CRLF chi xu ly mot lan.
- Gui 64 ky tu roi Enter: bo ca dong; nhap BLUE tiep theo van hoat dong.
- Gui RED va BLUE tren hai dong trong cung mot lan gui: xu ly ca hai.
- Echo hien o UART terminal, ESP_LOG hien o USB monitor.
- Khi tran UART: co canh bao, xoa queue va dong cu; gui lai lenh hoan chinh.

Buffer lenh chua toi da 63 ky tu va 1 ky tu ket thuc '\0'. Dong qua dai bi
bo den Enter; Backspace khong cuu lai dong da bi danh dau qua dai.
Phim dieu khien khac va byte ngoai ASCII in duoc bi bo qua.
Do sang LED duoc dat 16/255.

Chua build/chay tren board trong phien nay vi chua co ESP-IDF tren PATH.
