#pragma once

// Copy this file to include/secrets.h and fill it in. secrets.h is never committed.

// Wi-Fi the scanner joins (2.4 GHz; the ESP32 can't use 5 GHz networks).
#define WIFI_SSID     "your-wifi-name"
#define WIFI_PASSWORD "your-wifi-password"

// The scanner's access code from Supabase:  select add_device('Front desk scanner');
#define DEVICE_TOKEN  "msd_paste_the_access_code_here"
