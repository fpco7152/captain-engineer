# Scanner station

A small box that stays at the counter: scan a box, push the joystick to choose **In** or **Out**,
confirm the lot, press to save. It writes to the same database as the website, so changes show
up on everyone's phone right away. Each entry in the activity log carries the name tag picked on
the scanner (for example "Ali M.") and the note "Scanner: Front desk scanner".

The scanner can only record stock in and out. It can't see costs, edit products or add new ones.
Products still get their barcode in **Manage** mode on the website.

## Parts (about $45–60)

| Part | Notes |
| --- | --- |
| ESP32 DevKit V1 (ESP-WROOM-32, 30 or 38 pin) | The "Arduino" with Wi-Fi. A plain Arduino Uno has no Wi-Fi. |
| 2D barcode scanner module with TTL serial: **GM65**, **GM861** or **Waveshare Barcode Scanner Module** | Must read **Data Matrix**. That's the small square code on Botox / Dysport / Jeuveau / filler boxes that holds the lot and expiration. |
| KY-023 joystick module | Any 2-axis joystick with a push button. |
| 0.96" SSD1306 OLED, 128×64, I2C (4 pins) | Shows what's happening. |
| Optional: small buzzer | Beeps on save / error. |
| Jumper wires, a USB cable with **data** lines, a 5V USB charger | |

### Why not an ESP32-CAM?

An ESP32-CAM can't reliably read the Data Matrix codes on toxin and filler boxes: it doesn't have
the processing power, and it struggles with glare and focus. A scanner module does the decoding
itself, reads in a fraction of a second, and costs about the same. The firmware is written for
the scanner module.

## Wiring

| From | To ESP32 |
| --- | --- |
| Scanner **TX** | GPIO **16** |
| Scanner **RX** | GPIO **17** |
| Scanner **VCC** / **GND** | **5V (VIN)** / GND. Check your module's label. Most GM65 boards take 5V, and their TX is 3.3V-safe. |
| Joystick **VRx** | GPIO **34** |
| Joystick **VRy** | GPIO **35** |
| Joystick **SW** | GPIO **32** |
| Joystick **+5V** / **GND** | **3V3** / GND. Use 3.3V, not 5V, so the readings stay in range. |
| OLED **SDA** / **SCL** | GPIO **21** / GPIO **22** |
| OLED **VCC** / **GND** | 3V3 / GND |
| Buzzer **+** / **−** (optional) | GPIO **25** / GND |

**Scanner settings:**
- Set the module to **serial (UART/TTL) output at 9600 baud** and to send **Enter (CR)** after each code. This is the factory default on most GM65 units; the manual has setup barcodes you scan to change it.
- If the manual has a "GS1 / FNC1 output as GS (0x1D)" setting, turn it on.

## Program it with VS Code

1. Install **VS Code**, then the **PlatformIO IDE** extension (Extensions panel → search
   "PlatformIO"). Restart VS Code when it asks.
2. Get this folder onto your computer: `git clone` the repo (or GitHub → Code → Download ZIP), then in VS Code **File → Open Folder… → `hardware/scanner-station`**.
   PlatformIO downloads the ESP32 tools and libraries the first time; this takes a few minutes.
3. Copy `include/secrets.example.h` to `include/secrets.h` and fill in:
   - your Wi-Fi name and password (2.4 GHz network)
   - the scanner's access code (see below)

   `secrets.h` is git-ignored so the code never ends up on GitHub.
4. Plug the ESP32 in by USB. Click **→ (Upload)** in the blue bar at the bottom of VS Code.
   If it sits on `Connecting....`, hold the **BOOT** button on the ESP32 until upload starts.
   - Windows: if no COM port shows up, install the CP210x or CH340 USB driver. Which one depends on the chip next to the USB port.
5. Click the **plug icon (Serial Monitor)** to see what the scanner is doing.

   You can test without the scanner module: type a barcode into the Serial Monitor and press Enter. The parentheses form works too, for example `(01)00312345678906(17)270531(10)ABC123`.

## Access codes

Scanners are added only from the Supabase SQL Editor, the same way as logins:

```sql
select add_device('Front desk scanner');     -- shows the access code once
select reset_device('Front desk scanner');   -- issues a new code; the old one stops working
select remove_device('Front desk scanner');  -- the scanner stops working; history is kept
```

Only a hash of the code is stored, so a lost code can't be looked up again. Use `reset_device` to get a new one.

If a scanner is lost or stolen, run `remove_device`.

## Using it

| Screen | Joystick |
| --- | --- |
| **Who's scanning?** (only if there's more than one login) | up/down to pick your name, press to choose |
| **Home: IN / OUT** | any direction or a press switches In ↔ Out. Hold the button for 1 s to switch person. |
| Scan a box | the scanner looks it up |
| **Which lot?** (when the barcode has no lot) | up/down, press to choose, left to go back |
| **Confirm** | up/down sets the amount. For Out, left/right chooses Used / Wasted / Expired. Press to save; hold to cancel. |

The scanner follows the same rules as the website:
- **Lot-tracked products:**
  - Receiving needs a lot and an expiration. The square 2D code has both; a plain 1D barcode doesn't, so the scanner will ask you to pick an existing lot.
  - Taking out needs the lot confirmed, either from the scanned code or by picking it.
  - Expired lots can't be checked out as Used.
  - The scanner warns when an older lot is still on the shelf.
- **Simple products:** In / Out changes the count directly.
- **Unknown barcode:** link it to the product in **Manage** mode on the website, then scan again.

After 15 minutes without use it asks who's scanning again (when there's more than one login).

## Troubleshooting

| Screen says | Fix |
| --- | --- |
| `No Wi-Fi` | Check the Wi-Fi name and password in `secrets.h`. The ESP32 only joins 2.4 GHz networks. |
| `Scanner not recognized` | The access code is wrong or was reset/removed. Run `reset_device(...)`, paste the new code, and upload again. |
| `No connection (...)` | The network blocks the connection, or the clock didn't set. Make sure the Wi-Fi has internet access. |
| Nothing happens on scan | Check that scanner TX goes to GPIO 16 and the baud rate is 9600. Watch the Serial Monitor for `Scanned:` lines. |
| Joystick directions are backwards | Flip `JOY_SWAP_XY` / `JOY_INVERT_X` / `JOY_INVERT_Y` in `include/config.h`. |
