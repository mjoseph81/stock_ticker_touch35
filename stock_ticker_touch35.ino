#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <SPI.h>
#include <Wire.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <time.h>
#include <lvgl.h>
#include <Arduino_GFX_Library.h>
#include "TCA9554.h"

// ================= WAVESHARE ESP32-TOUCH-LCD-3.5-NE HARDWARE =================
#define SDA_PIN    21
#define SCL_PIN    22
#define PWM_PIN    25
#define PWM_FREQ   5000
#define PWM_RES    8      // 0-255
#define CONFIG_BTN 0      // Onboard BOOT button (active LOW)

TCA9554 TCA(0x20);
Arduino_DataBus *bus = new Arduino_ESP32SPI(27, 5, 18, 23, 19);
Arduino_GFX *gfx = new Arduino_ST7796(bus, GFX_NOT_DEFINED, 1, true);

// ================= CONFIG & NVS GLOBALS =================
Preferences prefs;
WebServer server(80);
DNSServer dnsServer;

const char* AP_SSID    = "StockTicker-Setup";
const char* NTP_SERVER = "pool.ntp.org";
const char* DEFAULT_TZ = "EST5EDT,M3.2.0,M11.1.0";

String cfg_ssid      = "";
String cfg_pass      = "";
String cfg_tz        = DEFAULT_TZ;
String cfg_symbols   = "AAPL,NVDA,MSFT,TSLA,AMZN,GOOGL,META,AMD";
int    cfg_refresh   = 30;  // Quote fetch interval in seconds (5, 10, 30, or 60)
int    cfg_cycle_sec = 15;  // Auto-cycle interval in seconds (0 = manual only)
int    cfg_dim_sec   = 60;  // Screen dim timeout in seconds (0 = never dim)
int    cfg_off_sec   = 300; // Screen off timeout in seconds (only active before 7 AM & after 5 PM)
String scannedSsidOptions = "";

// ================= BACKLIGHT & TIMEOUT STATE =================
const uint8_t BRIGHTNESS_FULL = 255;
const uint8_t BRIGHTNESS_DIM  = 20;

volatile unsigned long lastUserActivityMs = 0;
volatile bool is_dimmed = false;
volatile bool is_off    = false;

// ================= MEMORY-SAFE LVGL BUFFERS (480x320 WROOM) =================
static const uint32_t screenWidth  = 480;
static const uint32_t screenHeight = 320;
static lv_disp_draw_buf_t draw_buf;
static lv_color_t buf[screenWidth * 4]; // 4-line buffer for ESP32-WROOM SRAM stability

// Dark Slate Theme Palette
#define COL_BG        lv_color_hex(0x0f172a)
#define COL_CARD      lv_color_hex(0x1e293b)
#define COL_BORDER    lv_color_hex(0x334155)
#define COL_TEXT      lv_color_hex(0xf8fafc)
#define COL_MUTED     lv_color_hex(0x94a3b8)
#define COL_GAIN      lv_color_hex(0x34d399)
#define COL_LOSS      lv_color_hex(0xfb7185)

// Dashboard LVGL Widgets
lv_obj_t *lbl_header_status;
lv_obj_t *lbl_header_ip;

// Index Cards (0 = DJI, 1 = NASDAQ)
lv_obj_t *lbl_idx_name[2];
lv_obj_t *lbl_idx_price[2];
lv_obj_t *lbl_idx_chg[2];
lv_obj_t *chart_idx[2];
lv_chart_series_t *ser_idx[2];

// Watchlist Rows (4 visible rows per page, up to 12 configured symbols)
static const int ROWS_PER_PAGE = 4;
static const int MAX_WATCH     = 12;

lv_obj_t *row_watch[ROWS_PER_PAGE];
lv_obj_t *lbl_watch_sym[ROWS_PER_PAGE];
lv_obj_t *lbl_watch_price[ROWS_PER_PAGE];
lv_obj_t *lbl_watch_chg[ROWS_PER_PAGE];
lv_obj_t *chart_watch[ROWS_PER_PAGE];
lv_chart_series_t *ser_watch[ROWS_PER_PAGE];

// Setup / Status Overlay Screen
lv_obj_t *overlay_box;
lv_obj_t *lbl_overlay_title;
lv_obj_t *lbl_overlay_body;

unsigned long holdStartMs              = 0;
bool configTriggeredThisPress          = false;
unsigned long lastCycleMs              = 0;
volatile bool firstPollDone            = false;
volatile bool manualPageStepRequested  = false;
volatile bool setupModeRequested       = false;
volatile bool quotesReadyToRender      = false;
volatile bool pauseBackgroundFetch     = false;
int currentPage                        = 0;

struct QuoteData {
  String symbol;
  String label;
  double price = 0.0;
  double prevClose = 0.0;
  double valChange = 0.0;
  double pctChange = 0.0;
  bool valid = false;
  static const int MAX_PTS = 85; // Full 6.5-hr session at 5m intervals + prevClose
  lv_coord_t points[MAX_PTS];
  int pointCount = 0;
};

// Active display buffers (read by Core 1 UI) & staging buffers (written by Core 0 network task)
QuoteData idxQuotes[2];
QuoteData watchQuotes[MAX_WATCH];
QuoteData stagedIdxQuotes[2];
QuoteData stagedWatchQuotes[MAX_WATCH];
int watchCount = 0;

// Persistent global Y-arrays for LVGL sparkline charts (never stack-allocated)
lv_coord_t idxChartPoints[2][QuoteData::MAX_PTS];
lv_coord_t watchChartPoints[ROWS_PER_PAGE][QuoteData::MAX_PTS];

SemaphoreHandle_t quoteMutex = NULL;
TaskHandle_t fetchTaskHandle = NULL;

// ================= BACKLIGHT & TIMEOUT HELPERS =================
void set_brightness(uint8_t b) {
  ledcWrite(PWM_PIN, b);
}

void wakeScreenIfNeeded() {
  lastUserActivityMs = millis();

  if (is_off || is_dimmed) {
    set_brightness(BRIGHTNESS_FULL);
    is_off    = false;
    is_dimmed = false;
  }
}

void setup_backlight() {
  ledcAttach(PWM_PIN, PWM_FREQ, PWM_RES);
  set_brightness(BRIGHTNESS_FULL);
  lastUserActivityMs = millis();
}

// Returns true before 7:00 AM (hour < 7) or at/after 5:00 PM (hour >= 17)
bool isNightOffWindow() {
  struct tm timeinfo;
  if (!getLocalTime(&timeinfo, 10)) {
    return false; // If NTP hasn't synced yet, never turn the screen completely off
  }
  return (timeinfo.tm_hour < 7 || timeinfo.tm_hour >= 17);
}

