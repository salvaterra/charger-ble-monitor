# Charger BLE Monitor

Static PWA for a DeWalt DCB118 charger, plus XIAO ESP32C3 firmware. The phone loads this site over HTTPS, then talks to the XIAO over Bluetooth Low Energy.

## Use on iPhone

1. Open the GitHub Pages URL in [Bluefy](https://apps.apple.com/app/bluefy-web-ble-browser/id1492822055). Safari and Chrome on iOS cannot use Web Bluetooth.
2. Power the flashed XIAO ESP32C3.
3. Tap **Connect via Bluetooth**. The first time, the browser asks you to confirm **DCB118**; only the charger is listed. Later connections skip this where the browser supports it.

Desktop Chrome or Edge can use the same HTTPS URL.

For local UI work only, run `python3 -m http.server 8080` and open http://localhost:8080 on that same computer. A phone opening the computer's LAN HTTP address will not get Web Bluetooth.

## Firmware

Target board: Seeed Studio XIAO ESP32C3.

USB flash, needed once after the OTA partition change:

```bash
cd firmware
pio run -e seeed_xiao_esp32c3 -t upload
pio device monitor
```

The XIAO advertises as `DCB118` and implements:

- Service: `7e110001-6e63-4dcb-9d38-666571120000`
- Status characteristic: `7e110002-6e63-4dcb-9d38-666571120000`
- Properties: Read and Notify
- Value: one unsigned byte
- LED pattern characteristic: `7e110003-6e63-4dcb-9d38-666571120000`, Read and Notify, text containing `large=on small=blink`. The site uses it to draw the actual segments

| Value | State | DCB118 LEDs |
|---|---|---|
| 0 | Standby | Both red segments off |
| 1 | Charging | Stage 1: large segment blinking, small segment off. Stage 2: large segment solid, small segment blinking |
| 2 | Fully charged | Both red segments solid |
| 3 | Temperature delay | Large segment blinking, yellow indicator on. Not reported yet: the yellow LED is not wired, so this shows as charging |
| 4 | Fault | Any other pattern |

### OTA updates

Put the home Wi-Fi name and password in `.env`:

```bash
SID=your-ssid
PWD=your-password
```

The XIAO joins that network and advertises `dcb118.local`. Keep the computer on the same home Wi-Fi. Do not join `DCB118-OTA` for normal updates.

```bash
cd firmware
pio run -e seeed_xiao_esp32c3_ota -t upload
```

The live debug page is http://dcb118.local/live

If home Wi-Fi join fails, the board starts recovery AP `DCB118-OTA` so it can still be updated.

### LED sensing

The DCB118 has no data connector, so the XIAO reads the two charger LED controls through NPN level shifters. Keep the board isolated from charger mains. The large segment is Stage 1 / bulk charge. The small segment is Stage 2 / remainder.

```
LED201_CTL / large segment -- 47k -- 2N3904 base, 100k base to GND
LED202_CTL / small segment -- 47k -- 2N3904 base, 100k base to GND
collector -- 10k pull-up to 3V3
each CTL -- 4.7k -- charger LED common supply
large-segment GPIO -> D1 / GPIO3
small-segment GPIO -> D2 / GPIO4
```

The charger switches the ground side of each LED, so CTL is active low. Tap the LED leg that has no 360 ohm resistor. The transistors invert the signal:

- CTL LOW leaves the transistor off, so the 10k pull-up makes GPIO HIGH and the firmware treats the LED as on
- CTL HIGH turns the transistor on, so GPIO is LOW and the firmware treats the LED as off

The 4.7k resistors stop the level shifters from drawing current through the LEDs, which makes them glow dimly when off.

A disconnected CTL wire or an unpowered charger also reads as LED on, so the status shows fully charged if the XIAO is powered without the charger.

Avoid D0, D8, and D9 for sensors; those are ESP32-C3 strapping pins.

Serial at 115200:

- `cal` prints raw GPIO values
- `status` prints the current decoded state
- `ota` prints the Wi-Fi update address

## Files

- `index.html`, `style.css`, `app.js`: charger UI and Web Bluetooth client
- `manifest.webmanifest`, `sw.js`: PWA metadata and offline cache
- `icon-192.png`, `icon-512.png`: app icons
- `firmware/`: XIAO ESP32C3 PlatformIO project
