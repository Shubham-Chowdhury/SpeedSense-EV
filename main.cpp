


//LIBRARIES


#include <Arduino.h>
#include <Wire.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <ESPAsyncWebServer.h>
#include <AsyncTCP.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <TinyGPSPlus.h>
#include <HardwareSerial.h>






//CONFIGURATION




#define WIFI_SSID         "SHU"
#define WIFI_PASSWORD     "12345678"

// GPS
#define GPS_WORKING       false   

// Fallback: 60s of no camera sign → GPS default speed
#define GPS_FALLBACK_MS   60000UL
#define GPS_DEFAULT_SPEED 50

// Nominatim reverse geocoding — every 15s max
#define NOMINATIM_MS      15000UL

// OLED Display
#define OLED_SDA  21
#define OLED_SCL  22
#define OLED_ADDR 0x3C

// Motor
#define MOTOR_ENA 14
#define MOTOR_IN1 27
#define MOTOR_IN2 26

// GPS UART
#define GPS_RX 16
#define GPS_TX 17

// PWM duty per speed
#define PWM_30   95
#define PWM_40  128
#define PWM_50  158
#define PWM_70  222


















// SECTION 3 — GLOBALS


AsyncWebServer   server(80);
Adafruit_SSD1306 oled(128, 64, &Wire, -1);
TinyGPSPlus      gpsParser;
HardwareSerial   gpsSerial(2);

// ── System state ──────────────────────────────────────────────
// systemState:
//   "stopped"   → motor off, dashboard idle
//   "searching" → started, no sign yet, waiting 60s
//   "camera"    → camera-detected speed active
//   "gps"       → GPS fallback active (60s passed with no sign)
String systemState  = "stopped";

int    currentSpeed = 0;    // 0 means no speed applied yet
String speedSource  = "none"; // "none" / "camera" / "gps"
bool   motorRunning = false;

// ── Camera sign tracking ──────────────────────────────────────
// lastNewSignTime: when camera last sent speed > 0
// This is the ONLY timer that controls GPS fallback
unsigned long lastNewSignTime   = 0;
bool          cameraEverSawSign = false;

// ── GPS ───────────────────────────────────────────────────────
double  gpsLat      = 0.0;
double  gpsLon      = 0.0;
String  gpsZone     = "--";
String  gpsAreaName = "Searching...";

// ── Nominatim ─────────────────────────────────────────────────
unsigned long lastNominatimCall = 0;
bool          nominatimBusy     = false;

// ── Misc ──────────────────────────────────────────────────────
bool wifiConnected = false;
bool flashRunning  = false;


// FORWARD DECLARATIONS


void oledMain();
void motorSetSpeed(int speedKmh);
void oledSpeedFlash(int speed, String source);















// OLED FUNCTIONS


void oledBoot() {
  oled.clearDisplay();
  oled.setTextColor(SSD1306_WHITE);
  oled.setTextSize(2);
  oled.setCursor(4, 4);
  oled.print("SpeedSense");
  oled.setTextSize(1);
  oled.setCursor(4, 26);
  oled.print("AI Speed Governance");
  oled.drawFastHLine(0, 46, 128, SSD1306_WHITE);
  oled.setCursor(20, 52);
  oled.print("Initializing...");
  oled.display();
}

void oledWiFi(int state, String ip = "") {
  oled.clearDisplay();
  oled.setTextColor(SSD1306_WHITE);
  oled.setTextSize(1);
  oled.setCursor(0, 0);
  oled.print("SpeedSense");
  oled.drawFastHLine(0, 11, 128, SSD1306_WHITE);
  if (state == 0) {
    oled.setCursor(0, 18); oled.print("Connecting WiFi...");
    oled.setCursor(0, 30); oled.print(WIFI_SSID);
    oled.setCursor(0, 46); oled.print("Please wait...");
  } else if (state == 1) {
    oled.setCursor(0, 18); oled.print("WiFi Connected!");
    oled.drawFastHLine(0, 29, 128, SSD1306_WHITE);
    oled.setCursor(0, 34); oled.print("Open browser:");
    oled.setCursor(0, 46); oled.print(ip);
  } else {
    oled.setCursor(0, 18); oled.print("WiFi FAILED!");
    oled.setCursor(0, 30); oled.print("Check SSID/Password");
    oled.setCursor(0, 44); oled.print("Restarting...");
  }
  oled.display();
}

// Speed change flash animation
void oledSpeedFlash(int speed, String source) {
  flashRunning = true;

  // White flash in
  oled.clearDisplay();
  oled.fillRect(0, 0, 128, 64, SSD1306_WHITE);
  oled.display();
  delay(90);

  // Show speed
  oled.clearDisplay();
  oled.setTextColor(SSD1306_WHITE);
  oled.setTextSize(1);
  oled.setCursor(0, 1);
  oled.print("[" + source + "]");
  oled.setCursor(38, 1);
  oled.print("SPEED LIMIT");
  oled.setTextSize(4);
  oled.setCursor(28, 14);
  oled.print(speed);
  oled.setTextSize(1);
  oled.setCursor(92, 20); oled.print("km");
  oled.setCursor(92, 30); oled.print("/h");
  oled.drawFastHLine(0, 52, 128, SSD1306_WHITE);
  oled.setCursor(0, 55);
  if      (speed == 30) oled.print("  LOW SPEED ZONE");
  else if (speed == 40) oled.print("  CITY ROAD ZONE");
  else if (speed == 50) oled.print("   URBAN  ZONE  ");
  else if (speed == 70) oled.print("  HIGHWAY  ZONE ");
  else                  oled.print("  DEFAULT  ZONE ");
  oled.display();
  delay(1800);

  // White flash out
  oled.fillRect(0, 0, 128, 64, SSD1306_WHITE);
  oled.display();
  delay(80);

  flashRunning = false;
}

