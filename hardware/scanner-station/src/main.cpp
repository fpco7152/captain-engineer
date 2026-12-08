// Scanner station: scan a box, pick In / Out with the joystick, confirm the lot, done.
// Talks straight to the inventory database; every change shows up on the website live,
// stamped with the name tag picked on the scanner and the note "Scanner: <name>".

#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <time.h>

#include "config.h"
#include "certs.h"
#if __has_include("secrets.h")
#include "secrets.h"
#else
#error "Copy include/secrets.example.h to include/secrets.h and fill in Wi-Fi + access code"
#endif

Adafruit_SSD1306 display(128, 64, &Wire, -1);
HardwareSerial ScannerSerial(2);

enum Screen { S_START, S_WHO, S_HOME, S_LOTS, S_CONFIRM, S_MESSAGE };
enum Ev { EV_NONE, EV_LEFT, EV_RIGHT, EV_UP, EV_DOWN, EV_PRESS, EV_LONG };

struct Lot {
  String id, lot, expiry;
  int qty;
  bool expired;
};

struct Pending {
  String productId, name, unit;
  bool track = false;
  int onHand = 0;
  bool in = true;
  String lotId, lot, expiry;
  int lotQty = 0;
  int qty = 1;
  int reason = 0;
  bool olderLot = false;
};

const char* REASONS[] = {"used", "wasted", "expired"};
const char* REASON_LABELS[] = {"Used", "Wasted", "Expired"};

Screen screen = S_START;
bool dirty = true;
bool modeIn = true;
String deviceName;
String people[12];
int peopleCount = 0;
int person = -1;
int cursor = 0;

Lot lots[8];
int lotCount = 0;
int shown[8];
int shownCount = 0;
Pending p;

String msgTitle, msgBody;
bool msgOk = false;
unsigned long msgUntil = 0;
unsigned long lastActivity = 0;

String scanBuf, usbBuf;
unsigned long scanLast = 0, usbLast = 0;

// ---------------------------------------------------------------- helpers

void beep(bool ok) {
  if (BUZZER_PIN < 0) return;
  if (ok) {
    tone(BUZZER_PIN, 2200, 80);
  } else {
    tone(BUZZER_PIN, 400, 350);
  }
}

// The OLED font is plain ASCII; turn "Juvéderm" into "Juvederm".
String ascii(const String& s) {
  static const char* from = "àáâãäåèéêëìíîïñòóôõöùúûüýÿÀÁÂÃÄÅÈÉÊËÌÍÎÏÑÒÓÔÕÖÙÚÛÜÝ";
  static const char* to = "aaaaaaeeeeiiiinooooouuuuyyAAAAAAEEEEIIIINOOOOOUUUUY";
  String out;
  for (unsigned i = 0; i < s.length(); i++) {
    unsigned char c = s[i];
    if (c < 0x80) {
      out += (char)c;
      continue;
    }
    if (c >= 0xC0 && c < 0xE0 && i + 1 < s.length()) {
      String two = s.substring(i, i + 2);
      int idx = String(from).indexOf(two);
      out += idx >= 0 ? to[idx / 2] : '?';
      i++;
    } else if (c >= 0xE0) {
      out += '?';
      i += (c >= 0xF0) ? 3 : 2;
    }
  }
  return out;
}

String jsonEscape(const String& s) {
  String out;
  for (unsigned i = 0; i < s.length(); i++) {
    unsigned char c = s[i];
    if (c == '"' || c == '\\') {
      out += '\\';
      out += (char)c;
    } else if (c < 0x20) {
      char buf[8];
      snprintf(buf, sizeof(buf), "\\u%04x", c);  // keeps the GS1 separator (0x1D)
      out += buf;
    } else {
      out += (char)c;
    }
  }
  return out;
}

// "2027-05-31" -> "05/31/27"
String shortDate(const String& iso) {
  if (iso.length() < 10) return iso;
  return iso.substring(5, 7) + "/" + iso.substring(8, 10) + "/" + iso.substring(2, 4);
}

String unitFor(int qty, const String& unit) {
  if (qty == 1 && unit.endsWith("s")) return unit.substring(0, unit.length() - 1);
  return unit;
}

void showMessage(const String& title, const String& body, bool ok, unsigned long ms = 6000) {
  msgTitle = title;
  msgBody = body;
  msgOk = ok;
  msgUntil = millis() + ms;
  screen = S_MESSAGE;
  dirty = true;
  beep(ok);
}