void handle_screen_timeout() {
  if (!firstPollDone) return;

  unsigned long inactiveMs = millis() - lastUserActivityMs;
  bool allowScreenOff = isNightOffWindow();

  unsigned long dimLimitMs = (cfg_dim_sec > 0) ? ((unsigned long)cfg_dim_sec * 1000UL) : 0;
  unsigned long offLimitMs = (cfg_off_sec > 0) ? ((unsigned long)cfg_off_sec * 1000UL) : 0;

  if (dimLimitMs > 0 && offLimitMs > 0 && offLimitMs <= dimLimitMs) {
    offLimitMs = dimLimitMs + 30000UL;
  }

  // 1. Night window (before 7:00 AM or after 5:00 PM): allow turning screen OFF
  if (allowScreenOff && offLimitMs > 0 && inactiveMs >= offLimitMs) {
    if (!is_off) {
      set_brightness(0);
      is_off    = true;
      is_dimmed = true;
    }
    return;
  }

  // If 7:00 AM just arrived while screen was OFF, bring it up to dimmed or full state
  if (!allowScreenOff && is_off) {
    is_off = false;
    if (dimLimitMs > 0 && inactiveMs >= dimLimitMs) {
      set_brightness(BRIGHTNESS_DIM);
      is_dimmed = true;
    } else {
      set_brightness(BRIGHTNESS_FULL);
      is_dimmed = false;
    }
    return;
  }

  // 2. Dim after configurable inactivity (applies both daytime and nighttime)
  if (dimLimitMs > 0 && inactiveMs >= dimLimitMs) {
    if (!is_dimmed && !is_off) {
      set_brightness(BRIGHTNESS_DIM);
      is_dimmed = true;
    }
    return;
  }

  // 3. Active window: ensure full brightness
  if (is_dimmed || is_off) {
    set_brightness(BRIGHTNESS_FULL);
    is_dimmed = false;
    is_off    = false;
  }
}

// ================= DIRECT I2C TOUCH POLLING (NON-BLOCKING) =================
void pollTouchDirect() {
  static bool wasPressed      = false;
  static bool wokeOnThisTouch = false;
  static int16_t lastX        = 0;
  static int16_t lastY        = 0;

  Wire.beginTransmission(0x38);
  Wire.write(0x02);
  if (Wire.endTransmission() != 0) return;

  uint8_t readBytes = Wire.requestFrom(0x38, (uint8_t)5);
  if (readBytes == 5) {
    uint8_t touch_count = Wire.read();

    if (touch_count > 0 && touch_count <= 2) {
      if (!wasPressed) {
        wokeOnThisTouch = (is_dimmed || is_off);
        wakeScreenIfNeeded();
      } else {
        lastUserActivityMs = millis();
      }

      uint8_t x_h = Wire.read();
      uint8_t x_l = Wire.read();
      uint8_t y_h = Wire.read();
      uint8_t y_l = Wire.read();

      int16_t raw_x = ((x_h & 0x0f) << 8) | x_l;
      int16_t raw_y = ((y_h & 0x0f) << 8) | y_l;

      int16_t final_x = raw_y;
      int16_t final_y = 320 - raw_x;

      if (final_x >= 0 && final_x < 480 && final_y >= 0 && final_y < 320) {
        wasPressed = true;
        lastX      = final_x;
        lastY      = final_y;
        return;
      }
    }
  }

  if (wasPressed) {
    wasPressed = false;
    if (!wokeOnThisTouch && lastY <= 48) {
      if (lastX >= 402) {
        manualPageStepRequested = true;
      } else if (lastX >= 324 && lastX < 402) {
        setupModeRequested = true;
      }
    }
    wokeOnThisTouch = false;
  }
}

void my_touchpad_read(lv_indev_drv_t *indev_driver, lv_indev_data_t *data) {
  data->state = LV_INDEV_STATE_REL;
}

// ================= NUMBER FORMATTING WITH COMMAS =================
String formatWithCommas(double val, bool dollarPrefix) {
  char raw[32];
  snprintf(raw, sizeof(raw), "%.2f", fabs(val));
  String s(raw);

  int dotIdx = s.indexOf('.');
  String intPart = (dotIdx >= 0) ? s.substring(0, dotIdx) : s;
  String decPart = (dotIdx >= 0) ? s.substring(dotIdx) : "";

  String formattedInt = "";
  int count = 0;
  for (int i = intPart.length() - 1; i >= 0; i--) {
    formattedInt = intPart[i] + formattedInt;
    count++;
    if (count % 3 == 0 && i > 0) {
      formattedInt = "," + formattedInt;
    }
  }

  String prefix = (val < 0 ? "-" : "");
  if (dollarPrefix) prefix += "$";
  return prefix + formattedInt + decPart;
}

String formatChangePair(double valChg, double pctChg, bool dollarPrefix) {
  const char* sign = (valChg >= 0.0) ? "+" : "-";
  char valPart[24];
  snprintf(valPart, sizeof(valPart), "%s%s%.2f", sign, dollarPrefix ? "$" : "", fabs(valChg));

  char fullBuf[40];
  snprintf(fullBuf, sizeof(fullBuf), "%s (%s%.2f%%)", valPart, (pctChg >= 0.0) ? "+" : "", pctChg);
  return String(fullBuf);
}

// ================= LVGL DISPLAY DRIVER =================
void my_disp_flush(lv_disp_drv_t *d, const lv_area_t *a, lv_color_t *c) {
  uint32_t w = (a->x2 - a->x1 + 1);
  uint32_t h = (a->y2 - a->y1 + 1);
  gfx->draw16bitRGBBitmap(a->x1, a->y1, (uint16_t *)&c->full, w, h);
  lv_disp_flush_ready(d);
}

void renderScreenNow() {
  lv_obj_invalidate(lv_scr_act());
  lv_tick_inc(20);
  lv_timer_handler();
}

void showOverlay(const String& title, const String& body) {
  wakeScreenIfNeeded();
  lv_label_set_text(lbl_overlay_title, title.c_str());
  lv_label_set_text(lbl_overlay_body, body.c_str());
  lv_obj_clear_flag(overlay_box, LV_OBJ_FLAG_HIDDEN);
  renderScreenNow();
}

void hideOverlay() {
  lv_obj_add_flag(overlay_box, LV_OBJ_FLAG_HIDDEN);
}

// ================= BUTTON & PAGE HELPERS =================
bool isConfigTriggerHeld() {
  return (digitalRead(CONFIG_BTN) == LOW);
}

int getTotalPages() {
  if (watchCount <= 0) return 1;
  return (watchCount + ROWS_PER_PAGE - 1) / ROWS_PER_PAGE;
}

void advanceToNextPage() {
  int total = getTotalPages();
  if (total <= 1) {
    currentPage = 0;
    return;
  }
  currentPage++;
  if (currentPage >= total || currentPage < 0) {
    currentPage = 0;
  }
}

