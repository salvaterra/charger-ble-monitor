# Charger BLE Monitor

Static PWA for a DeWalt DCB118 charger, plus XIAO ESP32C3 firmware. The phone loads this site over HTTPS, then talks to the XIAO over Bluetooth Low Energy.

## Use on iPhone

1. Open the GitHub Pages URL in [Bluefy](https://apps.apple.com/app/bluefy-web-ble-browser/id1492822055). Safari and Chrome on iOS cannot use Web Bluetooth.
2. Power the flashed XIAO ESP32C3.
3. Tap **Connect via Bluetooth** and choose **DCB118**.

Desktop Chrome or Edge can use the same HTTPS URL.

The in-page **Try demo** button still works with no hardware.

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

| Value | State | DCB118 LEDs |
|---|---|---|
| 0 | Standby | Both red segments off |
| 1 | Charging | Stage 1: large segment blinking, small segment off. Stage 2: large segment solid, small segment blinking |
| 2 | Fully charged | Both red segments solid |
| 3 | Temperature delay | Large segment blinking, yellow indicator on |
| 4 | Fault | Any other pattern |

### OTA updates

After the USB flash above, later firmware can be published over Wi-Fi.

1. Join `DCB118-OTA` with password `dcb118ota`
2. Open http://192.168.4.1/
3. Enter OTA password `dcb118ota` and upload `firmware/.pio/build/seeed_xiao_esp32c3/firmware.bin`

Or from a computer already on that network:

```bash
cd firmware
pio run -e seeed_xiao_esp32c3_ota -t upload
```

### LED sensing

The DCB118 has no data connector, so the XIAO reads the two charger LED controls through NPN level shifters. Keep the board isolated from charger mains. The large segment is Stage 1 / bulk charge. The small segment is Stage 2 / remainder.

```
LED201_CTL / large segment -- 47k -- 2N3904 base, 100k base to GND
LED202_CTL / small segment -- 47k -- 2N3904 base, 100k base to GND
collector -- 10k pull-up to 3V3
large-segment GPIO -> D1 / GPIO3
small-segment GPIO -> D2 / GPIO4
```

The transistors invert the charger signals:

- CTL HIGH turns the transistor on, so GPIO is LOW and the firmware treats the LED as on
- CTL LOW or floating leaves the transistor off, so the 10k pull-up makes GPIO HIGH and the firmware treats the LED as off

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
