# ESP32 Pressure Monitor

A pressure monitoring node for the ESP32-S3. 
It reads a pressure sensor through an ADS1115, applies a two-point calibration, and serves the result two ways:

- **MQTT** — a JSON snapshot published every 10 seconds by default, for logging and dashboards. Supports Home Assistent auto discovery.
- **XCP on Ethernet** — the same signals observable in real time at task rate (down to 1 ms) with a XCP tool.

That combination is the point of the project: MQTT gives you the slow, cheap, always-on data stream, while XCP lets you connect at any moment and watch the raw signal at full rate without changing the firmware or restarting anything.  
XCP high sampling rate measurements allows you to observe transient pressure peaks in the pipe system, caused by opening and closing taps and valves or pressure peaks from the outside.    
MQTT long term, slow sampling rate pressure monitoring is usefull to check that pressure regulators, volume expansion tanks and overpressure valves are functional.  

Derived from the `freertos_esp32_demo` example of [XCPlite](https://github.com/RainerZ/XCPlite).

## Hardware

<img src="ESP32.jpg" alt="Demo Board" width="600">

- An ESP32-S3 board compatible with `lilygo-t-display-s3`, or an adapted `platformio.ini`.
- An ADS1115 4 channel I2C ADC at its default address `0x48`.
- A 0–10 bar 4–20 mA pressure transmitter (2-wire current loop), a 12 V DC loop supply, and a 150 Ω shunt resistor.
- Optional, with `OPTION_TEMPERATUR`: two DS18B20 1-Wire temperature sensors on one bus and a single 4.7 kΩ resistor.
- A 2.4 GHz WLAN. The ESP32 does not connect to 5 GHz-only networks.

### ADS1115 wiring

ADS1115 wiring for the LilyGo T-Display-S3:

| ADS1115 | LilyGo T-Display-S3 |
|---------|---------------------|
| VDD     | 3.3 V               |
| GND     | GND                 |
| SDA     | GPIO18 / P1         |
| SCL     | GPIO17 / P1         |
| ADDR    | GND                 |

The pressure sensor is read on **AIN1**. The converter runs at gain 1 (a +/-4.096 V range) and 860 samples/s, so a conversion fits the default 10 ms task period. Never drive an ADS1115 input below GND or above its supply voltage, whatever the configured range.

### Pressure sensor wiring

The transmitter is a 2-wire 4–20 mA device: the loop current is the signal, and a 150 Ω shunt resistor turns it into a voltage the ADS1115 measures against GND.

| Connection | To |
|---|---|
| Transmitter + | 12 V DC loop supply + |
| Transmitter − | AIN1 of the ADS1115, and one end of the 150 Ω shunt |
| Other end of the shunt | GND of the ADS1115 / board |
| 12 V DC loop supply − | GND of the ADS1115 / board |

```
   12 V +   ──────────────────── (+) Transmitter 0–10 bar, 4–20 mA
                                 (−)
                                  │
   ADS1115 AIN1 ──────────────────┤
                                  │
                                150 Ω
                                  │
   ADS1115 GND ───────────────────┴──────── 12 V −
```

The loop supply ground and the board ground must be connected, otherwise the shunt voltage has no reference. The shunt converts the loop current to

| Loop current | Pressure | Voltage on AIN1 |
|---|---|---|
| 4 mA | 0 bar | 0.60 V |
| 20 mA | 10 bar | 3.00 V |

which stays inside the 3.3 V ADS1115 supply. A 22 mA fault current already gives 3.3 V, so do not use a larger resistor. A reading well below 0.6 V means an open loop or no loop supply. The resistor tolerance and the transmitter's zero and span are taken out by the two-point calibration, see [Measurement and calibration](#measurement-and-calibration).

At 20 mA the shunt drops 3 V, which leaves the transmitter 9 V of the 12 V supply, above its 8 V minimum. A higher-value shunt or a lower supply eats into that margin and makes the reading go flat near full scale.

> **Warning:** AIN1 has no protection against the 12 V loop supply. A short across the transmitter or its cable, or the shunt coming loose, puts the full 12 V on AIN1 and destroys the ADS1115, and possibly the ESP32 through the shared I2C lines. The ADS1115 tolerates at most 0.3 V above its 3.3 V supply. Check the wiring before applying loop power, and for a permanent installation add a series resistor of about 1–10 kΩ between the shunt and AIN1 together with a 3.3 V clamp (a Schottky diode to 3.3 V, or a TVS diode) at AIN1.

### Temperature sensor DS18B20 wiring

| DS18B20 (TO-92 / cable) | LilyGo T-Display-S3 |
|-------------------------|---------------------|
| VDD (red)               | 3.3 V               |
| GND (black)             | GND                 |
| DQ (yellow)             | GPIO21              |
| 4.7 kΩ resistor         | between DQ and 3.3 V |

```
   3.3 V ────────┬──────────────── VDD  (red)
                 │
               4.7 kΩ
                 │
   GPIO21 ───────┴──────────────── DQ   (yellow)

   GND ─────────────────────────── GND  (black)
```

The second sensor is wired in parallel to the first: VDD, DQ and GND of both on the same three lines, with only the one pull-up. Sensor 1 and 2 are assigned in ROM address order when both are present at power-on; the boot log prints each address with its number. A sensor that drops out returns to its own slot.

On the bare TO-92 package, flat side facing you and legs down, the pins are GND, DQ, VDD from left to right. Power the sensor from 3.3 V, not 5 V: DQ is pulled up to VDD and the ESP32 inputs are not 5 V tolerant. Parasite power (VDD tied to GND) is not supported by this firmware. For cables longer than a few meters, use twisted pair for DQ and GND and lower the pull-up to 2.2 kΩ. Another pin can be chosen with `-DTEMPERATURE_PIN=<gpio>`; avoid the strapping pins 0, 3, 45 and 46 and the pins of the LCD.


## Build and upload

Compile

```bash
cp src/wlan.h.example src/wlan.h   # then edit in your SSID and password
pio run --target upload
pio device monitor                 # note the IP address the board reports and fill in below
```


The PlatformIO platform is pinned to `espressif32@9.0.0` (Arduino core 4.0, ESP-IDF 6.1), because `extra_linker_script.py` depends on the linker script layout of that release.

The serial port is set in `platformio.ini`. Find yours with `pio device list`. If upload struggles to enter the bootloader, hold BOOT while the upload starts and release when PlatformIO prints `Connecting...`.



## Network test

Confirm the board reports an IP address in the serial log, then:

```bash
ping <esp32-ip>
```

The XCP server listens on UDP port 5555. A basic connection test:

```bash
xcpclient --udp --dest-addr 192.168.0.ESP
```



## Configuration

Everything is set through `build_flags` in [platformio.ini](platformio.ini).

### Hardware options

| Option | Effect |
|---|---|
| `OPTION_DISPLAY` | Pressure page on the T-Display-S3 LCD (needs LovyanGFX) |
| `OPTION_IO` | Scope trigger pins |
| `OPTION_ANALOG` | ADS1115 analog input |
| `OPTION_TEMPERATUR` | Two DS18B20 1-Wire temperature sensors |
| `OPTION_XCP` | Enable XCP |
| `OPTION_MQTT` | MQTT publisher task |
| `OPTION_MQTT_DISCOVERY` | Home Assistant MQTT discovery and availability topic (needs `OPTION_MQTT`) |
| `OPTION_MQTT_SUBSCRIBE` | Receive path for the MQTT task; discovery then re-announces on Home Assistant's birth message |

For a board without the LilyGo display, drop `OPTION_DISPLAY` and remove `lovyan03/LovyanGFX` from `lib_deps`.

### WiFi credentials

Either copy `src/wlan.h.example` to `src/wlan.h` and edit it — `src/wlan.h` is gitignored, so credentials never reach the repository — or pass them as build flags, in which case `wlan.h` is not included at all:

```ini
build_flags =
    -DWIFI_SSID=\"your-ssid\"
    -DWIFI_PASSWORD=\"your-password\"
```

### Display

The display shows the measurement:

```
 192.168.0.xxx

   1.10 bar

 [==========|              ]
 0                          6
 Temp  21.4 °C  22.3 °C
```

- Current pressure in large digits, with the unit alongside.
- The bar places the current value on a fixed scale from 0 to 6 bar, clamped at both ends. Change the scale with `-DDISPLAY_BAR_MIN=<bar>` and `-DDISPLAY_BAR_MAX=<bar>`.
- With `OPTION_TEMPERATUR`, the bottom line shows both DS18B20 temperatures, sensor 1 then sensor 2, with one decimal, or `---` while a sensor does not answer.
- The top line shows the IP address, or the XCP connection state while a tool is attached, or `NO SENSOR - sine sim` in red when no ADS1115 was found — so a simulated sine wave is never mistaken for a real reading.

The page is redrawn at most once per `DISPLAY_PERIOD_MS` (default 1000), which is what keeps the digits readable. Each field is drawn with an opaque background in a fixed-width format and skipped when its text has not changed, so there is no clear-then-redraw flash.


## MQTT

XCP and MQTT deliberately carry different things. XCP exposes the **raw** sensor voltage at `fastTask` rate for real-time analysis; MQTT carries the **mean** over the publish period, so a subscriber gets a value that represents the whole period rather than an arbitrary instantaneous sample.

`fastTask` accumulates every valid pressure sample. In each cycle `slowTask` takes the accumulated samples, divides their sum by their count and stores the result in `pressure_filtered`. With the default periods of 10 ms and 200 ms that is a mean of 20 samples. The two tasks may run on different cores, so the samples are handed over in a critical section and none is lost or counted twice.

`slowTask` also adds these samples up over the publish period. Once it elapses, their mean is stored in `pressure_mean` and handed to the publisher task: with the default period of 10 s a mean of 1000 samples. The smallest and largest single sample of the period are published with it, as `pressure_min` and `pressure_max`, so a short pressure peak stays visible although the mean smooths it; use XCP to see its shape. The publish period, which is also the averaging window, is an XCP **calibration parameter** (`parameters.mqtt_publish_period_ms`), so you can retune it live over XCP without reflashing. It is clamped to 1000 … 3600000 ms.

The power-on value is still a build flag, `MQTT_PUBLISH_PERIOD_MS`: it sets the calibration *default/reference page*, which is what the node starts with and what XCP tools show as the reference value. XCP changes on the working page override it until the next reset — this build has no persistence, so a calibrated value is not retained across a power cycle. A build flag outside the range is clamped in the same way.

With `OPTION_TEMPERATUR` the payload also carries `temperature` and `temperature2` in °C. Each is the latest DS18B20 conversion, not a mean: a 12 bit conversion takes 750 ms, so the sensor delivers one value per second anyway. A separate low priority task owns the 1-Wire bus and the measurement tasks only copy its last result, so the slow conversion never stalls `slowTask`. Bit-banged 1-Wire disables interrupts for about 70 µs per bit, which shows up as small task jitter once per second while the result is read. The task looks for missing sensors every 5 s, so one that is plugged in later or reconnected is picked up; until then its value is `null`.

A value that is not available is published as JSON `null` rather than a bare `nan`, which strict parsers reject.

The slow task never performs network operations: it formats a JSON snapshot into a one-element mailbox, and a separate low priority task owns the broker connection, reconnection, and publishing, always sending the newest queued value. When an interval has no valid sample, the pressure values are published as `null`.

Defaults:

- Broker `x.ESP.ESP.ESP:1883` (set in `platformio.ini`)
- Topic `pressure_monitor/measurement`
- Payload `{"pressure":1.096658,"pressure_min":1.092310,"pressure_max":1.101455}`, with `OPTION_TEMPERATUR` followed by `"temperature":21.375000,"temperature2":21.125000`
- Publish period 10000 ms, adjustable over XCP
- With `OPTION_MQTT_DISCOVERY`: availability topic `pressure_monitor/status` (`online` / `offline`, retained)

Override with build flags:

```ini
build_flags =
    -DMQTT_BROKER_HOST=\"192.168.0.ESP\"
    -DMQTT_BROKER_PORT=1883
    -DMQTT_TOPIC=\"pressure_monitor/measurement\"
    -DMQTT_PAYLOAD_MAX_LENGTH=160
    -DMQTT_PUBLISH_PERIOD_MS=10000
```

For a broker requiring authentication, define both `MQTT_USERNAME` and `MQTT_PASSWORD`. This project uses unencrypted MQTT; TLS is out of scope.

#### Home Assistant discovery

With `OPTION_MQTT_DISCOVERY` the node announces itself to Home Assistant as one device, *Pressure monitor*, with the sensors *Pressure*, *Pressure min* and *Pressure max*, plus *Temperature* and *Temperature 2* with `OPTION_TEMPERATUR`, so nothing has to be configured on the HA side. [src/mqtt_discovery.cpp](src/mqtt_discovery.cpp) holds all of it; `mqtt.cpp` only calls it at init, after each connect and for received messages.

- After every connect it publishes a device based discovery message to `homeassistant/device/pressure_monitor_<chip id>/config` and `online` (retained) to the availability topic. The connection carries a last will, so the broker publishes `offline` when the node disappears, and HA shows the sensors as unavailable instead of keeping the last value.
- Unique ids and the discovery topic are derived from the same chip id as the MQTT client id, so several boards never collide in HA's device list. They still need their own `MQTT_TOPIC` and `MQTT_AVAILABILITY_TOPIC`.
- The discovery message is about 870 bytes, 1330 with both temperature sensors, so PubSubClient's packet buffer is enlarged from 256 to 1536 bytes.
- With `OPTION_MQTT_SUBSCRIBE` the node subscribes to `homeassistant/status` and re-announces whenever HA publishes `online` there (its birth message). The config is then not retained, so a retired node leaves nothing behind on the broker. Without it the node only publishes, and the config is retained so that the broker hands it to HA after every HA restart.

Plain MQTT subscribers are unaffected: measurement topic and payload stay the same.

```ini
build_flags =
    -DMQTT_AVAILABILITY_TOPIC=\"pressure_monitor/status\"
    -DMQTT_DISCOVERY_DEVICE_NAME=\"Pressure monitor\"
    -DMQTT_DISCOVERY_PREFIX=\"homeassistant\"
```




## XCP

Configured in `src/xcp.cpp`: UDP, port `5555`, project name `pressure_monitor`. TCP is not supported by the XCPlite FreeRTOS build.

```c
#define XCP_PROJECT_NAME "pressure_monitor"
#define XCP_SERVER_PORT 5555
#define XCP_LOG_LEVEL 3  // 3 - Info, 4 - Print XCP commands, 5 - Debug

// First part of the EPK; bump for a release.
#define XCP_PROJECT_VERSION "V400"

// The EPK identifies this exact build, so a tool can tell whether an A2L still describes the firmware in front of it.
// extra_script.py creates a hash of the build inputs (XCP_EPK_BUILD_ID), so the EPK changes whenever addresses can have moved.
#define XCP_EPK XCP_PROJECT_VERSION "-" XCP_EPK_BUILD_ID
```

### Quickstart XCP

Measure and calibrate with `xcpclient` on the command line, or with XCPview for live plots and recordings.

Start a XCP measurement with the XCPlite xcpclient tool - just the filtered pressure, write values to a csv file.  
xcpclient works with ELF or A2L files.  


```bash
xcpclient --udp --dest-addr 192.168.0.ESP  --elf .pio/build/lilygo-t-display-s3/firmware.elf --elf-unit-filter pressure_monitor --default-event slowTask --mea 'slowTask.pressure_filtered' --csv pressure_monitor.csv
```


Generate the A2L file from the firmware ELF:

```bash
xcpclient --offline --udp --dest-addr 192.168.0.154 --elf .pio/build/lilygo-t-display-s3/firmware.elf --elf-unit-filter pressure_monitor --a2l pressure_monitor.a2l --embed-aml  --default-event=slowTask
```

Start a test measurement with xcpclient and the generated A2L file and print pressure values to terminal

```bash
xcpclient --udp --dest-addr 192.168.0.ESP --a2l pressure_monitor.a2l --mea 'slowTask.pressure_filtered'
```


### Getting xcpclient

`xcpclient` is a simple command line XCP client from [XCPlite](https://github.com/RainerZ/XCPlite).
This project uses it for two jobs: generating the A2L from the firmware ELF, and recording measurements to CSV. Note that xcpclient is not a generic A2L creator tool, it works with XCPlite only.  

xcpclient is a Rust program, so you need a Rust toolchain (**1.85 or newer**; install from [rustup.rs](https://rustup.rs)):

```bash
git clone https://github.com/RainerZ/XCPlite
cargo install --path XCPlite/tools/xcpclient
xcpclient --version
```

`cargo install` puts the binary in `~/.cargo/bin`, which rustup adds to your `PATH`.  

For the full option reference see [tools/xcpclient/README.md](https://github.com/vectorgrp/XCPlite/blob/V2.5.0/tools/xcpclient/README.md).



## XCP measurement and calibration

Local variables of a task are named `<task>.<variable>`. The most useful measurements:

| Signal | Unit | Description |
|---|---|---|
| `fastTask.pressure_sensor_voltage` | V | Raw shunt voltage on AIN1, at `fastTask` rate |
| `slowTask.pressure_filtered` | bar | Mean pressure over the last `slowTask` cycle, shown on the display |
| `slowTask.pressure_mean` | bar | Mean pressure over the last publish period, sent to MQTT as `pressure` (`OPTION_MQTT`) |
| `slowTask.pressure_min`, `slowTask.pressure_max` | bar | Smallest and largest single sample in the last publish period, sent to MQTT (`OPTION_MQTT`) |
| `slowTask.pressure_sum`, `slowTask.pressure_samples` | | Sum and number of the samples averaged into `pressure_filtered` |
| `slowTask.temperature1` | degC | DS18B20 sensor 1 temperature, `NaN` while it does not answer (`OPTION_TEMPERATUR`) |
| `slowTask.temperature2` | degC | DS18B20 sensor 2 temperature, `NaN` while it does not answer (`OPTION_TEMPERATUR`) |
| `fastTask.overruns`, `slowTask.overruns` | | Deadline misses, non-zero when a period is set too aggressively |
| `fastTask.counter`, `slowTask.counter` | | Cycle counters, wrap around at `counter_max` |

List all of them with `xcpclient --udp --dest-addr 192.168.0.ESP --a2l pressure_monitor.a2l --list-mea .`

Calibration parameters in the `parameters` segment, writable live over XCP:

| Parameter | Unit | Default | Range |
|---|---|---|---|
| `fast_task_period_ms` | ms | 10 | 1 … 100 |
| `slow_task_period_ms` | ms | 200 | 1 … 1000 |
| `mqtt_publish_period_ms` | ms | `MQTT_PUBLISH_PERIOD_MS`, 10000 | 1000 … 3600000 |
| `counter_max` | | 1000 | |
| `sensor_voltage_point1` / `pressure_point1` | V / bar | 0.605 / 0.0 | |
| `sensor_voltage_point2` / `pressure_point2` | V / bar | 3.01 / 10.0 | |

The task periods and the publish period are clamped to their range in the firmware.

The two calibration points define a straight line; values between and outside them are interpolated and extrapolated. If both voltage points are equal, the calibration is degenerate and the samples are ignored.

Calibration segments are accessed through a lock that uses atomics only, with no blocking mutex held, so XCP can rewrite parameters without disturbing task timing.


### XCP measurement instrumentation options

There are different ways to instrument measurement of variables in global memory, on stack or heap.  
They differ in impact on the user software.  
Some make a copy of the variable (capture), some create a pointer to the variable and some access the value directly.
Variables in registers can not be accessed directly with XCPlite, they need to be captured or referenced, which forces them to stack.  
 



## The XCPlite library

`xcplite/` holds a vendored subset of XCPlite: the source files needed for a 32 bit FreeRTOS target plus the headers they require. `extra_script.py` compiles them into a static library at build time and puts `xcplite/inc` and `xcplite/src` on the include path.

The snapshot is committed to this repository, so a fresh clone builds without fetching anything and without network access. `xcplite/VERSION` records the exact upstream commit it came from.

The current snapshot is XCPlite **2.5.0**.  


The subset is minimal: all 24 source files are opened by the compiler on a real build. It is not a copy of XCPlite — the A2L generator, persistence, shared memory and the 64-bit queue variants are all disabled by the rtos configuration and absent.

Vendoring rather than submoduling keeps the repository self-contained.

Refresh it with:

```bash
scripts/update_xcplite.sh                 # reuse the repo and ref in xcplite/VERSION
scripts/update_xcplite.sh --ref V2.5.0    # move to another upstream ref
```

With no arguments the script reuses the repo and ref recorded in `xcplite/VERSION`, so re-running it reproduces the current snapshot. A local path is also a valid `--repo`, which is useful for testing an upstream change before it is pushed:

```bash
scripts/update_xcplite.sh --repo ~/git/XCPlite-RainerZ --ref <branch>
```

The source list is defined twice, in `XCPLITE_SOURCES` in `extra_script.py` and in the manifest in `scripts/update_xcplite.sh`. Keep them in sync.


## Offline A2L generation

The FreeRTOS build has no filesystem and cannot generate or upload an A2L file, so the A2L is produced from the firmware ELF on the host with `xcpclient` from the XCPlite repository:

```bash
xcpclient --offline --udp --dest-addr 192.168.0.154 --elf .pio/build/lilygo-t-display-s3/firmware.elf --elf-unit-filter pressure_monitor --a2l pressure_monitor.a2l --embed-aml --default-event=slowTask
```

`--elf-unit-filter pressure_monitor` restricts the A2L to this application instead of every linked symbol.  
`--offline --udp --dest-addr` writes the target address into the A2L; without it the A2L defaults to localhost.

Expected output: the `fastTask`, `slowTask`, `mqttTask` and `tempTask` events, the `parameters` segment with its eight members, global and static measurements, supported stack variables, the EPK (`V400-` and the build hash), and the comments and units from the `xcp_meta` section.



## Project layout

```
platformio.ini            Build configuration, all options live here
extra_script.py           Compiles the vendored XCPlite subset
extra_linker_script.py    ESP-IDF section placement for the XCP metadata
include/                  Module interfaces
src/
  main.cpp                setup() / loop(), startup sequence
  pressure_monitor.cpp    Tasks, measurements, calibration parameters
  xcp.cpp                 XCP server, EPK, 64 bit microsecond DAQ clock
  analog.cpp              ADS1115
  temperature.cpp         DS18B20 temperature task (two sensors)
  display.cpp             T-Display-S3 status page
  wifi_sta.cpp            WiFi scan and connect
  mqtt.cpp                MQTT publisher task
  mqtt_discovery.cpp      Home Assistant MQTT discovery and availability
  wlan.h.example          Template for the gitignored src/wlan.h
xcplite/                  Vendored XCPlite subset (24 source files), see above
scripts/
  create_a2l.sh           Creates pressure_monitor.a2l from the firmware ELF
  measure.sh              Test measurement with xcpclient
  calibrate.sh            Sets the two-point calibration over XCP
  update_xcplite.sh       Refreshes xcplite/ from an XCPlite repository
```




## Licence

MIT. The vendored XCPlite subset in `xcplite/` is MIT, Copyright (c) Vector Informatik GmbH — see `xcplite/LICENSE`.