// ================= WIFI SCAN & CAPTIVE PORTAL =================
void scanAvailableNetworks() {
  WiFi.disconnect(true);
  delay(100);
  WiFi.mode(WIFI_STA);
  delay(100);

  int n = WiFi.scanNetworks();
  scannedSsidOptions = "";

  String seen[32];
  int seenCount = 0;

  for (int i = 0; i < n && seenCount < 32; i++) {
    String ssid = WiFi.SSID(i);
    if (ssid.length() == 0) continue;

    bool duplicate = false;
    for (int j = 0; j < seenCount; j++) {
      if (seen[j] == ssid) {
        duplicate = true;
        break;
      }
    }
    if (duplicate) continue;
    seen[seenCount++] = ssid;

    String selected = (ssid == cfg_ssid) ? " selected" : "";
    int rssi = WiFi.RSSI(i);
    scannedSsidOptions += "<option value=\"" + ssid + "\"" + selected + ">" +
                          ssid + " (" + String(rssi) + " dBm)</option>\n";
  }

  WiFi.scanDelete();
}

String buildConfigHtml(bool includeWifiScan) {
  String html = "";
  html += "<!DOCTYPE html><html><head>";
  html += "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">";
  html += "<title>Touch 3.5 Stock Ticker Setup</title>";
  html += "<style>";
  html += "body{font-family:-apple-system,sans-serif;background:#1e293b;color:#f8fafc;padding:20px;}";
  html += ".card{max-width:420px;margin:0 auto;background:#0f172a;padding:24px;border-radius:10px;box-shadow:0 4px 12px rgba(0,0,0,0.4);}";
  html += "h2{margin-top:0;text-align:center;}";
  html += "label{display:block;margin-top:14px;font-size:14px;color:#94a3b8;}";
  html += "input[type=\"text\"],input[type=\"password\"],select{width:100%;padding:10px;margin-top:6px;border-radius:6px;border:1px solid #334155;background:#1e293b;color:#fff;box-sizing:border-box;font-size:16px;}";
  html += ".hint{font-size:12px;color:#64748b;margin-top:4px;}";
  html += ".show-pass{display:flex;align-items:center;gap:8px;margin-top:8px;font-size:14px;color:#cbd5e1;cursor:pointer;}";
  html += ".show-pass input{width:auto;margin:0;}";
  html += ".row{display:flex;gap:8px;align-items:center;margin-top:6px;}";
  html += ".row select{margin-top:0;flex:1;}";
  html += ".rescan{width:auto;margin-top:0;padding:10px 14px;background:#334155;font-size:14px;}";
  html += ".rescan:hover{background:#475569;}";
  html += "button{width:100%;margin-top:22px;padding:12px;background:#2563eb;color:#fff;border:none;border-radius:6px;font-size:16px;font-weight:bold;cursor:pointer;}";
  html += "button:hover{background:#1d4ed8;}";
  html += "</style></head><body><div class=\"card\">";
  html += "<h2>Touch 3.5 Stock Ticker Setup</h2>";
  html += "<form action=\"/save\" method=\"POST\">";

  html += "<label>Wi-Fi Network (SSID)</label><div class=\"row\">";
  html += "<select id=\"ssid_select\" name=\"ssid_select\" onchange=\"toggleManualSsid()\">";

  if (includeWifiScan && scannedSsidOptions.length() > 0) {
    html += scannedSsidOptions;
  } else if (cfg_ssid.length() > 0) {
    html += "<option value=\"" + cfg_ssid + "\" selected>" + cfg_ssid + " (Current)</option>";
  }

  html += "<option value=\"__manual__\">Other (Enter manually)...</option>";
  html += "</select>";
  html += "<button type=\"button\" class=\"rescan\" onclick=\"location.href='/rescan'\">Scan</button>";
  html += "</div>";

  html += "<input type=\"text\" id=\"ssid_manual\" name=\"ssid_manual\" value=\"" + cfg_ssid + "\" placeholder=\"Enter hidden SSID\" style=\"display:none;margin-top:8px;\">";

  html += "<label>Wi-Fi Password</label>";
  html += "<input type=\"password\" id=\"pass\" name=\"pass\" value=\"" + cfg_pass + "\" placeholder=\"Enter Wi-Fi Password\">";
  html += "<label class=\"show-pass\"><input type=\"checkbox\" onclick=\"var p=document.getElementById('pass');p.type=this.checked?'text':'password';\"> Show password</label>";

  html += "<label>Watchlist Stock Symbols (Up to 12)</label>";
  html += "<input type=\"text\" name=\"symbols\" value=\"" + cfg_symbols + "\" placeholder=\"AAPL, NVDA, MSFT, TSLA, AMZN, GOOGL\">";
  html += "<div class=\"hint\">Tap NEXT on screen or press BOOT to advance pages. Tap SETUP or hold BOOT 3s for Setup Mode.</div>";

  html += "<label>Auto-Cycle Watchlist Pages</label><select name=\"cycle_sec\">";
  html += "<option value=\"0\""  + String(cfg_cycle_sec == 0  ? " selected" : "") + ">Off (Manual only)</option>";
  html += "<option value=\"10\"" + String(cfg_cycle_sec == 10 ? " selected" : "") + ">Every 10 seconds</option>";
  html += "<option value=\"15\"" + String(cfg_cycle_sec == 15 ? " selected" : "") + ">Every 15 seconds</option>";
  html += "<option value=\"30\"" + String(cfg_cycle_sec == 30 ? " selected" : "") + ">Every 30 seconds</option>";
  html += "<option value=\"60\"" + String(cfg_cycle_sec == 60 ? " selected" : "") + ">Every 60 seconds</option>";
  html += "</select>";

  html += "<label>Quote Data Refresh Interval</label><select name=\"refresh\">";
  html += "<option value=\"5\""  + String(cfg_refresh == 5  ? " selected" : "") + ">Every 5 seconds</option>";
  html += "<option value=\"10\"" + String(cfg_refresh == 10 ? " selected" : "") + ">Every 10 seconds</option>";
  html += "<option value=\"30\"" + String(cfg_refresh == 30 ? " selected" : "") + ">Every 30 seconds</option>";
  html += "<option value=\"60\"" + String(cfg_refresh == 60 ? " selected" : "") + ">Every 60 seconds</option>";
  html += "</select>";

  html += "<label>Screen Dim After Inactivity</label><select name=\"dim_sec\">";
  html += "<option value=\"0\""   + String(cfg_dim_sec == 0   ? " selected" : "") + ">Off (Always full brightness)</option>";
  html += "<option value=\"15\""  + String(cfg_dim_sec == 15  ? " selected" : "") + ">15 seconds</option>";
  html += "<option value=\"30\""  + String(cfg_dim_sec == 30  ? " selected" : "") + ">30 seconds</option>";
  html += "<option value=\"60\""  + String(cfg_dim_sec == 60  ? " selected" : "") + ">1 minute</option>";
  html += "<option value=\"120\"" + String(cfg_dim_sec == 120 ? " selected" : "") + ">2 minutes</option>";
  html += "<option value=\"300\"" + String(cfg_dim_sec == 300 ? " selected" : "") + ">5 minutes</option>";
  html += "</select>";

  html += "<label>Screen Off After Inactivity (Before 7 AM &amp; After 5 PM)</label><select name=\"off_sec\">";
  html += "<option value=\"0\""   + String(cfg_off_sec == 0   ? " selected" : "") + ">Never turn off (Dim only)</option>";
  html += "<option value=\"60\""  + String(cfg_off_sec == 60  ? " selected" : "") + ">1 minute</option>";
  html += "<option value=\"120\"" + String(cfg_off_sec == 120 ? " selected" : "") + ">2 minutes</option>";
  html += "<option value=\"300\"" + String(cfg_off_sec == 300 ? " selected" : "") + ">5 minutes</option>";
  html += "<option value=\"600\"" + String(cfg_off_sec == 600 ? " selected" : "") + ">10 minutes</option>";
  html += "</select>";
  html += "<div class=\"hint\">Between 7:00 AM and 5:00 PM, the display only dims and stays readable.</div>";

  html += "<label>Timezone</label><select name=\"tz\">";
  html += "<option value=\"EST5EDT,M3.2.0,M11.1.0\"" + String(cfg_tz == "EST5EDT,M3.2.0,M11.1.0" ? " selected" : "") + ">US Eastern (EST/EDT)</option>";
  html += "<option value=\"CST6CDT,M3.2.0,M11.1.0\"" + String(cfg_tz == "CST6CDT,M3.2.0,M11.1.0" ? " selected" : "") + ">US Central (CST/CDT)</option>";
  html += "<option value=\"MST7MDT,M3.2.0,M11.1.0\"" + String(cfg_tz == "MST7MDT,M3.2.0,M11.1.0" ? " selected" : "") + ">US Mountain (MST/MDT)</option>";
  html += "<option value=\"PST8PDT,M3.2.0,M11.1.0\"" + String(cfg_tz == "PST8PDT,M3.2.0,M11.1.0" ? " selected" : "") + ">US Pacific (PST/PDT)</option>";
  html += "<option value=\"UTC0\""                   + String(cfg_tz == "UTC0"                   ? " selected" : "") + ">UTC</option>";
  html += "</select>";

  html += "<button type=\"submit\">Save &amp; Reboot</button>";
  html += "</form></div>";
  html += "<script>";
  html += "function toggleManualSsid(){var s=document.getElementById('ssid_select'),m=document.getElementById('ssid_manual');m.style.display=(s.value==='__manual__')?'block':'none';m.required=(s.value==='__manual__');}";
  html += "toggleManualSsid();";
  html += "</script></body></html>";

  return html;
}