// GPS searching animation — shown while waiting for first signal
void oledGpsSearching(int secondsLeft) {
  if (flashRunning) return;
  oled.clearDisplay();
  oled.setTextColor(SSD1306_WHITE);

  // Top bar
  oled.fillRect(0, 0, 128, 12, SSD1306_WHITE);
  oled.setTextColor(SSD1306_BLACK);
  oled.setTextSize(1);
  oled.setCursor(10, 2);
  oled.print("SEARCHING GPS...");
  oled.setTextColor(SSD1306_WHITE);

  // Satellite icon area
  oled.setCursor(8, 18);
  oled.print("Point camera at sign");
  oled.setCursor(8, 30);
  oled.print("OR wait for GPS fix");

  // Countdown
  oled.drawFastHLine(0, 44, 128, SSD1306_WHITE);
  oled.setCursor(0, 50);
  oled.print("Default in: ");
  oled.print(secondsLeft);
  oled.print("s");

  // Progress bar
  int barFill = map(secondsLeft, 0, GPS_FALLBACK_MS / 1000, 0, 128);
  barFill = constrain(barFill, 0, 128);
  oled.drawRect(0, 58, 128, 6, SSD1306_WHITE);
  oled.fillRect(0, 58, barFill, 6, SSD1306_WHITE);

  oled.display();
}

// Main running screen
void oledMain() {
  if (flashRunning) return;
  oled.clearDisplay();

  // ── TOP BAR ───────────────────────────────────────────────
  oled.fillRect(0, 0, 128, 12, SSD1306_WHITE);
  oled.setTextColor(SSD1306_BLACK);
  oled.setTextSize(1);
  if      (systemState == "stopped")   { oled.setCursor(10, 2); oled.print("SYSTEM  STOPPED"); }
  else if (systemState == "searching") { oled.setCursor(14, 2); oled.print("GPS SEARCHING"); }
  else if (systemState == "gps")       { oled.setCursor(22, 2); oled.print("GPS FALLBACK"); }
  else                                 { oled.setCursor(20, 2); oled.print("CAMERA ACTIVE"); }

  oled.setTextColor(SSD1306_WHITE);

  // ── MIDDLE ────────────────────────────────────────────────
  if (systemState == "stopped") {
    oled.setTextSize(1);
    oled.setCursor(4, 16);
    oled.print("Dashboard:");
    oled.setCursor(0, 28);
    oled.print(wifiConnected ? WiFi.localIP().toString() : "WiFi not connected");
    oled.setCursor(4, 44);
    oled.print("Press START button");

  } else if (systemState == "searching") {
    // Show GPS searching with countdown
    unsigned long elapsed = millis() - lastNewSignTime;
    unsigned long remain  = 0;
    if (elapsed < GPS_FALLBACK_MS)
      remain = (GPS_FALLBACK_MS - elapsed) / 1000;

    oled.setCursor(8, 16);
    oled.print("Waiting for sign or");
    oled.setCursor(8, 28);
    oled.print("GPS signal...");

    if (gpsLat != 0.0) {
      oled.setCursor(0, 38);
      oled.print("GPS: ");
      oled.print(gpsLat, 3);
      oled.print(",");
      oled.print(gpsLon, 3);
    } else {
      oled.setCursor(8, 38);
      oled.print("No GPS fix yet");
    }

    oled.setCursor(0, 50);
    oled.print("Default in: ");
    oled.print(remain);
    oled.print("s");

    // Progress bar
    int barFill = map(remain, 0, GPS_FALLBACK_MS / 1000, 0, 128);
    barFill = constrain(barFill, 0, 128);
    oled.drawRect(0, 58, 128, 6, SSD1306_WHITE);
    oled.fillRect(0, 58, barFill, 6, SSD1306_WHITE);

  } else if (currentSpeed > 0) {
    // Show current speed big
    oled.setTextSize(3);
    oled.setCursor(28, 17);
    oled.print(currentSpeed);
    oled.setTextSize(1);
    oled.setCursor(76, 21);
    oled.print("km/h");
    oled.setCursor(76, 33);
    oled.print(speedSource == "camera" ? "CAM" : "GPS");

    // Bottom: countdown or area
    oled.setCursor(0, 55);
    if (systemState == "gps") {
      String area = gpsAreaName;
      if (area.length() > 20) area = area.substring(0, 20);
      oled.print(area);
    } else {
      unsigned long elapsed = millis() - lastNewSignTime;
      unsigned long remain  = 0;
      if (elapsed < GPS_FALLBACK_MS)
        remain = (GPS_FALLBACK_MS - elapsed) / 1000;
      oled.print("GPS in: ");
      oled.print(remain);
      oled.print("s");
    }

  } else {
    oled.setTextSize(1);
    oled.setCursor(8, 24);
    oled.print("Initializing...");
  }

  // Coordinates when GPS is active
  if (systemState == "gps" && gpsLat != 0.0) {
    oled.setCursor(0, 55);
    oled.print(gpsLat, 4);
    oled.print(",");
    oled.print(gpsLon, 4);
  }

  oled.display();
}











// SECTION 6 — NOMINATIM