void showBusy(const String& text) {
  display.clearDisplay();
  display.setTextSize(1);
  display.setCursor(0, 28);
  display.print(text);
  display.display();
}

// ---------------------------------------------------------------- network

bool rpc(const char* fn, const String& body, JsonDocument& out, String& err) {
  if (WiFi.status() != WL_CONNECTED) {
    err = "No Wi-Fi. Check the network and try again.";
    return false;
  }
  WiFiClientSecure client;
  client.setCACert(ROOT_CAS);
  HTTPClient http;
  http.setTimeout(12000);
  if (!http.begin(client, String(SUPABASE_URL) + "/rest/v1/rpc/" + fn)) {
    err = "Could not reach the server";
    return false;
  }
  http.addHeader("apikey", SUPABASE_KEY);
  http.addHeader("Content-Type", "application/json");
  int code = http.POST(body);
  String resp = code > 0 ? http.getString() : "";
  http.end();

  if (code <= 0) {
    err = "No connection (" + HTTPClient::errorToString(code) + ")";
    return false;
  }
  DeserializationError jerr = deserializeJson(out, resp);
  if (code >= 200 && code < 300 && !jerr) return true;
  err = jerr ? "Server error " + String(code) : String(out["message"] | "Server error");
  return false;
}

bool hello() {
  showBusy("Signing in scanner...");
  JsonDocument doc;
  String err;
  String body = String("{\"p_token\":\"") + jsonEscape(DEVICE_TOKEN) + "\"}";
  if (!rpc("device_hello", body, doc, err)) {
    showMessage("Can't start", err, false, 10000);
    return false;
  }
  deviceName = String(doc["device"] | "Scanner");
  peopleCount = 0;
  for (JsonVariant v : doc["people"].as<JsonArray>()) {
    if (peopleCount < 12) people[peopleCount++] = String(v.as<const char*>());
  }
  return true;
}

void goWho() {
  if (!hello()) return;
  if (peopleCount == 0) {
    showMessage("No people", "Add a login in Supabase first.", false, 10000);
    return;
  }
  if (peopleCount == 1) {
    person = 0;
    screen = S_HOME;
  } else {
    cursor = person >= 0 ? person : 0;
    screen = S_WHO;
  }
  dirty = true;
}

// ---------------------------------------------------------------- flow

void selectLot(int i) {
  Lot& l = lots[i];
  p.lotId = l.id;
  p.lot = l.lot;
  if (p.expiry.length() == 0) p.expiry = l.expiry;
  p.lotQty = l.qty;
  if (!p.in && l.expired) p.reason = 2;
  p.olderLot = false;
  if (!p.in) {
    for (int j = 0; j < lotCount; j++) {
      if (j != i && lots[j].qty > 0 && !lots[j].expired && lots[j].expiry < l.expiry) p.olderLot = true;
    }
  }
}

void goConfirm() {
  p.qty = 1;
  screen = S_CONFIRM;
  dirty = true;
}

void handleScan(String code) {
  lastActivity = millis();
  if (person < 0) {
    showMessage("Who's scanning?", "Pick your name first.", false);
    return;
  }
  showBusy("Looking up...");
  JsonDocument doc;
  String err;
  String body = String("{\"p_token\":\"") + jsonEscape(DEVICE_TOKEN) + "\",\"p_code\":\"" + jsonEscape(code) + "\"}";
  if (!rpc("device_scan", body, doc, err)) {
    showMessage("Error", err, false);
    return;
  }
  if (!(doc["found"] | false)) {
    showMessage("Unknown barcode", String(doc["key"] | "") + "\nLink it on the website (Manage mode).", false, 8000);
    return;
  }

  p = Pending();
  p.in = modeIn;
  p.productId = String(doc["product"]["id"] | "");
  p.name = ascii(String(doc["product"]["name"] | ""));
  p.unit = ascii(String(doc["product"]["unit"] | ""));
  p.track = doc["product"]["track"] | false;
  p.onHand = doc["product"]["qty"] | 0;

  lotCount = 0;
  for (JsonObject l : doc["lots"].as<JsonArray>()) {
    if (lotCount >= 8) break;
    lots[lotCount++] = {String(l["id"] | ""), String(l["lot"] | ""), String(l["expiry"] | ""),
                        l["qty"] | 0, l["expired"] | false};
  }
  String scannedLot = doc["lot"] | "";
  String scannedExp = doc["expiry"] | "";
  String match = doc["lot_match"] | "";
  int matchIdx = -1;
  for (int i = 0; i < lotCount; i++) {
    if (lots[i].id == match) matchIdx = i;
  }

  if (!p.track) {
    goConfirm();
    return;
  }

  shownCount = 0;
  if (p.in) {
    if (scannedLot.length()) {
      p.expiry = scannedExp;
      if (matchIdx >= 0) {
        selectLot(matchIdx);
      } else if (scannedExp.length()) {
        p.lot = scannedLot;
      } else {
        showMessage("Need expiration", "Lot " + scannedLot + " is new and this barcode has no date. Receive it on the phone.", false, 9000);
        return;
      }
      goConfirm();
      return;
    }
    for (int i = 0; i < lotCount; i++) shown[shownCount++] = i;
    if (shownCount == 0) {
      showMessage("Need the lot", "Scan the square 2D code (it has the lot and date), or receive it on the phone.", false, 9000);
      return;
    }
  } else {
    if (scannedLot.length()) {
      if (matchIdx < 0 || lots[matchIdx].qty <= 0) {
        showMessage("Not in stock", "Lot " + scannedLot + " has none on hand.", false);
        return;
      }
      selectLot(matchIdx);
      goConfirm();
      return;
    }
    for (int i = 0; i < lotCount; i++) {
      if (lots[i].qty > 0) shown[shownCount++] = i;
    }
    if (shownCount == 0) {
      showMessage("None in stock", p.name, false);
      return;
    }
  }
  cursor = 0;
  screen = S_LOTS;
  dirty = true;
}