void handleRoot() {
  server.send(200, "text/html", buildConfigHtml(true));
}

void handleSave() {
  String newSsid = server.arg("ssid_select");
  if (newSsid == "__manual__") {
    newSsid = server.arg("ssid_manual");
  }
  newSsid.trim();

  if (newSsid.length() > 0) {
    String newPass  = server.arg("pass");
    String newTz    = server.arg("tz");
    String newSyms  = server.arg("symbols");
    int newRefresh  = server.arg("refresh").toInt();
    int newCycleSec = server.arg("cycle_sec").toInt();
    int newDimSec   = server.arg("dim_sec").toInt();
    int newOffSec   = server.arg("off_sec").toInt();

    if (newRefresh < 5)  newRefresh = 30;
    if (newCycleSec < 0) newCycleSec = 0;
    if (newDimSec < 0)   newDimSec = 0;
    if (newOffSec < 0)   newOffSec = 0;

    newSyms.toUpperCase();
    newSyms.replace(" ", "");
    while (newSyms.startsWith(",")) newSyms.remove(0, 1);
    while (newSyms.endsWith(","))   newSyms.remove(newSyms.length() - 1);

    prefs.begin("stock_ticker", false);
    prefs.putString("ssid", newSsid);
    prefs.putString("pass", newPass);
    prefs.putString("symbols", newSyms);
    prefs.putInt("refresh", newRefresh);
    prefs.putInt("cycle_sec", newCycleSec);
    prefs.putInt("dim_sec", newDimSec);
    prefs.putInt("off_sec", newOffSec);
    if (newTz.length() > 0) {
      prefs.putString("tz", newTz);
    }
    prefs.end();

    server.send(200, "text/html",
      "<html><body style='font-family:-apple-system,sans-serif;background:#0f172a;color:#f8fafc;text-align:center;padding:40px;'>"
      "<h2>Settings Saved!</h2><p>Rebooting Stock Ticker...</p></body></html>");

    showOverlay("SAVED", "Settings saved!\nRebooting Stock Ticker...");
    delay(1500);
    ESP.restart();
  } else {
    server.send(400, "text/plain", "Missing SSID");
  }
}

void enterConfigMode() {
  pauseBackgroundFetch = true;
  wakeScreenIfNeeded();
  Serial.println("[CFG] Scanning Wi-Fi networks...");
  showOverlay("SETUP MODE", "Scanning nearby Wi-Fi networks...\nPlease wait...");

  scanAvailableNetworks();

  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_SSID);

  IPAddress apIP = WiFi.softAPIP();
  Serial.print("[CFG] AP IP: ");
  Serial.println(apIP);

  String msg = "1. Connect phone/PC to Wi-Fi:\n" + String(AP_SSID) +
               "\n\n2. Open browser to:\nhttp://" + apIP.toString() +
               "\n\nWaiting for configuration...";
  showOverlay("SETUP MODE", msg);

  dnsServer.start(53, "*", apIP);

  server.on("/", HTTP_GET, handleRoot);
  server.on("/rescan", HTTP_GET, []() {
    WiFi.softAPdisconnect(true);
    scanAvailableNetworks();
    WiFi.mode(WIFI_AP);
    WiFi.softAP(AP_SSID);
    server.sendHeader("Location", "/");
    server.send(302, "text/plain", "");
  });
  server.on("/save", HTTP_POST, handleSave);
  server.onNotFound(handleRoot);
  server.begin();

  while (true) {
    dnsServer.processNextRequest();
    server.handleClient();
    delay(5);
  }
}

// ================= YAHOO FINANCE DATA FETCHER (RUNS ON CORE 0) =================
void parseWatchSymbols() {
  watchCount = 0;
  int start = 0;
  while (start < (int)cfg_symbols.length() && watchCount < MAX_WATCH) {
    int comma = cfg_symbols.indexOf(',', start);
    String token = (comma == -1) ? cfg_symbols.substring(start) : cfg_symbols.substring(start, comma);
    token.trim();
    if (token.length() > 0) {
      watchQuotes[watchCount].symbol = token;
      watchQuotes[watchCount].label  = token;
      stagedWatchQuotes[watchCount].symbol = token;
      stagedWatchQuotes[watchCount].label  = token;
      watchCount++;
    }
    if (comma == -1) break;
    start = comma + 1;
  }
}