void fetchAreaName() {
  if (!wifiConnected) return;
  if (gpsLat == 0.0 && gpsLon == 0.0) { gpsAreaName = "No GPS fix"; return; }

  nominatimBusy = true;
  String url  = "https://nominatim.openstreetmap.org/reverse?";
  url += "lat=" + String(gpsLat, 6);
  url += "&lon=" + String(gpsLon, 6);
  url += "&format=json&zoom=14";

  HTTPClient http;
  http.begin(url);
  http.addHeader("User-Agent",       "SpeedSense/1.0 (student project)");
  http.addHeader("Accept-Language",  "en");
  http.setTimeout(8000);

  int code = http.GET();
  if (code == 200) {
    String  payload = http.getString();
    String  area    = "";
    const char* keys[] = { "\"suburb\":", "\"city_district\":",
                            "\"city\":",   "\"town\":", "\"state\":" };
    int         lens[]  = { 9, 16, 7, 7, 8 };
    for (int k = 0; k < 5 && area.isEmpty(); k++) {
      int idx = payload.indexOf(keys[k]);
      if (idx >= 0) {
        int s = payload.indexOf("\"", idx + lens[k]) + 1;
        int e = payload.indexOf("\"", s);
        if (s > 0 && e > s) area = payload.substring(s, e);
      }
    }
    gpsAreaName = area.isEmpty() ? "Unknown area" : area;
    Serial.printf("[Nominatim] %s\n", gpsAreaName.c_str());
  } else {
    gpsAreaName = "API unavailable";
  }
  http.end();
  nominatimBusy     = false;
  lastNominatimCall = millis();
}








// SECTION 7 — MOTOR


void motorInit() {
  ledcSetup(0, 5000, 8);
  ledcAttachPin(MOTOR_ENA, 0);
  pinMode(MOTOR_IN1, OUTPUT);
  pinMode(MOTOR_IN2, OUTPUT);
  digitalWrite(MOTOR_IN1, HIGH);
  digitalWrite(MOTOR_IN2, LOW);
  ledcWrite(0, 0);
  Serial.println("[MOTOR] Init OK");
}

void motorSetSpeed(int speedKmh) {
  int duty = 0;
  switch (speedKmh) {
    case 30:  duty = PWM_30; break;
    case 40:  duty = PWM_40; break;
    case 50:  duty = PWM_50; break;
    case 70:  duty = PWM_70; break;
    default:  duty = 0;      break;
  }
  ledcWrite(0, duty);
  Serial.printf("[MOTOR] %d km/h → PWM %d\n", speedKmh, duty);
}

void motorStop() {
  ledcWrite(0, 0);
  Serial.println("[MOTOR] Stopped");
}










// SECTION 8 — GPS


void gpsInit() {
  gpsSerial.begin(9600, SERIAL_8N1, GPS_RX, GPS_TX);
  Serial.println("[GPS] UART2 started GPIO16/17");
}

void gpsTick() {
  while (gpsSerial.available())
    gpsParser.encode(gpsSerial.read());
  if (gpsParser.location.isUpdated()) {
    gpsLat = gpsParser.location.lat();
    gpsLon = gpsParser.location.lng();
  }
}

int gpsZoneSpeed(double lat, double lon) {
  if (lat > 28.630 && lat < 28.645 &&
      lon > 77.210 && lon < 77.230) return 30;
  if (lat > 28.600 && lat < 28.700 &&
      lon > 77.100 && lon < 77.300) return 50;
  return GPS_DEFAULT_SPEED;
}










// SECTION 9 — CORE SPEED LOGIC


void applySpeed(int spd, String src, bool doFlash) {
  // Central function that applies any speed change
  int prev = currentSpeed;
  currentSpeed = spd;
  speedSource  = src;
  motorSetSpeed(spd);
  if (doFlash && spd != prev) {
    oledSpeedFlash(spd, src == "camera" ? "CAM" : "GPS");
  }
  Serial.printf("[SPEED] %s → %d km/h (prev %d)\n", src.c_str(), spd, prev);
}

void onCameraSpeed(int spd) {
  if (!motorRunning) return;

  if (spd > 0) {
    // ── Sign detected — camera ALWAYS wins ──────────────────
    lastNewSignTime   = millis();   // reset 60s countdown
    cameraEverSawSign = true;

    // Cancel GPS fallback if it was active
    bool wasGpsFallback = (systemState == "gps");

    systemState = "camera";

    // FIX: always apply, even if same speed value
    // This handles camera overriding GPS that happened to set same speed
    applySpeed(spd, "camera", true);

    if (wasGpsFallback) {
      Serial.println("[CAMERA] Overriding GPS fallback");
    }

  } else {

    Serial.printf("[CAMERA] Sign gone — holding %d km/h, timer running\n",
                  currentSpeed);
  }
}












// SECTION 10 — WEB SERVER HANDLERS


void handleStatus(AsyncWebServerRequest* req) {
  unsigned long elapsed = millis() - lastNewSignTime;
  unsigned long remain  = 0;
  if (motorRunning && systemState != "gps" && elapsed < GPS_FALLBACK_MS)
    remain = (GPS_FALLBACK_MS - elapsed) / 1000;

  String j = "{";
  j += "\"speed\":"         + String(currentSpeed)                   + ",";
  j += "\"state\":\""       + systemState                            + "\",";
  j += "\"source\":\""      + speedSource                            + "\",";
  j += "\"motor\":"         + String(motorRunning ? "true":"false")  + ",";
  j += "\"gps_working\":"   + String(GPS_WORKING  ? "true":"false")  + ",";
  j += "\"fallback_timer\":" + String(remain)                        + ",";
  j += "\"gps\":{";
  j += "\"active\":"  + String(systemState == "gps" ? "true":"false") + ",";
  j += "\"lat\":"     + String(gpsLat, 6)  + ",";
  j += "\"lon\":"     + String(gpsLon, 6)  + ",";
  j += "\"zone\":\""  + gpsZone            + "\",";
  j += "\"area\":\""  + gpsAreaName        + "\",";
  j += "\"timer\":"   + String(remain);
  j += "}}";

  req->send(200, "application/json", j);
}