void save() {
  showBusy("Saving...");
  JsonDocument req;
  req["p_token"] = DEVICE_TOKEN;
  req["p_by"] = people[person];
  req["p_product_id"] = p.productId;
  req["p_direction"] = p.in ? "in" : "out";
  req["p_qty"] = p.qty;
  if (!p.in) req["p_reason"] = REASONS[p.reason];
  if (p.lotId.length()) req["p_lot_id"] = p.lotId;
  if (p.lot.length()) req["p_lot"] = p.lot;
  if (p.expiry.length()) req["p_expiry"] = p.expiry;
  String body;
  serializeJson(req, body);

  JsonDocument doc;
  String err;
  if (!rpc("device_move", body, doc, err)) {
    showMessage("Not saved", err, false, 9000);
    return;
  }
  int qty = doc["qty"] | 0;
  showMessage("Saved", p.name + "\nNow " + String(qty) + " " + unitFor(qty, p.unit) + " on hand", true, 3500);
}

int maxQty() {
  if (p.in) return 99;
  int cap = p.track ? p.lotQty : p.onHand;
  return cap > 0 ? min(cap, 99) : 99;
}

// ---------------------------------------------------------------- input

Ev readJoystick() {
  static int lastDir = EV_NONE;
  static unsigned long dirSince = 0, lastRepeat = 0;
  static bool btnDown = false, longFired = false;
  static unsigned long btnSince = 0;

  int x = analogRead(JOY_X_PIN);
  int y = analogRead(JOY_Y_PIN);
  if (JOY_SWAP_XY) std::swap(x, y);
  if (JOY_INVERT_X) x = 4095 - x;
  if (JOY_INVERT_Y) y = 4095 - y;

  int dir = EV_NONE;
  if (x < 900) dir = EV_LEFT;
  else if (x > 3200) dir = EV_RIGHT;
  else if (y < 900) dir = EV_UP;
  else if (y > 3200) dir = EV_DOWN;

  unsigned long now = millis();
  bool pressed = digitalRead(JOY_SW_PIN) == LOW;
  if (pressed && !btnDown) {
    btnDown = true;
    longFired = false;
    btnSince = now;
  } else if (pressed && !longFired && now - btnSince > 900) {
    longFired = true;
    return EV_LONG;
  } else if (!pressed && btnDown) {
    btnDown = false;
    if (!longFired && now - btnSince > 30) return EV_PRESS;
  }
  if (btnDown) return EV_NONE;  // pressing the stick wiggles it; ignore direction meanwhile

  if (dir != lastDir) {
    lastDir = dir;
    dirSince = lastRepeat = now;
    return (Ev)dir;
  }
  if (dir != EV_NONE && now - dirSince > 450 && now - lastRepeat > 140) {
    lastRepeat = now;
    return (Ev)dir;
  }
  return EV_NONE;
}