bool fetchYahooQuote(QuoteData &q) {
  if (WiFi.status() != WL_CONNECTED || pauseBackgroundFetch) {
    return false;
  }

  WiFiClientSecure client;
  client.setInsecure();

  HTTPClient http;
  String encodedSym = q.symbol;
  encodedSym.replace("^", "%5E");

  String url = "https://query1.finance.yahoo.com/v8/finance/chart/" + encodedSym + "?interval=5m&range=1d";
  http.setUserAgent("Mozilla/5.0");
  http.setTimeout(5000);

  if (!http.begin(client, url)) {
    return false;
  }

  int code = http.GET();
  if (code != 200) {
    Serial.printf("[HTTP] %s failed: %d\n", q.symbol.c_str(), code);
    http.end();
    return false;
  }

  String payload = http.getString();
  http.end();

  JsonDocument filter;
  filter["chart"]["result"][0]["meta"]["regularMarketPrice"] = true;
  filter["chart"]["result"][0]["meta"]["chartPreviousClose"] = true;
  filter["chart"]["result"][0]["indicators"]["quote"][0]["close"] = true;

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, payload, DeserializationOption::Filter(filter));
  if (err) {
    Serial.printf("[JSON] %s error: %s\n", q.symbol.c_str(), err.c_str());
    return false;
  }

  JsonObject result = doc["chart"]["result"][0];
  if (result.isNull()) return false;

  q.price     = result["meta"]["regularMarketPrice"] | 0.0;
  q.prevClose = result["meta"]["chartPreviousClose"] | q.price;
  if (q.prevClose > 0.0) {
    q.valChange = q.price - q.prevClose;
    q.pctChange = (q.valChange / q.prevClose) * 100.0;
  } else {
    q.valChange = 0.0;
    q.pctChange = 0.0;
  }

  JsonArray closes = result["indicators"]["quote"][0]["close"];
  double rawVals[100];
  int rawCount = 0;
  double minVal = 1e12, maxVal = -1e12;

  if (q.prevClose > 0.0) {
    rawVals[rawCount++] = q.prevClose;
    minVal = q.prevClose;
    maxVal = q.prevClose;
  }

  for (JsonVariant v : closes) {
    if (!v.isNull() && rawCount < 100) {
      double val = v.as<double>();
      rawVals[rawCount++] = val;
      if (val < minVal) minVal = val;
      if (val > maxVal) maxVal = val;
    }
  }

  if (q.price > 0.0 && rawCount > 0 && rawCount < 100) {
    if (fabs(rawVals[rawCount - 1] - q.price) > 0.0001) {
      rawVals[rawCount++] = q.price;
      if (q.price < minVal) minVal = q.price;
      if (q.price > maxVal) maxVal = q.price;
    }
  }

  q.pointCount = 0;
  if (rawCount >= 2) {
    double span = maxVal - minVal;
    if (span < 0.0001) span = 1.0;
    int step = (rawCount > QuoteData::MAX_PTS) ? ((rawCount + QuoteData::MAX_PTS - 1) / QuoteData::MAX_PTS) : 1;
    for (int i = 0; i < rawCount && q.pointCount < QuoteData::MAX_PTS; i += step) {
      int scaled = (int)(((rawVals[i] - minVal) / span) * 80.0) + 10;
      q.points[q.pointCount++] = constrain(scaled, 8, 92);
    }
  }

  q.valid = (q.price > 0.0);
  return q.valid;
}

void quoteFetchTask(void *pvParameters) {
  for (;;) {
    if (!pauseBackgroundFetch && WiFi.status() == WL_CONNECTED) {
      unsigned long cycleStart = millis();

      for (int i = 0; i < 2; i++) {
        if (pauseBackgroundFetch) break;
        fetchYahooQuote(stagedIdxQuotes[i]);
        vTaskDelay(pdMS_TO_TICKS(20));
      }

      for (int i = 0; i < watchCount; i++) {
        if (pauseBackgroundFetch) break;
        fetchYahooQuote(stagedWatchQuotes[i]);
        vTaskDelay(pdMS_TO_TICKS(20));
      }

      if (!pauseBackgroundFetch && quoteMutex != NULL) {
        if (xSemaphoreTake(quoteMutex, pdMS_TO_TICKS(200)) == pdTRUE) {
          for (int i = 0; i < 2; i++) {
            idxQuotes[i] = stagedIdxQuotes[i];
          }
          for (int i = 0; i < watchCount; i++) {
            watchQuotes[i] = stagedWatchQuotes[i];
          }
          quotesReadyToRender = true;
          firstPollDone       = true;
          xSemaphoreGive(quoteMutex);
        }
      }

      unsigned long elapsed = millis() - cycleStart;
      unsigned long targetInterval = (unsigned long)cfg_refresh * 1000UL;
      unsigned long waitMs = (elapsed < targetInterval) ? (targetInterval - elapsed) : 1000UL;
      vTaskDelay(pdMS_TO_TICKS(waitMs));
    } else {
      vTaskDelay(pdMS_TO_TICKS(200));
    }
  }
}

// ================= MARKET STATUS HELPER =================
String getMarketStatusLabel(const struct tm &t) {
  if (t.tm_wday == 0 || t.tm_wday == 6) {
    return "CLOSED";
  }

  int minsSinceMidnight = (t.tm_hour * 60) + t.tm_min;
  int preMarketOpen  = 4 * 60;          // 4:00 AM
  int regularOpen    = (9 * 60) + 30;   // 9:30 AM
  int regularClose   = 16 * 60;         // 4:00 PM
  int afterHrsClose  = 20 * 60;         // 8:00 PM

  if (minsSinceMidnight >= regularOpen && minsSinceMidnight < regularClose) {
    return "OPEN";
  } else if (minsSinceMidnight >= preMarketOpen && minsSinceMidnight < regularOpen) {
    return "PRE-MKT";
  } else if (minsSinceMidnight >= regularClose && minsSinceMidnight < afterHrsClose) {
    return "AFTER-HRS";
  }
  return "CLOSED";
}

// ================= BUILD UI (FULL 480x320 DARK SLATE TOUCH DASHBOARD) =================
lv_obj_t* createSparkline(lv_obj_t *parent, int w, int h, lv_chart_series_t **outSeries) {
  lv_obj_t *chart = lv_chart_create(parent);
  lv_obj_set_size(chart, w, h);
  lv_chart_set_type(chart, LV_CHART_TYPE_LINE);
  lv_chart_set_point_count(chart, 24);
  lv_chart_set_range(chart, LV_CHART_AXIS_PRIMARY_Y, 0, 100);
  lv_chart_set_div_line_count(chart, 0, 0);
  lv_obj_set_style_bg_color(chart, COL_BG, 0);
  lv_obj_set_style_border_color(chart, COL_BORDER, 0);
  lv_obj_set_style_border_width(chart, 1, 0);
  lv_obj_set_style_pad_all(chart, 2, 0);
  lv_obj_set_style_size(chart, 0, LV_PART_INDICATOR);
  lv_obj_set_style_line_width(chart, 2, LV_PART_ITEMS);
  lv_obj_clear_flag(chart, LV_OBJ_FLAG_CLICKABLE);

  *outSeries = lv_chart_add_series(chart, COL_GAIN, LV_CHART_AXIS_PRIMARY_Y);
  return chart;
}