void handlePing(AsyncWebServerRequest* req) {
  req->send(200, "text/plain", "pong");
}

void handleSpeed(AsyncWebServerRequest* req,
                 uint8_t* data, size_t len,
                 size_t index, size_t total) {
  String body = "";
  for (size_t i = 0; i < len; i++) body += (char)data[i];

  int spd = 0;
  int pos = body.indexOf("\"speed\":");
  if (pos >= 0) spd = body.substring(pos + 8).toInt();

  Serial.printf("[/speed] spd=%d body=%s\n", spd, body.c_str());
  onCameraSpeed(spd);

  req->send(200, "application/json", "{\"ok\":true}");
}

void handleCommand(AsyncWebServerRequest* req,
                   uint8_t* data, size_t len,
                   size_t index, size_t total) {
  String body = "";
  for (size_t i = 0; i < len; i++) body += (char)data[i];

  if (body.indexOf("\"start\"") >= 0) {
    // ── START: enter "searching" state ──────────────────────
    // Motor starts but NO speed applied yet
    // System waits 60s for camera sign OR GPS fix
    motorRunning      = true;
    systemState       = "searching";
    speedSource       = "none";
    currentSpeed      = 0;        // no speed yet
    cameraEverSawSign = false;
    lastNewSignTime   = millis(); // 60s countdown starts now
    gpsZone           = "--";

    
    ledcWrite(0, 0);

    Serial.println("[SYSTEM] Started — searching state, motor idle");
    Serial.println("[SYSTEM] Waiting for camera sign or 60s GPS timeout");

  } else if (body.indexOf("\"stop\"") >= 0) {
    motorRunning      = false;
    systemState       = "stopped";
    speedSource       = "none";
    currentSpeed      = 0;
    cameraEverSawSign = false;
    motorStop();
    Serial.println("[SYSTEM] Stopped");
  }

  oledMain();
  req->send(200, "application/json", "{\"ok\":true}");
}













// SECTION 11 — DASHBOARD HTML