bool readLine(Stream& s, String& buf, unsigned long& last, String& out) {
  while (s.available()) {
    char c = s.read();
    last = millis();
    if (c == '\r' || c == '\n') {
      if (buf.length()) {
        out = buf;
        buf = "";
        return true;
      }
      continue;
    }
    if (buf.length() < 200) buf += c;
  }
  // Some scanners send no line ending; a short pause also ends the code.
  if (buf.length() && millis() - last > 150 && &s == &ScannerSerial) {
    out = buf;
    buf = "";
    return true;
  }
  return false;
}

void handleEvent(Ev ev) {
  if (ev == EV_NONE) return;
  lastActivity = millis();
  switch (screen) {
    case S_WHO:
      if (ev == EV_UP) cursor = (cursor + peopleCount - 1) % peopleCount;
      if (ev == EV_DOWN) cursor = (cursor + 1) % peopleCount;
      if (ev == EV_PRESS || ev == EV_RIGHT) {
        person = cursor;
        screen = S_HOME;
      }
      break;
    case S_HOME:
      if (ev == EV_LEFT || ev == EV_RIGHT || ev == EV_UP || ev == EV_DOWN || ev == EV_PRESS) modeIn = !modeIn;
      if (ev == EV_LONG) goWho();
      break;
    case S_LOTS:
      if (ev == EV_UP) cursor = (cursor + shownCount - 1) % shownCount;
      if (ev == EV_DOWN) cursor = (cursor + 1) % shownCount;
      if (ev == EV_LEFT || ev == EV_LONG) screen = S_HOME;
      if (ev == EV_PRESS || ev == EV_RIGHT) {
        selectLot(shown[cursor]);
        goConfirm();
      }
      break;
    case S_CONFIRM:
      if (ev == EV_UP) p.qty = min(p.qty + 1, maxQty());
      if (ev == EV_DOWN) p.qty = max(p.qty - 1, 1);
      if (!p.in && ev == EV_RIGHT) p.reason = (p.reason + 1) % 3;
      if (!p.in && ev == EV_LEFT) p.reason = (p.reason + 2) % 3;
      if (ev == EV_LONG) {
        showMessage("Cancelled", "Nothing was changed.", false, 2000);
        return;
      }
      if (ev == EV_PRESS) {
        save();
        return;
      }
      break;
    case S_MESSAGE:
      if (ev == EV_PRESS || ev == EV_LEFT) msgUntil = 0;
      break;
    default:
      break;
  }
  dirty = true;
}

// ---------------------------------------------------------------- drawing

void drawWrapped(const String& text, int y, int maxLines) {
  int line = 0;
  int start = 0;
  while (start < (int)text.length() && line < maxLines) {
    int nl = text.indexOf('\n', start);
    int end = nl >= 0 ? nl : text.length();
    if (end - start > 21) {
      end = start + 21;
      int space = text.lastIndexOf(' ', end);
      if (space > start) end = space;
    }
    display.setCursor(0, y + line * 9);
    display.print(text.substring(start, end));
    start = end;
    while (start < (int)text.length() && (text[start] == ' ' || text[start] == '\n')) start++;
    line++;
  }
}

void drawHeader(const String& left, const String& right) {
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.print(left);
  display.setCursor(128 - right.length() * 6, 0);
  display.print(right);
  display.drawFastHLine(0, 10, 128, SSD1306_WHITE);
}

