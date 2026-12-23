# Charger BLE Monitor

Static PWA for a DeWalt DCB118 charger, plus XIAO ESP32C3 firmware. The phone loads this site over HTTPS, then talks to the XIAO over Bluetooth Low Energy.

## Use on iPhone

1. Open the GitHub Pages URL in [Bluefy](https://apps.apple.com/app/bluefy-web-ble-browser/id1492822055). Safari and Chrome on iOS cannot use Web Bluetooth.
2. Power the flashed XIAO ESP32C3.
3. Tap **Connect via Bluetooth** and choose **DCB118**.

Desktop Chrome or Edge can use the same HTTPS URL.

For local UI work only, run `python3 -m http.server 8080` and open http://localhost:8080 on that same computer. A phone opening the computer's LAN HTTP address will not get Web Bluetooth.

## Firmware

Target board: Seeed Studio XIAO ESP32C3.

```bash
cd firmware
pio run
pio run -t upload
pio device monitor
```

The XIAO advertises as `DCB118` and implements:

- Service: `7e110001-6e63-4dcb-9d38-666571120000`
- Status characteristic: `7e110002-6e63-4dcb-9d38-666571120000`
- Properties: Read and Notify
- Value: one unsigned byte

| Value | State | DCB118 LEDs |
|---|---|---|
| 0 | Idle | Both LEDs off |
| 1 | Charging | Red blinking, yellow off |
| 2 | Charge complete | Red solid, yellow off |
| 3 | Temperature delay | Red blinking, yellow on |
| 4 | Fault | Any other pattern |

### LED sensing

The DCB118 has no data connector, so the XIAO reads the two charger LEDs. Use phototransistors or LDRs, and keep the board isolated from charger mains.

Default wiring, with more light producing a higher ADC reading:

```
3V3 -- sensor -- D1 / GPIO3  -- 10k -- GND     red LED
3V3 -- sensor -- D2 / GPIO4  -- 10k -- GND     yellow LED
```

Avoid D0, D8, and D9 for sensors; those are ESP32-C3 strapping pins. If a sensor is wired so light lowers the reading, set `LED_ON_IS_HIGH` to `false` in `firmware/src/main.cpp`.

Serial at 115200:

- `cal` prints raw ADC values
- `thresh 1800` sets the on/off threshold
- `sim 1` forces a status byte for BLE testing before sensors are attached
- `auto` returns to LED sensing
- `status` prints the current decoded state

## Files

- `index.html`, `style.css`, `app.js`: charger UI and Web Bluetooth client
- `manifest.webmanifest`, `sw.js`: PWA metadata and offline cache
- `icon-192.png`, `icon-512.png`: app icons
- `firmware/`: XIAO ESP32C3 PlatformIO project
