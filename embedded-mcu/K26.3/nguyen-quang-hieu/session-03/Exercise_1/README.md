# Session 03 — Exercise 1

ESP32-S3 DevKitC-1, ESP-IDF 5.x. The display starts at 0.

## Wiring

| Segment | GPIO |
| --- | --- |
| a | 4 |
| b | 5 |
| c | 6 |
| d | 7 |
| e | 15 |
| f | 16 |
| g | 17 |

Use one 220–330 ohm resistor per segment. Leave the decimal point disconnected.
Connect the button between GPIO14 and GND; the code enables the internal pull-up.

The default is **common cathode**, with the common pin connected to GND.
For **common anode**, connect the common pin to 3V3 and change
`DISPLAY_COMMON_ANODE` to `1` in `main/main.c`.

## Build and run

Open an ESP-IDF terminal in this directory:

```sh
idf.py set-target esp32s3
idf.py build
idf.py -p COM5 flash monitor
```

Replace `COM5` with your board's serial port.

## Button behavior

- Debounce: 25 ms on both press and release.
- Single click: +1 after the 350 ms double-click window expires.
- Double click: -1 only. The second press must begin within that window.
- Hold: +1 after 800 ms, then +1 every 500 ms until release.
- A short click followed by a hold counts as two separate gestures.
- Counting wraps from 9 to 0 and from 0 to 9.

GPIO configuration and I/O use volatile register pointers and the ESP32-S3
register definitions from ESP-IDF. FreeRTOS supplies the polling delay;
`esp_timer_get_time()` supplies elapsed time. There are no GPIO driver calls
or GPIO interrupts.

## Validation

Seven host simulations of the actual button-processing C code passed:
single click, double click with 0-to-9 wrap, hold/release, second press near
the deadline, contact bounce, release before the hold threshold, and hold
with 9-to-0 wrap. GPIO and time were mocked for these simulations.

ESP-IDF firmware compilation and physical-board testing have not been run.
On the board, verify segment order and polarity, both wrap directions,
single/double clicks, repeated holds, and release without an extra count.

Register reference: [Espressif ESP-IDF ESP32-S3 SoC headers](https://github.com/espressif/esp-idf/tree/v5.3.2/components/soc/esp32s3/include/soc).