void draw() {
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);
  String who = person >= 0 ? people[person] : "";

  switch (screen) {
    case S_START:
      display.setCursor(0, 28);
      display.print("Starting...");
      break;

    case S_WHO: {
      drawHeader("Who's scanning?", "");
      int first = max(0, min(cursor - 2, peopleCount - 5));
      for (int i = first; i < min(peopleCount, first + 5); i++) {
        int y = 13 + (i - first) * 10;
        if (i == cursor) {
          display.fillRect(0, y - 1, 128, 10, SSD1306_WHITE);
          display.setTextColor(SSD1306_BLACK);
        }
        display.setCursor(4, y);
        display.print(people[i]);
        display.setTextColor(SSD1306_WHITE);
      }
      break;
    }

    case S_HOME:
      drawHeader(who, WiFi.status() == WL_CONNECTED ? "" : "NO WIFI");
      display.setTextSize(3);
      display.setCursor(modeIn ? 46 : 37, 16);
      display.print(modeIn ? "IN" : "OUT");
      display.setTextSize(1);
      display.setCursor(0, 44);
      display.print(modeIn ? "Receiving stock" : "Taking out stock");
      display.setCursor(0, 55);
      display.print("Scan a box  < switch >");
      break;

    case S_LOTS: {
      drawHeader(p.in ? "IN: which lot?" : "OUT: confirm lot", "");
      int first = max(0, min(cursor - 2, shownCount - 5));
      for (int k = first; k < min(shownCount, first + 5); k++) {
        Lot& l = lots[shown[k]];
        int y = 13 + (k - first) * 10;
        if (k == cursor) {
          display.fillRect(0, y - 1, 128, 10, SSD1306_WHITE);
          display.setTextColor(SSD1306_BLACK);
        }
        String row = l.lot.substring(0, 8);
        while (row.length() < 9) row += ' ';
        row += l.expired ? "EXPIRED " : shortDate(l.expiry);
        row += " " + String(l.qty);
        display.setCursor(1, y);
        display.print(row);
        display.setTextColor(SSD1306_WHITE);
      }
      break;
    }

    case S_CONFIRM: {
      drawHeader(p.in ? "IN" : "OUT", who);
      display.setCursor(0, 13);
      display.print(p.name.substring(0, 21));
      display.setTextSize(2);
      display.setCursor(0, 24);
      display.print((p.in ? "+" : "-") + String(p.qty));
      display.setTextSize(1);
      display.setCursor(display.getCursorX() + 4, 31);
      display.print(unitFor(p.qty, p.unit));
      if (!p.in) {
        display.setCursor(80, 24);
        display.print("<");
        display.print(REASON_LABELS[p.reason]);
        display.print(">");
      }
      if (p.track) {
        display.setCursor(0, 43);
        display.print("Lot " + p.lot + (p.lotId.length() ? "" : " NEW"));
        display.setCursor(0, 53);
        display.print(p.olderLot ? "! Older lot on shelf" : "Exp " + shortDate(p.expiry));
      } else {
        display.setCursor(0, 48);
        display.print("On hand: " + String(p.onHand));
      }
      break;
    }

    case S_MESSAGE:
      drawHeader(msgTitle, msgOk ? "OK" : "");
      drawWrapped(msgBody, 14, 5);
      break;
  }
  display.display();
}

// ---------------------------------------------------------------- setup / loop

void setup() {
  Serial.begin(115200);
  ScannerSerial.begin(SCANNER_BAUD, SERIAL_8N1, SCANNER_RX_PIN, SCANNER_TX_PIN);
  pinMode(JOY_SW_PIN, INPUT_PULLUP);
  analogReadResolution(12);

  Wire.begin(21, 22);
  if (!display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDRESS)) {
    Serial.println("OLED not found - check wiring (SDA 21, SCL 22) and address 0x3C");
  }
  display.setTextColor(SSD1306_WHITE);

  showBusy("Connecting Wi-Fi...");
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) delay(250);
  if (WiFi.status() != WL_CONNECTED) {
    showMessage("No Wi-Fi", String("Can't join \"") + WIFI_SSID + "\". Check secrets.h. Retrying...", false, 5000);
    return;
  }

  // HTTPS certificate checks need the real date.
  showBusy("Setting the clock...");
  configTime(0, 0, "pool.ntp.org", "time.nist.gov");
  t0 = millis();
  while (time(nullptr) < 1700000000 && millis() - t0 < 10000) delay(200);

  lastActivity = millis();
  goWho();
  Serial.println("Ready. You can also type a barcode here and press Enter to test.");
}

void loop() {
  String code;
  if (readLine(ScannerSerial, scanBuf, scanLast, code) || readLine(Serial, usbBuf, usbLast, code)) {
    Serial.println("Scanned: " + code);
    if (screen == S_HOME || screen == S_LOTS || screen == S_CONFIRM || screen == S_MESSAGE) handleScan(code);
  }

  handleEvent(readJoystick());

  if (screen == S_MESSAGE && millis() > msgUntil) {
    if (person < 0 || deviceName.length() == 0) {
      if (WiFi.status() == WL_CONNECTED) {
        if (time(nullptr) < 1700000000) configTime(0, 0, "pool.ntp.org", "time.nist.gov");
        goWho();
      } else {
        msgUntil = millis() + 5000;
      }
    } else {
      screen = S_HOME;
    }
    dirty = true;
  }

  if (screen != S_WHO && peopleCount > 1 && person >= 0 && millis() - lastActivity > IDLE_RESET_MS) {
    person = -1;
    cursor = 0;
    screen = S_WHO;
    dirty = true;
  }

  static unsigned long lastDraw = 0;
  if (dirty || millis() - lastDraw > 2000) {
    draw();
    dirty = false;
    lastDraw = millis();
  }
  delay(10);
}
