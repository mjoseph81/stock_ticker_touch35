# Touch 3.5 Stock Ticker (`stock_ticker_touch35`)

A real-time stock market dashboard for the **Waveshare ESP32-Touch-LCD-3.5-EN** (`480 × 320` ST7796 capacitive touch display) powered by LVGL, `Arduino_GFX`, and Yahoo Finance intraday data.

## Features

- **Pinned Market Indices:** Live price, dollar/percent change, and 5-minute intraday sparklines for **DJI** (`^DJI`) and **NASDAQ** (`^IXIC`).
- **Configurable Watchlist (Up to 12 Symbols):** Displays 4 stocks per page with live price, dollar/percent change, and color-coded intraday sparklines (emerald green for gains, coral red for losses).
- **Capacitive Touch & Physical Controls:**
  - **On-Screen `NEXT` Button:** Advances immediately to the next watchlist page (`P1/2`, `P2/2`, etc.).
  - **On-Screen `SETUP` Button:** Launches the Wi-Fi captive portal configuration mode.
  - **Physical `BOOT` Button (`GPIO 0`):** Short press advances the watchlist page; holding for 3 seconds enters Setup Mode.
- **Smart Backlight & Nighttime Power Saving:**
  - **Inactivity Dimming:** Automatically dims the backlight after a configurable period of inactivity (`15s` to `5m`, or `Off`).
  - **Daytime Readability (`7:00 AM – 5:00 PM`):** Dims after inactivity to save power while keeping quotes visible—never turns the display completely off during daytime hours.
  - **Nighttime Screen Off (`Before 7:00 AM` & `After 5:00 PM`):** Turns the backlight completely off (`0%`) after the configured screen-off timeout, and automatically wakes back up at `7:00 AM`.
  - **Touch-to-Wake:** Tapping anywhere on a dimmed or off screen immediately restores full brightness (`100%`) and consumes the wake tap so accidental button presses are prevented.
- **Captive Portal & LAN Web Configuration:** Configure Wi-Fi credentials, watchlist tickers, auto-cycle interval, quote refresh rate, screen dim/off timers, and timezone from any browser (`http://ticker.local` or the device's IP address).

---

## Hardware & Pinout

- **Board:** Waveshare ESP32-Touch-LCD-3.5-NE (ESP32-WROOM, 16MB Flash, ST7796 `480 × 320` SPI LCD, FT6336U I2C Capacitive Touch, TCA9554 I2C I/O Expander)

| Interface | Signal / Function | GPIO / Address |
| :--- | :--- | :--- |
| **SPI Display** | `DC` / `CS` / `SCK` / `MOSI` / `MISO` | `27` / `5` / `18` / `23` / `19` |
| **Backlight PWM** | LED Backlight Control | `GPIO 25` (`5 kHz`, 8-bit) |
| **I2C Bus** | `SDA` / `SCL` | `GPIO 21` / `GPIO 22` |
| **I2C Devices** | TCA9554 Expander / FT6336U Touch | `0x20` / `0x38` |
| **Button** | `BOOT` Button (Active LOW) | `GPIO 0` |

---

## Arduino IDE Settings

- **Board:** `ESP32 Dev Module`
- **Flash Size:** `16MB (128Mb)`
- **Partition Scheme:** `16M Flash (3MB APP/9.9MB FATFS)` *(or `16M Flash (2MB APP/12.5MB FATFS)`)*
- **PSRAM:** `Disabled` (uses a memory-safe 4-line LVGL draw buffer in internal SRAM)
- **Upload Speed:** `921600`

### Required Libraries
- `LVGL` (`v8.x` — configured with `Montserrat 12, 14, 16, 20, 28` fonts enabled in `lv_conf.h`)
- `GFX Library for Arduino` (`Arduino_GFX_Library`)
- `ArduinoJson` (`v7.x`)
- `TCA9554`

---

## Setup & Usage

1. **First Boot / Wi-Fi Setup:**
   - On first boot (or when tapping **`SETUP`** / holding **`BOOT`** for 3 seconds), the ticker creates a Wi-Fi access point named **`StockTicker-Setup`**.
   - Connect a phone or computer to `StockTicker-Setup` and open **`http://192.168.4.1`** in your browser.
2. **Configure Preferences:**
   - Select your Wi-Fi network (or click **Scan** / enter a hidden SSID), enter your password, and set your comma-separated watchlist symbols (up to 12).
   - Adjust **Auto-Cycle Watchlist Pages**, **Quote Data Refresh Interval**, **Screen Dim After Inactivity**, **Screen Off After Inactivity (Before 7 AM & After 5 PM)**, and **Timezone**, then click **Save & Reboot**.
3. **Updating Settings Later:**
   - Tap **`SETUP`** in the top-right corner of the display, or navigate directly to **`http://ticker.local`** (or the IP shown in the top status bar) while on the same Wi-Fi network.