void setup_ui() {
  lv_obj_t *scr = lv_scr_act();
  lv_obj_set_style_bg_color(scr, COL_BG, 0);
  lv_obj_set_style_pad_all(scr, 0, 0);
  lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

  // --- Top Header Bar (y: 4..38) ---
  lbl_header_status = lv_label_create(scr);
  lv_label_set_text(lbl_header_status, "STARTING...");
  lv_obj_set_style_text_color(lbl_header_status, COL_TEXT, 0);
  lv_obj_set_style_text_font(lbl_header_status, &lv_font_montserrat_12, 0);
  lv_obj_set_pos(lbl_header_status, 8, 12);

  lbl_header_ip = lv_label_create(scr);
  lv_label_set_text(lbl_header_ip, "P1/1");
  lv_obj_set_style_text_color(lbl_header_ip, COL_MUTED, 0);
  lv_obj_set_style_text_font(lbl_header_ip, &lv_font_montserrat_12, 0);
  lv_obj_set_pos(lbl_header_ip, 156, 12);

  // Visual touch buttons aligned to direct hit-zones in pollTouchDirect():
  // SETUP zone: x = 324..401, y = 0..48
  // NEXT zone:  x = 402..479, y = 0..48
  lv_obj_t *btn_setup = lv_btn_create(scr);
  lv_obj_set_size(btn_setup, 70, 32);
  lv_obj_set_pos(btn_setup, 328, 5);
  lv_obj_set_style_bg_color(btn_setup, lv_color_hex(0x1d4ed8), 0);
  lv_obj_set_style_radius(btn_setup, 5, 0);
  lv_obj_set_style_pad_all(btn_setup, 0, 0);

  lv_obj_t *lbl_setup = lv_label_create(btn_setup);
  lv_label_set_text(lbl_setup, "SETUP");
  lv_obj_set_style_text_font(lbl_setup, &lv_font_montserrat_14, 0);
  lv_obj_center(lbl_setup);

  lv_obj_t *btn_next = lv_btn_create(scr);
  lv_obj_set_size(btn_next, 70, 32);
  lv_obj_set_pos(btn_next, 404, 5);
  lv_obj_set_style_bg_color(btn_next, COL_BORDER, 0);
  lv_obj_set_style_radius(btn_next, 5, 0);
  lv_obj_set_style_pad_all(btn_next, 0, 0);

  lv_obj_t *lbl_next = lv_label_create(btn_next);
  lv_label_set_text(lbl_next, "NEXT");
  lv_obj_set_style_text_font(lbl_next, &lv_font_montserrat_14, 0);
  lv_obj_center(lbl_next);

  // --- Two Pinned Index Cards: DJI & NASDAQ (y: 42..136) ---
  for (int i = 0; i < 2; i++) {
    lv_obj_t *card = lv_obj_create(scr);
    lv_obj_set_size(card, 230, 94);
    lv_obj_set_pos(card, (i == 0) ? 6 : 244, 42);
    lv_obj_set_style_bg_color(card, COL_CARD, 0);
    lv_obj_set_style_border_color(card, COL_BORDER, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_radius(card, 6, 0);
    lv_obj_set_style_pad_all(card, 6, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    lbl_idx_name[i] = lv_label_create(card);
    lv_label_set_text(lbl_idx_name[i], (i == 0) ? "DJI" : "NASDAQ");
    lv_obj_set_style_text_color(lbl_idx_name[i], COL_TEXT, 0);
    lv_obj_set_style_text_font(lbl_idx_name[i], &lv_font_montserrat_14, 0);
    lv_obj_align(lbl_idx_name[i], LV_ALIGN_TOP_LEFT, 0, 0);

    lbl_idx_chg[i] = lv_label_create(card);
    lv_label_set_text(lbl_idx_chg[i], "-- (--%)");
    lv_obj_set_style_text_color(lbl_idx_chg[i], COL_MUTED, 0);
    lv_obj_set_style_text_font(lbl_idx_chg[i], &lv_font_montserrat_12, 0);
    lv_obj_align(lbl_idx_chg[i], LV_ALIGN_TOP_RIGHT, 0, 1);

    lbl_idx_price[i] = lv_label_create(card);
    lv_label_set_text(lbl_idx_price[i], "Loading...");
    lv_obj_set_style_text_color(lbl_idx_price[i], COL_TEXT, 0);
    lv_obj_set_style_text_font(lbl_idx_price[i], &lv_font_montserrat_20, 0);
    lv_obj_align(lbl_idx_price[i], LV_ALIGN_TOP_LEFT, 0, 18);

    chart_idx[i] = createSparkline(card, 216, 34, &ser_idx[i]);
    lv_obj_align(chart_idx[i], LV_ALIGN_BOTTOM_MID, 0, 0);
  }

  // --- Watchlist Divider (y: 140) ---
  lv_obj_t *divLine = lv_obj_create(scr);
  lv_obj_set_size(divLine, 468, 2);
  lv_obj_set_style_bg_color(divLine, COL_BORDER, 0);
  lv_obj_set_style_border_width(divLine, 0, 0);
  lv_obj_set_pos(divLine, 6, 140);

  // --- 4 Visible Watchlist Rows (468px wide x 39px tall) ---
  for (int i = 0; i < ROWS_PER_PAGE; i++) {
    int yPos = 146 + (i * 42);
    row_watch[i] = lv_obj_create(scr);
    lv_obj_set_size(row_watch[i], 468, 39);
    lv_obj_set_pos(row_watch[i], 6, yPos);
    lv_obj_set_style_bg_color(row_watch[i], COL_CARD, 0);
    lv_obj_set_style_border_color(row_watch[i], COL_BORDER, 0);
    lv_obj_set_style_border_width(row_watch[i], 1, 0);
    lv_obj_set_style_radius(row_watch[i], 5, 0);
    lv_obj_set_style_pad_hor(row_watch[i], 8, 0);
    lv_obj_set_style_pad_ver(row_watch[i], 2, 0);
    lv_obj_clear_flag(row_watch[i], LV_OBJ_FLAG_SCROLLABLE);

    lbl_watch_sym[i] = lv_label_create(row_watch[i]);
    lv_label_set_text(lbl_watch_sym[i], "---");
    lv_obj_set_style_text_color(lbl_watch_sym[i], COL_TEXT, 0);
    lv_obj_set_style_text_font(lbl_watch_sym[i], &lv_font_montserrat_16, 0);
    lv_obj_align(lbl_watch_sym[i], LV_ALIGN_LEFT_MID, 0, 0);

    lbl_watch_price[i] = lv_label_create(row_watch[i]);
    lv_label_set_text(lbl_watch_price[i], "$--.--");
    lv_obj_set_style_text_color(lbl_watch_price[i], COL_TEXT, 0);
    lv_obj_set_style_text_font(lbl_watch_price[i], &lv_font_montserrat_16, 0);
    lv_obj_align(lbl_watch_price[i], LV_ALIGN_LEFT_MID, 74, 0);

    lbl_watch_chg[i] = lv_label_create(row_watch[i]);
    lv_label_set_text(lbl_watch_chg[i], "-- (--%)");
    lv_obj_set_style_text_color(lbl_watch_chg[i], COL_MUTED, 0);
    lv_obj_set_style_text_font(lbl_watch_chg[i], &lv_font_montserrat_14, 0);
    lv_obj_align(lbl_watch_chg[i], LV_ALIGN_LEFT_MID, 168, 0);

    chart_watch[i] = createSparkline(row_watch[i], 112, 29, &ser_watch[i]);
    lv_obj_align(chart_watch[i], LV_ALIGN_RIGHT_MID, 0, 0);
  }

  // --- Full-Screen Overlay for Boot / Setup Mode ---
  overlay_box = lv_obj_create(scr);
  lv_obj_set_size(overlay_box, 468, 308);
  lv_obj_align(overlay_box, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_bg_color(overlay_box, COL_CARD, 0);
  lv_obj_set_style_border_color(overlay_box, COL_BORDER, 0);
  lv_obj_set_style_border_width(overlay_box, 2, 0);
  lv_obj_set_style_radius(overlay_box, 8, 0);
  lv_obj_set_style_pad_all(overlay_box, 16, 0);
  lv_obj_clear_flag(overlay_box, LV_OBJ_FLAG_SCROLLABLE);

  lbl_overlay_title = lv_label_create(overlay_box);
  lv_label_set_text(lbl_overlay_title, "STOCK TICKER");
  lv_obj_set_style_text_color(lbl_overlay_title, COL_TEXT, 0);
  lv_obj_set_style_text_font(lbl_overlay_title, &lv_font_montserrat_28, 0);
  lv_obj_align(lbl_overlay_title, LV_ALIGN_TOP_MID, 0, 0);

  lbl_overlay_body = lv_label_create(overlay_box);
  lv_label_set_long_mode(lbl_overlay_body, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(lbl_overlay_body, 420);
  lv_obj_set_style_text_align(lbl_overlay_body, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_style_text_color(lbl_overlay_body, COL_TEXT, 0);
  lv_obj_set_style_text_font(lbl_overlay_body, &lv_font_montserrat_20, 0);
  lv_label_set_text(lbl_overlay_body, "Starting...");
  lv_obj_align(lbl_overlay_body, LV_ALIGN_CENTER, 0, 12);
}

void applySeriesPoints(lv_obj_t *chart, lv_chart_series_t *ser, const QuoteData &q, lv_coord_t *persistentBuf) {
  int count = constrain(q.pointCount, 0, QuoteData::MAX_PTS);
  if (count < 2) return;

  for (int i = 0; i < count; i++) {
    persistentBuf[i] = constrain(q.points[i], 0, 100);
  }

  lv_color_t trendCol = (q.valChange >= 0.0) ? COL_GAIN : COL_LOSS;
  lv_chart_set_series_color(chart, ser, trendCol);
  lv_chart_set_point_count(chart, count);
  lv_chart_set_ext_y_array(chart, ser, persistentBuf);
  lv_chart_refresh(chart);
  lv_obj_invalidate(chart);
}

void renderCurrentDashboardPage() {
  struct tm timeinfo;
  if (getLocalTime(&timeinfo, 20)) {
    char headerBuf[40];
    int h12 = timeinfo.tm_hour % 12;
    if (h12 == 0) h12 = 12;
    String status = getMarketStatusLabel(timeinfo);
    snprintf(headerBuf, sizeof(headerBuf), "%s %d:%02d %s",
             status.c_str(), h12, timeinfo.tm_min, (timeinfo.tm_hour >= 12) ? "PM" : "AM");
    lv_label_set_text(lbl_header_status, headerBuf);
  }

  int totalPages = getTotalPages();
  if (currentPage >= totalPages || currentPage < 0) {
    currentPage = 0;
  }

  char rightHeader[48];
  const char* modeTag = (cfg_cycle_sec > 0 && totalPages > 1) ? "A " : "";
  snprintf(rightHeader, sizeof(rightHeader), "%sP%d/%d | %s",
           modeTag, currentPage + 1, totalPages, WiFi.localIP().toString().c_str());
  lv_label_set_text(lbl_header_ip, rightHeader);

  QuoteData localIdx[2];
  QuoteData localWatch[MAX_WATCH];
  bool copied = false;

  if (quoteMutex != NULL && xSemaphoreTake(quoteMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
    localIdx[0] = idxQuotes[0];
    localIdx[1] = idxQuotes[1];
    for (int i = 0; i < watchCount; i++) {
      localWatch[i] = watchQuotes[i];
    }
    copied = true;
    xSemaphoreGive(quoteMutex);
  }

  if (!copied) return;

  for (int i = 0; i < 2; i++) {
    if (localIdx[i].valid) {
      String priceStr = formatWithCommas(localIdx[i].price, false);
      String chgStr   = formatChangePair(localIdx[i].valChange, localIdx[i].pctChange, false);
      lv_color_t chgCol = (localIdx[i].valChange >= 0.0) ? COL_GAIN : COL_LOSS;

      lv_label_set_text(lbl_idx_price[i], priceStr.c_str());
      lv_label_set_text(lbl_idx_chg[i], chgStr.c_str());
      lv_obj_set_style_text_color(lbl_idx_chg[i], chgCol, 0);
      applySeriesPoints(chart_idx[i], ser_idx[i], localIdx[i], idxChartPoints[i]);
    }
  }

  int startIdx = currentPage * ROWS_PER_PAGE;
  for (int row = 0; row < ROWS_PER_PAGE; row++) {
    int stockIdx = startIdx + row;
    if (stockIdx < watchCount) {
      lv_obj_clear_flag(row_watch[row], LV_OBJ_FLAG_HIDDEN);
      lv_label_set_text(lbl_watch_sym[row], localWatch[stockIdx].label.c_str());

      if (localWatch[stockIdx].valid) {
        String priceStr = formatWithCommas(localWatch[stockIdx].price, true);
        String chgStr   = formatChangePair(localWatch[stockIdx].valChange, localWatch[stockIdx].pctChange, true);
        lv_color_t chgCol = (localWatch[stockIdx].valChange >= 0.0) ? COL_GAIN : COL_LOSS;

        lv_label_set_text(lbl_watch_price[row], priceStr.c_str());
        lv_label_set_text(lbl_watch_chg[row], chgStr.c_str());
        lv_obj_set_style_text_color(lbl_watch_chg[row], chgCol, 0);
        applySeriesPoints(chart_watch[row], ser_watch[row], localWatch[stockIdx], watchChartPoints[row]);
      } else {
        lv_label_set_text(lbl_watch_price[row], "ERR");
        lv_label_set_text(lbl_watch_chg[row], "--");
        lv_obj_set_style_text_color(lbl_watch_chg[row], COL_MUTED, 0);
      }
    } else {
      lv_obj_add_flag(row_watch[row], LV_OBJ_FLAG_HIDDEN);
    }
  }

  hideOverlay();
  renderScreenNow();
}

// ================= SETUP & LOOP =================
void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("\n--- BOOTING TOUCH 3.5 STOCK TICKER (DUAL-CORE) ---");
  pinMode(CONFIG_BTN, INPUT_PULLUP);

  // 1. Load saved settings from NVS (Preferences)
  prefs.begin("stock_ticker", true);
  cfg_ssid      = prefs.getString("ssid", "");
  cfg_pass      = prefs.getString("pass", "");
  cfg_tz        = prefs.getString("tz", DEFAULT_TZ);
  cfg_symbols   = prefs.getString("symbols", "AAPL,NVDA,MSFT,TSLA,AMZN,GOOGL,META,AMD");
  cfg_refresh   = prefs.getInt("refresh", 30);
  cfg_cycle_sec = prefs.getInt("cycle_sec", 15);
  cfg_dim_sec   = prefs.getInt("dim_sec", 60);
  cfg_off_sec   = prefs.getInt("off_sec", 300);
  prefs.end();

  idxQuotes[0].symbol       = "^DJI";
  idxQuotes[0].label        = "DJI";
  stagedIdxQuotes[0].symbol = "^DJI";
  stagedIdxQuotes[0].label  = "DJI";

  idxQuotes[1].symbol       = "^IXIC";
  idxQuotes[1].label        = "NASDAQ";
  stagedIdxQuotes[1].symbol = "^IXIC";
  stagedIdxQuotes[1].label  = "NASDAQ";

  parseWatchSymbols();

  // 2. HARDWARE (I2C & TCA9554)
  Wire.begin(SDA_PIN, SCL_PIN, 100000);
  if (TCA.begin()) {
    TCA.pinMode1(0, OUTPUT); // LCD Power
    TCA.pinMode1(1, OUTPUT); // LCD Reset
    TCA.pinMode1(2, OUTPUT); // Touch Reset/Enable
  }

  // 3. GFX & LVGL INIT
  gfx->begin();
  gfx->fillScreen(0x0000);
  setup_backlight();

  lv_init();
  lv_disp_draw_buf_init(&draw_buf, buf, NULL, screenWidth * 4);

  static lv_disp_drv_t disp_drv;
  lv_disp_drv_init(&disp_drv);
  disp_drv.hor_res  = screenWidth;
  disp_drv.ver_res  = screenHeight;
  disp_drv.flush_cb = my_disp_flush;
  disp_drv.draw_buf = &draw_buf;
  lv_disp_drv_register(&disp_drv);

  static lv_indev_drv_t indev_drv;
  lv_indev_drv_init(&indev_drv);
  indev_drv.type    = LV_INDEV_TYPE_POINTER;
  indev_drv.read_cb = my_touchpad_read;
  lv_indev_drv_register(&indev_drv);

  setup_ui();

  // 4. If no Wi-Fi credentials saved yet, launch AP Config Mode immediately
  if (cfg_ssid.length() == 0) {
    enterConfigMode();
  }

  // 5. Connect to saved Wi-Fi
  showOverlay("CONNECTING", "Connecting to:\n" + cfg_ssid);

  WiFi.mode(WIFI_STA);
  WiFi.begin(cfg_ssid.c_str(), cfg_pass.c_str());

  unsigned long wifiStart = millis();
  while (WiFi.status() != WL_CONNECTED) {
    if (isConfigTriggerHeld() || (millis() - wifiStart > 15000)) {
      enterConfigMode();
    }
    delay(50);
  }

  configTzTime(cfg_tz.c_str(), NTP_SERVER);
  MDNS.begin("ticker");

  String ipStr = WiFi.localIP().toString();
  showOverlay("ONLINE", "Connected!\nFetching market quotes...\n\nConfig: http://" + ipStr);

  // 6. Start LAN Web Config Server
  server.on("/", HTTP_GET, []() {
    server.send(200, "text/html", buildConfigHtml(false));
  });
  server.on("/rescan", HTTP_GET, []() {
    enterConfigMode();
  });
  server.on("/save", HTTP_POST, handleSave);
  server.begin();

  // 7. Create mutex & launch Yahoo Finance HTTPS fetch worker on Core 0
  quoteMutex = xSemaphoreCreateMutex();
  xTaskCreatePinnedToCore(
    quoteFetchTask,
    "QuoteFetchTask",
    10240,
    NULL,
    1,
    &fetchTaskHandle,
    0
  );

  lastCycleMs        = millis();
  lastUserActivityMs = millis();
}

void loop() {
  // Poll FT6336 touch directly over I2C on every 5ms loop tick (zero network blocking)
  pollTouchDirect();

  lv_tick_inc(5);
  lv_timer_handler();
  server.handleClient();

  handle_screen_timeout();

  // Render fresh quotes whenever Core 0 completes a batch
  if (quotesReadyToRender) {
    quotesReadyToRender = false;
    renderCurrentDashboardPage();
  }

  // On-screen SETUP button tapped
  if (setupModeRequested) {
    setupModeRequested = false;
    enterConfigMode();
  }

  // On-screen NEXT button tapped
  if (manualPageStepRequested) {
    manualPageStepRequested = false;
    if (firstPollDone && getTotalPages() > 1) {
      advanceToNextPage();
      lastCycleMs = millis();
      renderCurrentDashboardPage();
    }
  }

  // Physical BOOT Button (GPIO 0):
  // - Short press (< 3s) on release: Wake screen / advance to next page
  // - Long hold (>= 3s): Enter Wi-Fi Setup Mode
  if (isConfigTriggerHeld()) {
    wakeScreenIfNeeded();
    if (holdStartMs == 0) {
      holdStartMs = millis();
      configTriggeredThisPress = false;
    } else if (!configTriggeredThisPress && (millis() - holdStartMs >= 3000)) {
      configTriggeredThisPress = true;
      enterConfigMode();
    }
  } else {
    if (holdStartMs > 0 && !configTriggeredThisPress) {
      unsigned long pressDuration = millis() - holdStartMs;
      if (pressDuration >= 50 && firstPollDone && getTotalPages() > 1) {
        advanceToNextPage();
        lastCycleMs = millis();
        renderCurrentDashboardPage();
      }
    }
    holdStartMs = 0;
    configTriggeredThisPress = false;
  }

  // Auto-cycle pages when enabled and > 1 page exists
  if (firstPollDone && cfg_cycle_sec > 0 && getTotalPages() > 1) {
    if (millis() - lastCycleMs >= (unsigned long)cfg_cycle_sec * 1000UL) {
      lastCycleMs = millis();
      advanceToNextPage();
      renderCurrentDashboardPage();
    }
  }

  delay(5);
}