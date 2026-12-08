#pragma once

// Inventory database (same project the website uses). The publishable key is safe to
// ship on a device: it only allows what the database's own rules allow.
#define SUPABASE_URL "https://epbpfkkktwwvblnzxenm.supabase.co"
#define SUPABASE_KEY "sb_publishable_retVr2FwuIk45iGf4s67JQ_mA1mbRyX"

// Barcode scanner module (GM65 / GM861 / Waveshare, TTL serial).
#define SCANNER_RX_PIN 16  // ESP32 pin wired to the scanner's TX
#define SCANNER_TX_PIN 17  // ESP32 pin wired to the scanner's RX
#define SCANNER_BAUD   9600

// Joystick module (KY-023 style). Power it from 3.3V, not 5V.
#define JOY_X_PIN  34
#define JOY_Y_PIN  35
#define JOY_SW_PIN 32
#define JOY_SWAP_XY  false  // flip these if the directions come out wrong
#define JOY_INVERT_X false
#define JOY_INVERT_Y false

// 0.96" SSD1306 OLED, 128x64, I2C on SDA 21 / SCL 22.
#define OLED_ADDRESS 0x3C

// Optional buzzer (active or passive). Set to -1 if none.
#define BUZZER_PIN 25

// After this long with no use, the scanner asks who is scanning again.
#define IDLE_RESET_MS (15UL * 60UL * 1000UL)
