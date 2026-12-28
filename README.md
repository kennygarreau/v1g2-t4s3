# ESP32 Remote Display for Valentine One (Gen 2)

This is a remote display for the Valentine One Gen 2 radar detector written in C++, inspired by SquirrelMaster on [rdforum](http://rdforum.org)

Connectivity is via Bluetooth Low Energy (BLE). A quick run-down of the radar-related features:
- Directional arrows (front/side/rear)
- Band display (in GHz)
- Signal strength per alert
- Alert table support (up to 4 alerts)
- Priority alert band and direction will blink when multiple alerts are present
- GPS support (including SilentRide and location-based lockout)
- Wireless charging
- Battery-powered
- OTA updates

The hardware is a [LilyGO T4 S3](https://lilygo.cc/products/t4-s3). It is an ESP32 microcontroller with WiFi, Bluetooth Low-Energy (BLE), 
and a 2.9" AMOLED display. A previous version of this project can be found in my repo for the T-Display S3.

Here's what's done in the current release:
- BLE auto-scan for connecting to a V1 Gen2 / V1C LE advertising the appropriate characteristics / service
- WiFi enabled (by default as an AP for user configuration), defaults as follows:
    - SSID: v1display
    - Password: password123
    - IP: 192.168.242.1
- Web-based UI for configuration and device details
- Landscape mode (Portrait support TBD)
- "Store mode" for display testing

Here's the TODO as of Apr 2025: (in descending order of priority)
- Extend logging support
- Timezone support for auto-brightness (sunrise/sunset)

If you have suggestions or requests, please ping me on the [rdforum valentine one](https://www.rdforum.org/threads/136559/) sub on rdforum.

# How you can support this project

A few months ago, my six-year-old son was diagnosed with a very rare form of cancer called Chordoma. After a complete resection of the tumor in November 2024, we've had several months of healing, throughout which I've poured my free time into this project. We have a long road of daily radiation ahead, but this is something I can continue to fill my hours with while also serving the countermeasure community.

Donate here: [Chordoma Foundation](https://www.chordomafoundation.org/?campaign=462024) - if you can check "in honor of":
Name: D Garreau
Email: dggameon@proton.me

# Installing to your T4 S3

1. Clone this repo
2. Load the project in VSCode (or your IDE of choice)
3. In PlatformIO - go to Project Tasks - t4s3 - Platform - Upload Filesystem Image
   ** note - be sure the environment is set to t4s3 **
4. Compile and push to your board
5. Turn on your V1, then connect to a wireless charger or USB-C

Building needs the espressif32 8.0.0 platform (Arduino core 3.3), which runs only under Python 3.10 to 3.13. If PlatformIO reports "Python version must be between 3.10 and 3.13", point it at a supported Python.

OR

1. Download the binaries from the [firmware](./firmware) folder of the release tag you want
2. Load littlefs.bin as your filesystem image
3. Load firmware.bin as the board firmware

With esptool, the offsets are:

| File | Offset |
|---|---|
| bootloader.bin | 0x0 |
| partitions.bin | 0x8000 |
| firmware.bin | 0x10000 |
| littlefs.bin | 0x7F0000 |

```
esptool.py --chip esp32s3 -p <PORT> -b 921600 write_flash 0x0 bootloader.bin 0x8000 partitions.bin 0x10000 firmware.bin 0x7F0000 littlefs.bin
```

Your settings are stored separately and survive a reflash. Flashing littlefs.bin replaces the web UI files **and erases saved lockouts and logs**, so use it for a first install or a repair.

## Updating

Once the display is installed, update it from its Update page, which keeps your settings, lockouts and logs:

1. **Firmware Update:** firmware.bin. The display reboots.
2. **Web Files Update:** web.tar. It replaces the web pages only; no reboot.

A release lists which of the two it needs. To build web.tar yourself: `pio run -e t4s3 -t webbundle` (it is written to `.pio/build/t4s3/web.tar`).

Web Files Update arrived in 1.9.1. Coming from an earlier version, either flash firmware.bin and littlefs.bin once (this erases lockouts and logs), or keep them:

1. Flash firmware.bin from the Update page and wait for the reboot.
2. Under Upload Individual File, upload update.html to `/update.html` and update.js to `/update.js` from the release's data folder, then reload the page.
3. Web Files Update now appears: install web.tar.

2.0.1 and later need both files, in order: firmware.bin first, then web.tar. Its web.tar holds the pages gzipped, which earlier firmware refuses. Going back to an earlier firmware afterwards shows "404 - Page not found" for its home page (`/`); the other pages still load. To fix it, upload index.html to `/index.html` and index2.html to `/index2.html` from the data folder under Upload Individual File.

2.0 changes how lockouts are stored. Lockouts from 1.9.x are converted on the first boot, but older firmware cannot read the new list or its backups: going back to 1.9.x starts with no lockouts. Download a backup from Lockout Backup on the Update page before upgrading if you might go back.

# Lockouts

A lockout mutes an alert from a known false source, such as a door opener or a speed sign, in one place: the same band, within the Frequency Match Window, and within the Lockout Radius. Lockouts need GPS. A locked-out alert is muted and, with Color Locked-Out Alerts on, shown in the Lockout Color. The display keeps up to 2000; Lockout Backup on the Update page saves and restores them.

**Manual lockouts.** Long-press an alert on the display to lock it out where you are. The display follows the alert until it ends and moves the lockout to where it was strongest. Manual lockouts stay until you delete them.

**Auto lockouts** (Lockouts page, Lockout Settings, Auto Lockouts; turn on *Enable Auto Lockouts*):

- **Learning.** A source heard in the same place on separate passes, at least *Learning Time* apart, becomes an auto lockout after *Passes to Learn* passes. Until then it is listed as *Learning* (tick *Show learning*) and does not mute. X and K, plus Ka if *Learn Ka* is on (off by default, since Ka is far more likely to be police); never laser. Only bands ticked in the lockout bands are learned, and only above 5 mph. A source still learning that is not heard again within *Keep Learning For* (7 to 90 days, default 30) is dropped.
- **Forgetting.** Driving through an auto lockout without hearing it is a quiet pass (moving, with GPS and the V1 connected, coming within half the radius). After *Quiet Passes to Forget* quiet passes in a row, at least Learning Time apart, it is deleted; hearing it again starts the count over. An auto lockout not heard for *Inactive Time* is deleted even if you never drive past it.
- **Keep** on the Lockouts page turns an auto lockout into a manual one, which is never forgotten.

The *5 minutes* Learning Time is for trying it out; a few hours keeps one trip past a source from counting twice.

# Screen layouts

The **Layout** page in the web interface moves and resizes what's on the main screen, changes fonts and hides elements, with no reboot or flashing. Pick a built-in layout or write your own in JSON, and preview it with a sample alert, in landscape or portrait, before you use it. Every layout has a portrait arrangement, used when Screen Orientation is set to portrait. See [docs/LAYOUTS.md](docs/LAYOUTS.md).

# Picking a case

Hopefully you have a 3d printer, or access to one! This will be updated once I've finished some designs that accommodate the hardware components.

# Sample images

No alerts:
![no alerts](./sample-images/IMG_1330.jpg)

Settings screen:
![settings](./sample-images/IMG_1331.jpg)

Single alert:
![single alert](./sample-images/IMG_1334.jpg)

Multi-alert:
[![Watch the video](https://img.youtube.com/vi/luYXhNcygPw/default.jpg)](https://www.youtube.com/watch?v=luYXhNcygPw)

Web UI:
![web 1](./sample-images/IMG_1337.PNG)

![web 2](./sample-images/IMG_1339.PNG)

![web 3](./sample-images/IMG_1340.PNG)

![web 4](./sample-images/IMG_1341.PNG)

# Debugging

In the event you'd like to debug or troubleshoot, your best bet is to open VScode, open the serial monitor and then connect your ESP32 device directly
to your laptop. The device will function as normal, but you'll have the added benefit of being able to see the debug functionality printed to your
console. That'll include some detailed information on the size of the alert table, the index of the alert triggered, the type of alert, band value,
direction, signal strength (front and rear), priority and junk alert status. There are LOTS of debug points available in the code if you look for them.

You can enable CPU/FPS visibility in lv_conf.h:
`#define LV_USE_PERF_MONITOR 1`

You can also enable debug mode in platformio.ini:
`build_type = debug` 
`monitor_filters = esp32_exception_decoder`