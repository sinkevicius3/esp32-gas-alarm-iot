# esp32-gas-alarm-iot

## Brief Overview

This project implements a simple gas alarm and thermometer. System periodically samples gas level with an MQ-2 sensor and compares it with a target (threshold) value. Temperature is also measured with a DS18B20 sensor. Depending on the gas level, the system enters one of the states (`SAFE`, `ALARM`), which are indicated with an RGB LED and buzzer. In case of the state `SAFE`, RGB LED turns green. In case of the state `ALARM`, a buzzer beeps and the red LED blinks. Buzzer can be silenced, in which case the system enter state `SILENCED` and RGB LED turns orange. System can be turned off using the `BOOT` button on the microcontroller. Gas level, temperature and system state are shown over Serial and on a simple web page that can be opened from a phone over Wi-Fi at `http://gasalarm.local`.

## Main Features

- System is a state machine, operating in four states: `OFF`, `SAFE`, `ALARM`, and `SILENCED`.
- System is controlled with one button (onboard BOOT button). Short press and long press do different things.
- Short press:
  - `OFF` -> `SAFE` (system turned `ON`).
  - `SAFE` -> `OFF` (system turned `OFF`).
  - `ALARM` -> `SILENCED` (buzzer and printing is turned off, but the system still watches the gas level).
  - `SILENCED` -> `SAFE` (alarm unsilenced, if gas level is still too high, system goes back to `ALARM` on the next sample).
- Long press (2 s or more) calibrates the target: the current MQ-2 reading becomes the new target. The target can be set in the interval that is chosen as a parameter in code (100 - 2000 mV).
- System switches to `ALARM` when the gas level reaches `target + tolerance` (tolerance is 200 mV by default), and goes back to `SAFE` when the gas level drops below it.
- System state is displayed via RGB LED: off = `OFF`, green = `SAFE`, blinking red = `ALARM`, orange = `SILENCED`.
- In `ALARM` state, the buzzer and the red LED turn on and off every 200 ms.
- Gas level and temperature are sampled periodically using a hardware timer and shown over Serial and on the web page.
- Web page is available at `http://gasalarm.local` (using mDNS) or at the IP address printed to Serial. The page refreshes every second.
- Target and whether the system was `ON` or `OFF` are recovered after a power cycle.
- Serial output for sensor readings, state changes, saved settings and Wi-Fi status.

## Build Steps

- Connect the physical components according to the schema presented at the end of the README.
- In Arduino IDE, install the ESP32 board package (Arduino-ESP32 core 3.x) and the `OneWire` and `DallasTemperature` libraries.
- Set your Wi-Fi name and password in `wifi_ssid` and `wifi_password` (network must be 2.4 GHz, e.g. a correctly configured phone hotspot).
- Connect ESP32-C3 Super Mini to your computer.
- Select the ESP32-C3 board and enable `USB CDC On Boot`, so Serial output works over USB.
- Compile and upload project code to the ESP32-C3 Super Mini.
- Open Serial Monitor (115200 baud) to see the IP address, or open `http://gasalarm.local` on a device in the same network.

## Used Components

- ESP32-C3 Super Mini.
- MQ-2 gas sensor.
- DS18B20 temperature sensor.
- RGB LED (common anode).
- Passive buzzer.
- Onboard BOOT button (used as the system button).
- 3 220 Ohm resistors for RGB LED, 3 10K Ohm resistors for MQ-2 A0 and DS18B20 data line.
- Breadboard and connecting wires.

## Interrupts

System has 2 interrupts - one for the push button and one timer interrupt. Push button interrupt triggers on both press and release (`CHANGE`), which is used to measure how long the button was held and decide if it was a short or a long press. Button is debounced in software (50 ms). Timer interrupt is used for periodically sampling the MQ-2 and DS18B20, controlling the buzzer beeping and printing to Serial.

Both interrupt handlers only set flags, the actual work is done in `loop()`.

## Timer

System uses an ESP32 hardware timer. Timer runs at 1 MHz, so one timer tick is 1 us. Timer interrupts every 10 ms and reloads automatically. Other intervals are counted in these 10 ms ticks (sampling and Serial report every 100 ticks = 1 s, beep toggle every 20 ticks = 200 ms). Timer config:

```cpp
  timer = timerBegin(1000000);             // 1 MHz -> 1 timer tick = 1 us
  timerAttachInterrupt(timer, &timer_isr);
  timerAlarm(timer, 10000, true, 0);       // 10000 us = 10 ms, auto-reload, forever
```

## EEPROM Storage

EEPROM (emulated in flash on ESP32) is used to preserve whether the system is `ON` or `OFF` and the gas target value across power cycles. Magic number and version values are used to validate the stored configuration. If the data is missing or invalid, defaults are written (target 400 mV, system `OFF`). Values are written only when they change in order to save flash write cycles.

### EEPROM Layout

| Address | Size | Field | Description |
|---|---:|---|---|
| 0 | 1 byte | Magic number | Identifies valid project data (`0x1F`) |
| 1 | 1 byte | Version | Identifies the EEPROM data format |
| 2 | 1 byte | System enabled | `0` = OFF, `1` = ON |
| 3 onward | `sizeof(int)` bytes (4 on ESP32) | Target | Stores the gas target in mV |

After a power cycle, if the system was `ON`, it starts in `SAFE` state. The actual state is then recalculated from the first gas reading. `ALARM` and `SILENCED` states are not saved.

## Wiring

![Wiring image](wiring.png)
