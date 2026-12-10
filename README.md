# ESP32-S3 4.2" RLCD Live Stock Ticker

A real-time, sunlight-readable monochrome stock market dashboard built for the **Waveshare ESP32-S3-RLCD-4.2** reflective LCD development board (`400 × 300` landscape, `ST7305` driver).

Pinned index cards for the **Dow Jones Industrial Average (`^DJI`)** and **NASDAQ Composite (`^IXIC`)** sit at the top with live intraday sparklines, while up to **12 custom watchlist tickers** cycle below in pages of 4—configured via an onboard dark-theme web portal.

## Features
* **Pinned Market Indices:** Live values, percent change, comma-formatted prices, and 5-minute intraday trend sparklines for **DJI** and **NASDAQ**.
* **Multi-Page Custom Watchlist:** Configure up to 12 stock symbols (4 displayed per page) with automatic page cycling (`Off`, `10s`, `15s`, `30s`, or `60s`) or manual page advancement via the onboard **KEY** button (`GPIO 18`).
* **Live Market Status Header:** NTP-synced clock displaying real US equity session state (`OPEN`, `PRE-MKT`, `AFTER-HRS`, or `CLOSED`) alongside the last quote update time and current page/IP indicator.
* **Captive Portal & LAN Web Setup UI:**
  * Automatically launches a SoftAP (`StockTicker-Setup` at `http://192.168.4.1`) on first boot, connection failure, or when holding the **KEY** button (`GPIO 18`) for **3 seconds**.
  * Scans nearby Wi-Fi networks with RSSI readouts, supports manual hidden SSID entry, includes a password visibility toggle, and remains accessible over LAN at `http://ticker.local` or `http://<board-ip>` to update symbols, refresh interval (`5s`, `10s`, `30s`, `60s`), auto-cycle speed, and timezone.
* **Persistent NVS Storage:** Stores Wi-Fi credentials, watchlist symbols, intervals, and timezone in non-volatile flash via `Preferences`.

## Hardware & Pinout
* **Board:** Waveshare `ESP32-S3-RLCD-4.2` (ESP32-S3R8, 16 MB Flash, 8 MB OPI PSRAM)
* **Display:** 4.2" Monochrome Reflective LCD (`400 × 300`, `ST7305` driver)

| Signal | ESP32-S3 GPIO | Notes |
| :--- | :--- | :--- |
| **RLCD MOSI** | `GPIO 12` | SPI Data |
| **RLCD SCLK** | `GPIO 11` | SPI Clock |
| **RLCD DC** | `GPIO 5` | Data / Command |
| **RLCD CS** | `GPIO 40` | Chip Select |
| **RLCD RST** | `GPIO 41` | Hardware Reset |
| **KEY Button** | `GPIO 18` | Active LOW — Short press: next page; Hold 3s: Setup Mode |
| **BOOT Button** | `GPIO 0` | Active LOW — Hold during power-on/USB plug-in for download mode |

## Project Files
Ensure the Waveshare display BSP files are present in the sketch folder alongside `stock_ticker.ino`:
```text
stock_ticker/
├── stock_ticker.ino
├── display_bsp.h
├── display_bsp.cpp
├── README.md
└── .gitignore