const char DASHBOARD[] PROGMEM = R"HTML(
<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>SpeedSense Dashboard</title>
<style>
*{box-sizing:border-box;margin:0;padding:0}
body{background:#07090d;color:#dde8f5;font-family:system-ui,sans-serif;min-height:100vh}
body::before{content:'';position:fixed;inset:0;background-image:linear-gradient(rgba(0,180,255,.025) 1px,transparent 1px),linear-gradient(90deg,rgba(0,180,255,.025) 1px,transparent 1px);background-size:48px 48px;pointer-events:none;z-index:0}
.w{max-width:1060px;margin:0 auto;padding:18px;position:relative;z-index:1}
.hdr{display:flex;align-items:center;justify-content:space-between;background:#0c1018;border:1px solid #192030;border-radius:12px;padding:13px 22px;margin-bottom:16px}
.brand{font-size:26px;font-weight:700;color:#00b4ff;letter-spacing:.07em}
.brand span{font-size:11px;color:#3d5570;margin-left:10px;letter-spacing:.15em;font-weight:400;text-transform:uppercase}
.hr{display:flex;align-items:center;gap:14px}
.pill{display:flex;align-items:center;gap:7px;padding:6px 14px;border-radius:100px;font-size:11px;font-weight:600;letter-spacing:.1em;text-transform:uppercase}
.on{background:rgba(0,230,118,.08);border:1px solid rgba(0,230,118,.4);color:#00e676}
.off{background:rgba(255,53,53,.08);border:1px solid rgba(255,53,53,.4);color:#ff3535}
.dot{width:7px;height:7px;border-radius:50%;background:currentColor}
.on .dot{animation:blink 2s infinite}
@keyframes blink{0%,100%{opacity:1}50%{opacity:.3}}
.clk{font-size:13px;color:#3d5570;font-family:monospace;min-width:64px;text-align:right}
/* Searching state overlay */
.searching-bar{background:rgba(168,85,247,.08);border:1px solid rgba(168,85,247,.3);border-radius:10px;padding:14px 20px;margin-bottom:14px;display:none}
.searching-bar.show{display:block}
.sb-top{display:flex;justify-content:space-between;align-items:center;margin-bottom:8px}
.sb-title{font-size:12px;font-weight:600;color:#a855f7;letter-spacing:.1em;text-transform:uppercase}
.sb-count{font-size:20px;font-weight:700;color:#a855f7;font-family:monospace}
.sb-track{height:5px;background:#1e2a3a;border-radius:99px;overflow:hidden}
.sb-fill{height:100%;background:linear-gradient(90deg,#a855f7,#00b4ff);border-radius:99px;transition:width .5s}
.sb-sub{font-size:11px;color:#6a8faa;margin-top:6px}
.grid{display:grid;grid-template-columns:1fr 295px;gap:16px;margin-bottom:16px}
.sc{background:#0c1018;border:1px solid #192030;border-radius:14px;padding:32px;display:flex;flex-direction:column;align-items:center;justify-content:center;position:relative;overflow:hidden;transition:border-color .5s}
.sc::before{content:'';position:absolute;inset:0;background:radial-gradient(ellipse 65% 50% at 50% 30%,var(--gl,rgba(0,180,255,.06)),transparent 70%);transition:background .6s;pointer-events:none}
.rw{position:relative;width:250px;height:250px;margin-bottom:22px}
.rs{position:absolute;inset:0;width:100%;height:100%;transform:rotate(-90deg)}
.rt{fill:none;stroke:#1a2535;stroke-width:7}
.rf{fill:none;stroke-width:7;stroke-linecap:round;stroke-dasharray:722;stroke-dashoffset:722;transition:stroke-dashoffset 1.1s cubic-bezier(.4,0,.2,1),stroke .5s}
.si{position:absolute;inset:20px;border-radius:50%;border:2px solid #1a2535;background:#07090d;display:flex;flex-direction:column;align-items:center;justify-content:center;transition:border-color .5s}
.sey{font-size:9px;letter-spacing:.3em;color:#3d5570;text-transform:uppercase;margin-bottom:2px}
.sn{font-size:86px;font-weight:700;line-height:.95;transition:color .5s;letter-spacing:-2px}
.su{font-size:11px;letter-spacing:.18em;color:#6a8faa;text-transform:uppercase;margin-top:4px}
.src-tag{font-size:10px;font-weight:700;padding:3px 10px;border-radius:100px;margin-top:8px;letter-spacing:.1em;text-transform:uppercase}
.src-cam{background:rgba(0,180,255,.12);color:#00b4ff;border:1px solid rgba(0,180,255,.3)}
.src-gps{background:rgba(168,85,247,.12);color:#a855f7;border:1px solid rgba(168,85,247,.3)}
.src-searching{background:rgba(255,193,7,.08);color:#ffc107;border:1px solid rgba(255,193,7,.3)}
.src-none{background:rgba(255,255,255,.05);color:#3d5570;border:1px solid #1e2a3a}
.mb{display:flex;align-items:center;gap:8px;padding:8px 18px;border-radius:100px;margin-bottom:20px;font-size:11px;font-weight:600;letter-spacing:.13em;text-transform:uppercase;transition:all .4s;border:1px solid #1e2a3a}
.mc{border-color:rgba(0,180,255,.4);background:rgba(0,180,255,.07);color:#00b4ff}
.mg{border-color:rgba(168,85,247,.4);background:rgba(168,85,247,.07);color:#a855f7}
.msrc{border-color:rgba(255,193,7,.3);background:rgba(255,193,7,.06);color:#ffc107}
.mst{border-color:rgba(255,53,53,.3);background:rgba(255,53,53,.05);color:#ff3535}
.ctls{display:flex;gap:12px;margin-top:12px}
.btn{padding:12px 32px;border-radius:10px;border:none;font-size:14px;font-weight:600;cursor:pointer;transition:all .2s;letter-spacing:.04em}
.btn:active{transform:scale(.97)}
.bs{background:linear-gradient(135deg,#00b050,#00e676);color:#001a0a;box-shadow:0 4px 18px rgba(0,230,118,.25)}
.bx{background:linear-gradient(135deg,#cc0000,#ff3535);color:#fff;box-shadow:0 4px 18px rgba(255,53,53,.25)}
.btn:disabled{opacity:.3;cursor:not-allowed;box-shadow:none}
.rc{display:flex;flex-direction:column;gap:14px}
.card{background:#0c1018;border:1px solid #192030;border-radius:12px;padding:16px}
.ct{font-size:10px;font-weight:600;letter-spacing:.22em;text-transform:uppercase;color:#3d5570;margin-bottom:12px;display:flex;align-items:center;gap:8px}
.ct::after{content:'';flex:1;height:1px;background:#192030}
.gr{display:flex;justify-content:space-between;align-items:center;padding:7px 11px;border-radius:6px;background:#111822;border:1px solid #192030;margin-bottom:6px}
.gr:last-child{margin-bottom:0}
.gl{font-size:11px;color:#6a8faa;letter-spacing:.06em}
.gv{font-size:12px;font-weight:600;color:#dde8f5;font-family:monospace}
.gv.act{color:#a855f7}
.gv.area{color:#00e676;font-family:system-ui;font-size:11px}
.gps-warn{background:rgba(255,107,107,.06);border:1px solid rgba(255,107,107,.2);border-radius:6px;padding:8px 12px;font-size:11px;color:#ff9999;margin-top:8px;text-align:center}
.timer-wrap{margin-top:8px}
.timer-label{display:flex;justify-content:space-between;font-size:10px;color:#3d5570;margin-bottom:4px}
.timer-track{height:4px;background:#1e2a3a;border-radius:99px;overflow:hidden}
.timer-fill{height:100%;border-radius:99px;background:linear-gradient(90deg,#a855f7,#00b4ff);transition:width .5s}
.lw{max-height:190px;overflow-y:auto}
.lw::-webkit-scrollbar{width:3px}
.lw::-webkit-scrollbar-thumb{background:#1e2a3a;border-radius:99px}
.li{display:grid;grid-template-columns:auto 1fr auto;gap:10px;padding:7px 0;border-bottom:1px solid #192030;align-items:center;animation:ain .3s ease}
.li:last-child{border-bottom:none}
@keyframes ain{from{opacity:0;transform:translateY(-4px)}to{opacity:1;transform:translateY(0)}}
.lts{font-size:10px;color:#3d5570;font-family:monospace;white-space:nowrap}
.lm{font-size:12px;color:#6a8faa}
.lm b{color:#dde8f5}
.lb{font-size:10px;font-weight:600;padding:2px 8px;border-radius:4px;text-transform:uppercase;letter-spacing:.07em;white-space:nowrap}
.lbc{background:rgba(0,180,255,.12);color:#00b4ff}
.lbg{background:rgba(168,85,247,.12);color:#a855f7}
.lbs{background:rgba(255,230,0,.1);color:#ffe000}
.lbx{background:rgba(255,53,53,.1);color:#ff3535}
.lbh{background:rgba(255,140,0,.1);color:#ff8c00}
.lbsr{background:rgba(255,193,7,.1);color:#ffc107}
.empty{text-align:center;padding:20px;font-size:12px;color:#3d5570}
.foot{display:grid;grid-template-columns:repeat(4,1fr);gap:12px}
.st{background:#0c1018;border:1px solid #192030;border-radius:10px;padding:13px 15px}
.sl{font-size:9px;font-weight:600;letter-spacing:.22em;text-transform:uppercase;color:#3d5570;margin-bottom:4px}
.sv{font-size:24px;font-weight:700;line-height:1;color:#dde8f5;transition:color .4s}
.su2{font-size:10px;color:#6a8faa;letter-spacing:.1em;margin-top:2px}
@media(max-width:680px){.grid{grid-template-columns:1fr}.foot{grid-template-columns:repeat(2,1fr)}}
</style>
</head>
<body>
<div class="w">

  <div class="hdr">
    <div class="brand">SpeedSense<span>AI Speed Governance v4.2</span></div>
    <div class="hr">
      <div class="pill off" id="cp"><div class="dot"></div><span id="ct">Connecting</span></div>
      <div class="clk" id="clk">--:--:--</div>
    </div>
  </div>

  <!-- GPS Searching bar — shown only in searching state -->
  <div class="searching-bar" id="searchBar">
    <div class="sb-top">
      <span class="sb-title">🛰 Searching for GPS / Camera Sign...</span>
      <span class="sb-count" id="sbCount">60s</span>
    </div>
    <div class="sb-track"><div class="sb-fill" id="sbFill" style="width:100%"></div></div>
    <div class="sb-sub">Hold a speed sign in front of the camera OR wait for GPS fix. Default 50 km/h applies after timeout.</div>
  </div>

  <div class="grid">
    <div class="sc" id="sc">
      <div class="mb mst" id="mb"><span id="mi">■</span><span id="mt">System Stopped</span></div>
      <div class="rw">
        <svg class="rs" viewBox="0 0 250 250">
          <circle class="rt" cx="125" cy="125" r="115"/>
          <circle class="rf" id="rf" cx="125" cy="125" r="115"/>
        </svg>
        <div class="si" id="si">
          <div class="sey">Speed Limit</div>
          <div class="sn" id="sn" style="color:#00b4ff">--</div>
          <div class="su">km / h</div>
        </div>
      </div>
      <div class="src-tag src-none" id="srcTag">WAITING</div>
      <div class="ctls">
        <button class="btn bs" id="bst" onclick="cmd('start')">▶ START</button>
        <button class="btn bx" id="bsp" onclick="cmd('stop')" disabled>■ STOP</button>
      </div>
    </div>

    <div class="rc">
      <div class="card">
        <div class="ct">🛰 GPS Status</div>
        <div class="gr"><span class="gl">Status</span>    <span class="gv" id="gst">Standby</span></div>
        <div class="gr"><span class="gl">Area</span>      <span class="gv area" id="gar">---</span></div>
        <div class="gr"><span class="gl">Latitude</span>  <span class="gv" id="gla">---</span></div>
        <div class="gr"><span class="gl">Longitude</span> <span class="gv" id="glo">---</span></div>
        <div class="gr"><span class="gl">Zone Speed</span><span class="gv" id="gzo">--</span></div>
        <div class="timer-wrap">
          <div class="timer-label"><span>GPS fallback timer</span><span id="gtiTxt">-- s</span></div>
          <div class="timer-track"><div class="timer-fill" id="gtiFill" style="width:0%"></div></div>
        </div>
        <div class="gps-warn" id="gpswarn" style="display:none">⚠ GPS hardware not connected</div>
      </div>

      <div class="card" style="flex:1">
        <div class="ct" style="margin-bottom:10px">
          📋 Speed History
          <button onclick="clr()" style="margin-left:auto;background:none;border:1px solid #1e2a3a;color:#6a8faa;padding:2px 9px;border-radius:5px;cursor:pointer;font-size:10px;letter-spacing:.1em">CLEAR</button>
        </div>
        <div class="lw" id="log"><div class="empty">No events — press START</div></div>
      </div>
    </div>
  </div>

  <div class="foot">
    <div class="st"><div class="sl">Current Limit</div><div class="sv" id="fsp">--</div><div class="su2">km/h</div></div>
    <div class="st"><div class="sl">Source</div><div class="sv" id="fsrc" style="font-size:16px;padding-top:4px">--</div><div class="su2">cam / gps</div></div>
    <div class="st"><div class="sl">Detections</div><div class="sv" id="fdt">0</div><div class="su2">signs seen</div></div>
    <div class="st"><div class="sl">Uptime</div><div class="sv" id="fup">00:00</div><div class="su2">mm:ss</div></div>
  </div>
</div>

<script>
const SC={30:'#ff3535',40:'#ff8c00',50:'#ffe000',70:'#00e676',0:'#00b4ff'};
const SD={30:270,40:451,50:541,70:631,0:0};
const FALLBACK_TOTAL=60;

let running=false,det=0,us=0,ui=null;
let prevState=null,prevSrc=null,logs=[];

function ts(){return[new Date().getHours(),new Date().getMinutes(),new Date().getSeconds()].map(x=>String(x).padStart(2,'0')).join(':')}
setInterval(()=>document.getElementById('clk').textContent=ts(),1000);

function startUp(){if(ui)return;us=0;ui=setInterval(()=>{us++;const m=String(Math.floor(us/60)).padStart(2,'0'),s=String(us%60).padStart(2,'0');document.getElementById('fup').textContent=m+':'+s;},1000);}
function stopUp(){if(ui){clearInterval(ui);ui=null;document.getElementById('fup').textContent='00:00';}}

function addLog(msg,badge,cls){
  logs.unshift({ts:ts(),msg,badge,cls});
  if(logs.length>60)logs.pop();
  renderLog();
}
function renderLog(){
  const el=document.getElementById('log');
  el.innerHTML=logs.length
    ?logs.map(l=>`<div class="li"><span class="lts">${l.ts}</span><span class="lm">${l.msg}</span><span class="lb ${l.cls}">${l.badge}</span></div>`).join('')
    :'<div class="empty">No events — press START</div>';
}
function clr(){logs=[];renderLog();}

function setDisplay(spd,state,src){
  const c=SC[spd]||SC[0],d=SD[spd]||0;
  document.getElementById('rf').style.stroke=c;
  document.getElementById('rf').style.strokeDashoffset=722-d;
  document.getElementById('sn').textContent=spd>0?spd:'--';
  document.getElementById('sn').style.color=c;
  document.getElementById('si').style.borderColor=c+'44';
  document.getElementById('sc').style.setProperty('--gl',c+'18');
  document.getElementById('fsp').textContent=spd>0?spd:'--';
  document.getElementById('fsp').style.color=spd>0?c:'';

  // Source tag
  const st=document.getElementById('srcTag');
  if(!running)      {st.className='src-tag src-none';st.textContent='WAITING';}
  else if(state==='searching'){st.className='src-tag src-searching';st.textContent='🔍 SEARCHING';}
  else if(src==='camera')    {st.className='src-tag src-cam';st.textContent='📷 CAMERA';}
  else if(src==='gps')       {st.className='src-tag src-gps';st.textContent='🛰 GPS';}
  else                       {st.className='src-tag src-none';st.textContent='--';}

  document.getElementById('fsrc').textContent=
    src==='camera'?'CAM':src==='gps'?'GPS':state==='searching'?'SRCH':'--';

  // Mode badge
  const mb=document.getElementById('mb'),mi=document.getElementById('mi'),mt_=document.getElementById('mt');
  mb.className='mb';
  if(!running)           {mb.classList.add('mst'); mi.textContent='■'; mt_.textContent='System Stopped';}
  else if(state==='searching'){mb.classList.add('msrc');mi.textContent='🔍';mt_.textContent='GPS Searching';}
  else if(src==='gps')   {mb.classList.add('mg');  mi.textContent='🛰';mt_.textContent='GPS Active';}
  else                   {mb.classList.add('mc');  mi.textContent='📷';mt_.textContent='Camera Active';}

  // Searching bar visibility
  document.getElementById('searchBar').className =
    'searching-bar' + (running && state==='searching' ? ' show' : '');
}

function cmd(c){
  if(c==='start'){
    running=true;
    document.getElementById('bst').disabled=true;
    document.getElementById('bsp').disabled=false;
    startUp();
    addLog('System started — searching for sign / GPS...','SRCH','lbsr');
    setDisplay(0,'searching','none');
  }else{
    running=false;
    document.getElementById('bst').disabled=false;
    document.getElementById('bsp').disabled=true;
    stopUp();
    addLog('System stopped','STOP','lbx');
    setDisplay(0,'stopped','none');
  }
  fetch('/command',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({cmd:c})}).catch(()=>{});
}

function poll(){
  fetch('/status').then(r=>r.json()).then(d=>{
    document.getElementById('cp').className='pill on';
    document.getElementById('ct').textContent='ESP32 Connected';
    document.getElementById('gpswarn').style.display=d.gps_working?'none':'block';
    if(!running)return;

    const spd=d.speed||0, state=d.state||'stopped', src=d.source||'none';
    setDisplay(spd,state,src);

    // Searching bar countdown
    const timer=d.fallback_timer||0;
    document.getElementById('sbCount').textContent=timer+'s';
    const pct=Math.min(100,Math.round((timer/FALLBACK_TOTAL)*100));
    document.getElementById('sbFill').style.width=pct+'%';
    document.getElementById('gtiTxt').textContent=timer>0?timer+' s':(state==='gps'?'GPS active':'--');
    document.getElementById('gtiFill').style.width=pct+'%';

    // Log state changes
    if(state!==prevState){
      if(state==='searching')
        addLog('Searching for sign / GPS fix...','SRCH','lbsr');
      else if(state==='gps'&&prevState!=='stopped')
        addLog('GPS fallback active — no sign for 60s → 50 km/h','GPS','lbg');
      else if(state==='camera'&&(prevState==='gps'||prevState==='searching'))
        addLog('Camera sign detected!','CAM','lbc');
      prevState=state;
    }

    // Log source changes
    if(src!==prevSrc){
      if(spd>0){
        det++;
        document.getElementById('fdt').textContent=det;
        const badge=src==='camera'?'CAM':'GPS';
        const cls=src==='camera'?'lbc':'lbg';
        addLog('Speed limit: <b>'+spd+' km/h</b>',badge,cls);
      }
      prevSrc=src;
    }

    // GPS panel
    const g=d.gps||{};
    const isGps=state==='gps';
    document.getElementById('gst').textContent=running?'Active':'Standby';
    document.getElementById('gst').className='gv'+(isGps?' act':'');
    document.getElementById('gar').textContent=g.area||'Searching...';
    document.getElementById('gla').textContent=(g.lat&&g.lat!==0)?parseFloat(g.lat).toFixed(6):'---';
    document.getElementById('glo').textContent=(g.lon&&g.lon!==0)?parseFloat(g.lon).toFixed(6):'---';
    document.getElementById('gzo').textContent=g.zone||'--';

  }).catch(()=>{
    document.getElementById('cp').className='pill off';
    document.getElementById('ct').textContent='Disconnected';
  });
}

setInterval(poll,500);
poll();
</script>
</body>
</html>
)HTML";











// SECTION 12 — SETUP


void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.println(F("\n=============================="));
  Serial.println(F("   SpeedSense v4.2 — Boot"));
  Serial.println(F("=============================="));

  Wire.begin(OLED_SDA, OLED_SCL);
  bool oledOK = oled.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR);
  if (!oledOK) oledOK = oled.begin(SSD1306_SWITCHCAPVCC, 0x3D);
  if (oledOK) {
    oled.setRotation(0);
    oled.clearDisplay();
    oled.display();
    oledBoot();
    delay(1800);
    Serial.println(F("[OLED] OK"));
  } else {
    Serial.println(F("[OLED] FAILED"));
  }

  gpsInit();
  motorInit();

  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.printf("[WiFi] Connecting to %s...\n", WIFI_SSID);
  oledWiFi(0);

  int tries = 0;
  while (WiFi.status() != WL_CONNECTED && tries < 40) {
    delay(500);
    Serial.print(".");
    tries++;
    if (tries % 4 == 0) oledWiFi(0);
  }
  Serial.println();

  if (WiFi.status() == WL_CONNECTED) {
    wifiConnected = true;
    String ip = WiFi.localIP().toString();
    Serial.printf("[WiFi] Connected — IP: %s\n", ip.c_str());
    oledWiFi(1, ip);
    delay(2500);
  } else {
    Serial.println(F("[WiFi] FAILED — restarting"));
    oledWiFi(2);
    delay(4000);
    ESP.restart();
  }

  // Routes — OPTIONS first to avoid conflicts
  server.on("/speed",   HTTP_OPTIONS, [](AsyncWebServerRequest* req){ req->send(200); });
  server.on("/command", HTTP_OPTIONS, [](AsyncWebServerRequest* req){ req->send(200); });
  server.on("/",        HTTP_GET,     [](AsyncWebServerRequest* req){ req->send(200, "text/html", DASHBOARD); });
  server.on("/status",  HTTP_GET,     handleStatus);
  server.on("/ping",    HTTP_GET,     handlePing);
  server.on("/speed",   HTTP_POST,    [](AsyncWebServerRequest* req){}, NULL, handleSpeed);
  server.on("/command", HTTP_POST,    [](AsyncWebServerRequest* req){}, NULL, handleCommand);

  DefaultHeaders::Instance().addHeader("Access-Control-Allow-Origin",  "*");
  DefaultHeaders::Instance().addHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
  DefaultHeaders::Instance().addHeader("Access-Control-Allow-Headers", "Content-Type");

  server.begin();
  lastNewSignTime = millis();
  Serial.printf("\n  Dashboard: http://%s\n\n",
                WiFi.localIP().toString().c_str());
  oledMain();
}











// SECTION 13 — MAIN LOOP


void loop() {

  
  gpsTick();

  if (motorRunning) {

    unsigned long elapsed = millis() - lastNewSignTime;

    
    if (systemState != "gps" && elapsed >= GPS_FALLBACK_MS) {

      systemState  = "gps";
      speedSource  = "gps";

      // Determine speed: use GPS zone if available, else default
      int fallbackSpd = GPS_DEFAULT_SPEED;
      if (GPS_WORKING && gpsParser.location.isValid()) {
        fallbackSpd = gpsZoneSpeed(gpsLat, gpsLon);
        gpsZone     = String(fallbackSpd) + " km/h zone";
      } else {
        gpsZone = "Default (no GPS)";
      }

      applySpeed(fallbackSpd, "gps", true);
      Serial.printf("[GPS] Fallback → %d km/h\n", fallbackSpd);
    }

    // GPS fallback, update from zone DB
    if (systemState == "gps" && GPS_WORKING &&
        gpsParser.location.isValid()) {
      static unsigned long lastZoneCheck = 0;
      if (millis() - lastZoneCheck > 5000) {
        int z = gpsZoneSpeed(gpsLat, gpsLon);
        if (z != currentSpeed) {
          gpsZone = String(z) + " km/h zone";
          applySpeed(z, "gps", true);
        }
        lastZoneCheck = millis();
      }
    }
  }

  // Nominatim 
  if (wifiConnected && motorRunning && !nominatimBusy &&
      GPS_WORKING && gpsLat != 0.0 &&
      millis() - lastNominatimCall > NOMINATIM_MS) {
    fetchAreaName();
  }

  // OLED every 400ms 
  static unsigned long lastOled = 0;
  if (millis() - lastOled > 400) {
    oledMain();
    lastOled = millis();
  }

  //  Serial every 10s 
  static unsigned long lastPrint = 0;
  if (millis() - lastPrint > 10000) {
    unsigned long elapsed = millis() - lastNewSignTime;
    unsigned long remain  = 0;
    if (motorRunning && systemState != "gps" && elapsed < GPS_FALLBACK_MS)
      remain = (GPS_FALLBACK_MS - elapsed) / 1000;
    Serial.printf("[HB] state:%s src:%s spd:%d timer:%lus area:%s\n",
      systemState.c_str(), speedSource.c_str(),
      currentSpeed, remain, gpsAreaName.c_str());
    lastPrint = millis();
  }
}