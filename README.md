# ESP32 3.5" Touch IPS Live Stock Ticker

A real-time, dark-themed stock market dashboard built for the **Waveshare ESP32-Touch-LCD-3.5-NE** development board (`480 × 320` landscape IPS display, `ST7796` SPI driver, `FT6336` capacitive touch, and `TCA9554` I/O expander).

Pinned index cards for the **Dow Jones Industrial Average (`^DJI`)** and **NASDAQ Composite (`^IXIC`)** sit at the top with color-coded point/percentage deltas and 5-minute intraday sparklines, while up to **12 custom watchlist tickers** cycle below in pages of 4.

## Features
* **Pinned Market Indices:** Live values, point and percentage changes (color-coded emerald/rose), comma formatting, and 5-minute intraday trend sparklines for **DJI** and **NASDAQ**.
* **Multi-Page Custom Watchlist:** Configure up to 12 stock symbols (4 displayed per page) with automatic page cycling (`Off`, `10s`, `15s`, `30s`, or `60s`) or manual stepping via the on-screen **`NEXT`** touch button or onboard **`BOOT`** button (`GPIO 0`).
* **Live Market Status Header:** NTP-synced clock displaying real US equity session state (`OPEN`, `PRE-MKT`, `AFTER-HRS`, or `CLOSED`) alongside the last quote update time and current page/IP indicator.
* **Touch & Captive Portal Setup UI:**
  * Launches a SoftAP (`StockTicker-Setup` at `http://192.168.4.1`) on first boot, Wi-Fi connection failure, tapping **`SETUP`** on the screen, or holding **`BOOT`** (`GPIO 0`) for **3 seconds**.
  * Scans nearby Wi-Fi networks with RSSI readouts, supports manual hidden SSID entry, includes a password visibility toggle, and remains accessible over LAN at `http://ticker.local` or `http://<board-ip>`.
* **Persistent NVS Storage:** Saves Wi-Fi credentials, watchlist symbols, quote refresh interval (`5s`, `10s`, `30s`, `60s`), auto-cycle speed, and timezone in flash via `Preferences`.

## Hardware & Pinout
* **Board:** Waveshare `ESP32-Touch-LCD-3.5-NE` (ESP32-WROOM / ESP32-D0WDR2-V3)
* **Display:** 3.5" IPS Color LCD (`480 × 320` landscape, `ST7796` driver)
* **Touch & Expander:** `FT6336` capacitive touch (`0x38`) and `TCA9554` I/O expander (`0x20`)

| Function | ESP32 GPIO | Notes |
| :--- | :--- | :--- |
| **LCD DC** | `GPIO 27` | SPI Data / Command |
| **LCD CS** | `GPIO 5` | SPI Chip Select |
| **LCD SCK** | `GPIO 18` | SPI Clock |
| **LCD MOSI** | `GPIO 23` | SPI Data Out |
| **LCD MISO** | `GPIO 19` | SPI Data In |
| **LCD Backlight** | `GPIO 25` | PWM Backlight Control (`5 kHz`, 8-bit) |
| **I2C SDA / SCL** | `GPIO 21` / `GPIO 22` | Shared by `FT6336` (`0x38`) and `TCA9554` (`0x20`) |
| **BOOT Button** | `GPIO 0` | Active LOW — Short press: next page; Hold 3s: Setup Mode |

## Project Structure
```text
stock_ticker_touch35/
├── stock_ticker_touch35.ino
├── README.md
└── .gitignore
