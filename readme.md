# E-Ink Cat Companion — Hanshow Stellar M3N@ / E31HA (250×122 BWR)

An ambient **RF-powered Tamagotchi cyber-pet, BLE privacy tracker radar, NFC interactive tag, and 3-color photo/slideshow display** built for **Hanshow Stellar `2.13"` (`250×122`) Black / White / Red** electronic shelf labels powered by the **Telink TLSR8359 (`TC32 / 8258`)** SoC.

---

## Table of Contents

1. [Overview & Key Features](#1-overview--key-features)
2. [Hardware Pinout & Specifications](#2-hardware-pinout--specifications)
3. [Display Architecture & 10-Second B/W Partial Updates](#3-display-architecture--10-second-bw-partial-updates)
4. [Tamagotchi Simulation & Evolution Mechanics](#4-tamagotchi-simulation--evolution-mechanics)
5. [BLE RF Crowd Scanner, Brand Counters & Anti-Tracking Radar](#5-ble-rf-crowd-scanner-brand-counters--anti-tracking-radar)
6. [NFC Field Wake, NDEF Tagging & Status RGB LED](#6-nfc-field-wake-ndef-tagging--status-rgb-led)
7. [Photo Mode & 12-Slot Flash Slideshow](#7-photo-mode--12-slot-flash-slideshow)
8. [Building the Firmware](#8-building-the-firmware)
9. [Flashing Over UART (CH340 / USB-TTL)](#9-flashing-over-uart-ch340--usb-ttl)
10. [Web Companion Studio & Local Server](#10-web-companion-studio--local-server)
11. [BLE GATT Protocol Reference](#11-ble-gatt-protocol-reference)
12. [Flash Memory Map](#12-flash-memory-map)
13. [Optional Apple Find My Broadcast (`AIR_TAG_OPEN`)](#13-optional-apple-find-my-broadcast-air_tag_open)

---

## 1. Overview & Key Features

Instead of displaying a static store price or basic clock, this firmware turns a repurposable Hanshow Stellar ESL into a self-contained desk & pocket companion:

- **Expressive Animated Cat (`250×122` BWR E-Paper):** Dynamic 4-frame animations every **10 seconds** when awake or detecting activity — blinking, winking, kneading front paws, wagging tail, chewing during RF meals, shivering & wearing a knit pom-pom beanie in cold weather (`<15 °C`), sweating & panting in heat (`>30 °C`), plus environment-matched backgrounds (`ENV:COZY HOME`, `ENV:CAFE/DESK`, `ENV:CITY RUSH`, `ENV:OUTDOORS`, `ENV:QUIET RM`) and weather props.
- **Tag-to-Tag Cat Playdates (`0x71CA`):** Nearby tags running this firmware automatically recognize each other via passive BLE beacons, drawing a visiting mini friend cat with floating hearts (`Playdate! +XP`), blinking magenta, and awarding **+6 XP / +10% Joy / -8% Stress**.
- **BLE RF Nourishment, Brand Radar & Trust Whitelist:** Every **30 seconds**, a passive 1.65s multi-channel BLE scan counts unique nearby devices (up to 40 cached MACs), classifies **Apple (`AP`)**, **Samsung (`SM`)**, **Google (`GG`)**, and **Other (`OT`)**, and flags separated or persistently following trackers (`AirTag`, `Find My`, `Samsung SmartTag`, `Google FMDN`, `Tile`, `DULT`). Your own trackers can be silenced permanently via the Web Studio **Trust This Tracker** whitelist (up to 4 MACs saved in flash).
- **NFC Interactive Care:** Tapping the tag with any smartphone wakes the **FM11NC08I** NFC chip (`IRQ` pin `PC4`), awarding **+5 XP**, **+5% Joy**, and **-6% Stress**, while also supporting Web NFC URI/Text/Wi-Fi writes.
- **Web Companion, QR Generator & 12-Slot Slideshow:** Drag-and-drop image dithering (`BWR Atkinson`, `Floyd-Steinberg`, `Bayer`), pure-JS **QR Code Studio** (URL, Text, Wi-Fi), quick pixel pen, **Photo Mode** countdowns, and a **12-slot Flash Slideshow** (`0x40000`–`0x57FFF`).

---

## 2. Hardware Pinout & Specifications

| Subsystem | Hardware / IC | MCU Pin(s) / Bus | Notes |
| --- | --- | --- | --- |
| **SoC** | Telink `TLSR8359` (`8258` arch) | 24 MHz system clock | 512 KB internal SPI flash, Deep Retention sleep |
| **E-Paper Panel** | `2.13"` `250×122` SSD1680 BWR | `CS=PB4`, `CLK=PB5`, `MOSI=PB6`, `DC=PD7`, `RST=PD4`, `BUSY=PA1`, `EN=PC5` | `296` gates (cols `295..46`), `16` bytes (`128 px`) height stride |
| **Status RGB LED** | Common-anode RGB LED (Active-LOW) | `Blue=PA7`, `Red=PD2`, `Green=PD3` | `0 = ON`, `1 = OFF`, brief `5 ms` / `25 ms` micro-pulses |
| **NFC EEPROM** | `FM11NC08I` ISO-14443A Dual-Interface | `SDA=PC0`, `SCL=PC1`, `CS=PC6`, `IRQ=PC4` | I2C addr `0xAE`, `1024 B` EEPROM (`16 B` pages) |
| **UART Console / Flash** | Hardware / Software Serial | `RXD=PA0`, `TXD=PB1` | Used for initial firmware flashing (`RTS` resets SoC) |
| **Temperature** | Built-in SSD1680 sensor | Command `0x1B` via SPI | Updated periodically via `EPD_refresh_temp()` |
| **Power** | Dual CR2450 coin cells (3.0 V nominal) | Internal ADC battery check | Advertised as BLE `S24_XXXXXX` (`XXYY` = `mac_public[1..0]`) |

---

## 3. Display Architecture & 10-Second B/W Partial Updates

### Buffer & Memory Layout
- Logical viewport: **`250 × 122`** pixels.
- Physical RAM stride: **`250 × 128`** bits (`16` bytes × `250` columns = **`4000` bytes per plane**).
- Dual framebuffer planes:
  - **Black/White plane (`0x24`)**: `1 = White`, `0 = Black` (packed in `epd_buffer`).
  - **Red plane (`0x26`)**: `1 = Red`, `0 = Transparent / Defer to BW` (packed in `epd_red_buffer`). Any RED pixel must have `BW = 1` underneath so black ink isn't pulled alongside red pigment.

### Why Black/White Partial Updates Run Every 10s While RED Stays Fixed
- **B/W Partial Refresh (`LUT_bwr_213_part` in `Firmware/src/epd_bwr_213.c`):** Uses a `~15 Hz` (`~2.9 s` slow-drive, HiZ border `0xC0`) partial LUT that briefly loosens B/W microcapsules (`0x90` / `0x60`) while holding RED at `0 V` (`0x00` in LUT2/LUT3). This keeps 1-pixel `FONT_6x8` text crisp with minimal smudging during 10-second animations, followed by a scheduled **full clean refresh every 30 minutes** (configurable `5..120 min`).
- **RED Hardware Constraint:** On tri-color SSD1680 BWR displays, red capsules are larger, slower, and share a common top ITO electrode. Moving or erasing arbitrary red pixels on a partial waveform leaves pink/brown ghosting across the canvas. Therefore:
  1. The cat's **red scarf & nose (`CAT_POSE_HAPPY`) stay spatially fixed** across all poses (`HAPPY`, `EATING`, `SLEEPING`, `STRESSED`, `ALERT`, `SAD`, `CYBER`).
  2. **`epd.c` tracks `fnv1a_32(epd_red_buffer)` (`last_red_hash`)**: normal mood/weather/animation updates stay 100% partial and flicker-free, promoting to a full AC refresh *only* on first boot, scheduled cleanup, manual redraw (`0xE2`), or when the top-right **RED tracker alert** changes state.
  3. Top-right tracker labels (`AIRTAG`, `SMARTAG`, etc.) render **non-inverted (`bInvert = 0`) RED strokes on pure white** with a 1px underline so red e-ink bleed never swallows thin letter gaps.

---

## 4. Tamagotchi Simulation & Evolution Mechanics

State persists to flash (`0x60000`) every 30 minutes and whenever settings or name change.

### XP Sources & Evolution Stages

| Stage | Unlock Condition | Visual Changes |
| --- | --- | --- |
| **Kitten** (`0`) | Default start (`0 XP`) | Base sprite & playful yarn ball prop |
| **Cat** (`1`) | `XP >= 150` **or** `Age >= 24 hours` (`1440 m`) | Full grown companion |
| **Cyber Cat** (`2`) | `XP >= 500` **or** `Age >= 72 hours` (`4320 m`) | Cyber visor glint, pulsing ear antenna, spinning cyber-cube prop, `"Cyber Purr~"` |

| Action / Event | XP Earned | Stat Changes |
| --- | --- | --- |
| **30s Passive Scan (`1–2` BLE devs, not crowded)** | **+1 XP** | `+1..4` Food, `-5` Stress, `+1` Joy every 60s, `RF++` |
| **30s Passive Scan (`≥ 3` BLE devs, not crowded)** | **+2 XP** | Same as above (extra XP bonus) |
| **Tag-to-Tag Playdate (`0x71CA`, 30m cooldown/friend)** | **+6 XP** | `+10` Joy, `-8` Stress, `playdates_total++`, Magenta flash |
| **Web Care: Pet Cat (`0xC0`)** | **+3 XP** | `+8` Joy, `-10` Stress |
| **Web Care: Give RF Treat (`0xC1`)** | **+4 XP** | `+15` Food, `+4` Joy |
| **Physical NFC Phone Tap (`IRQ PC4`)** | **+5 XP** | `+5` Joy, `-6` Stress, `NFC++` |

### Mood Priority Order & Environment Classification
1. **`PET_MOOD_ALERT`**: Active separated or persistent following tracker (`AIRTAG`, `SMARTAG`, `TILE`, `G-FMD`, `DULT`, `FOLLOW!`).
2. **`PET_MOOD_STRESSED`**: Unique nearby BLE count exceeds `crowd_limit` (default `30`) **or** `stress >= 60`. Overcrowding adds `+4 + 2*(excess)` Stress per 30s and drains Joy & Energy.
3. **`PET_MOOD_HUNGRY`**: `hunger < 25` (hunger decays `-1` every 6 minutes).
4. **`PET_MOOD_COLD`**: `temp < 15 °C` — cat wears knit winter beanie & shivers; campfire & waving snowman appear.
5. **`PET_MOOD_HOT`**: `temp > 30 °C` — cat pants & sweats; spinning desk fan, heat waves & iced drink appear.
6. **`PET_MOOD_EATING`**: Brief chewing state triggered by RF meals or treats (`^ ^` eyes + open/closed mouth + floor food bowl).
7. **`PET_MOOD_SLEEPING`**: Nighttime (`23:00–06:59`, when disconnected, not in an active Playdate, and not just petted) OR `batt_pct < 15` / `energy < 20`. Night rest restores `+2` Energy per 30s.
8. **`PET_MOOD_HAPPY`**: Cozy daytime baseline (or active Playdate!) with winks, purr-squints, paw-kneading taps, wagging tail, and environment perimeter props.

#### Environment Profiles (EMA-Smoothed + 2-Window Hysteresis)
Every scan computes the consecutive-window MAC `repeat_pct` against `prev_macs`, updates a smoothed `ema_devs_x4` & `ema_rep_x4`, and requires **2 consecutive agreeing scan windows** (`ENV_CONFIRM_WINDOWS`) before switching profile (and leaves E-Paper perimeter zones clean of the cat sprite & red scarf):

| Profile | Screen Label | Signal Criteria | Perimeter Background Props |
| --- | --- | --- | --- |
| **`ENV_QUIET`** | `ENV:QUIET RM` | `<= 2` smoothed devices | Rolling yarn ball & floating calm motes |
| **`ENV_HOME`** | `ENV:COZY HOME` | Steady repeat rate (`>= 50%`, or `>= 38%` evening/night) | Hanging lamp shelf, potted indoor plant, rug dashes, steaming mug |
| **`ENV_DESK`** | `ENV:CAFE/DESK` | Medium count (`4..15`) with mixed familiarity (`25..49%`) | Mini desk lamp, open laptop, notebook stack, coffee cup |
| **`ENV_TRANSIT`** | `ENV:CITY RUSH` | High churn / busy area (`devs >= 12` & `repeat < 25%`, or `>= 18` devs) | City skyline blocks, drifting breeze lines, rolling scooter |
| **`ENV_OUTDOORS`** | `ENV:OUTDOORS` | Light transient / daytime sparse moving crowd | Layered pine sapling, fluttering butterfly, horizon snail |

---

## 5. BLE RF Crowd Scanner, Brand Counters & Anti-Tracking Radar

Implemented in `Firmware/src/rf_scanner.c` + deep-retention re-arming in `Firmware/src/ble.c` (`ble_ensure_scan_ready()`):

- **Deep-Retention Safe Passive Scanning:** Because Telink's `liblt_8258.a` stores scan callbacks in `.bss` (zeroed during deep-retention sleep), `ble_init_deepRetn()` and `ble_ensure_scan_ready()` re-register `blc_ll_initScanning_module()`, HCI event mask, and `ble_hci_event_handler` cleanly on every wakeup.
- **Scan Timing:** Runs every **30s** for **`1650 ms`** (`SCAN_INTERVAL_50MS`, passive, duplicate filter disabled) so at least one full `ADVERTISING_INTERVAL` (`1600` ticks ≈ `1000 ms`) completes plus `>600 ms` of multi-channel RX. Never aborts early unless interrupted by active OTA/image transfer; EPD refreshes wait until `rf->scanning_active == 0`.
- **Per-Brand Classification (`AP`, `SM`, `GG`, `OT`):** Inspects Manufacturer Specific Data (`0xFF`) and 16-bit Service Data/UUIDs (`0x16`, `0x02`, `0x03`):
  - **Apple (`AP`):** Company ID `0x004C`, DULT `0xFCB2` subtype `0x01`.
  - **Samsung (`SM`):** Company ID `0x0075`, Service UUIDs `0xFD5A`, `0xFE59`, `0xFD69`.
  - **Google (`GG`):** Company ID `0x00E0`, Service UUIDs `0xFEAA`, `0xFE9F`, `0xFE2C`, `0xFD2D`, DULT `0xFCB2` subtype `0x02`.
  - **Other (`OT`):** All remaining BLE peripherals (upgraded dynamically if Scan Response arrives later in the same window).

### Anti-Stalking & Owner-Separation Logic

| Ecosystem | Packet Rule | Instant Alert? | Persistent Following? |
| --- | --- | --- | --- |
| **Apple Find My (`0x004C`, `0x12`)** | Long frame (`fm_len >= 0x18`): `dev_kind` (`bits 5:4`) `0x10` (AirTag) or `0x20` (3P Find My) **AND** `maintained` (`bit 2`) == `0` | **Yes** (`AIRTAG`) | Monitored (`AIRTAG*` if `≥10m & ≥8` windows) |
| **Apple Short Frame / iPhone / Mac / AirPods** | `fm_len == 0x02` (Near-Owner Item) or `dev_kind == 0x00 / 0x30` | **No** (ignored as instant alert) | Short Item frame monitored for persistent following |
| **Samsung SmartTag (`0xFD5A`)** | `tag_state = (ad_val[2] >> 5) & 0x07`: `2` (Lost `≥15m`) or `3` (Overmature `≥24h`) | **Yes** (`SMARTAG`) | States `1` & `4..6` monitored (`SMRTAG*`) |
| **Google FMDN (`0xFEAA`)** | `ad_val[2] == 0x41` (Unwanted/Separated) | **Yes** (`G-FMD`) | `0x40` (Near owner) monitored |
| **IETF DULT (`0xFCB2`)** | Near-owner bit `0` cleared (`!near_owner`) | **Yes** (`DULT` / Brand) | Monitored across windows |
| **Tile (`0xFEED` / `0xFEEC`)** | No owner-separation bit in public ADV packet | **No** (avoids false positives) | Monitored (`TILE*` after `≥10m & ≥8` windows) |

**Persistent Following & Trusted Tracker Whitelist:** Up to `12` tracker candidates (`RF_MAX_PERSIST_TRACKERS`) are aged out after `180 s` (`RF_TRACKER_TTL_SEC`). Any non-trusted tracker seen continuously for **`>= 600 s` (10 min)** across **`>= 8` distinct scan windows** with `RSSI >= -88 dBm` is flagged as **`stalking = 1`** (`FOLLOW!`, `AIRTAG*`, `TILE*`, `SMRTAG*`) regardless of owner status. Trackers saved in `trusted_macs[4][6]` (via Web UI `0xCF`) are bypassed before both instant and persistent scoring.

**Tag-to-Tag Playdate Beacon (`0x71CA`):** Each tag appends a 5-byte Manufacturer AD struct `{0x04, 0xFF, 0xCA, 0x71, stage}` to its BLE advertising payload. When another tag spots this signature, it sets `playdate_active = 1` for `150 s`, renders a stage-aware mini friend cat with floating hearts on the right horizon (`x=80..94`), and triggers a `25 ms` magenta pulse + XP/Joy bonus (with a `30 min` per-friend XP cooldown).

---

## 6. NFC Field Wake, NDEF Tagging & Status RGB LED

- **NFC Hardware Wake (`Firmware/src/nfc.c`):**
  - `init_nfc()` sends the `FM11NC08I` init sequence (`{0x03, 0xB5, 0xA0}`), pulls `CS=PC6` high, and enables a `10 kΩ` pull-up on `IRQ=PC4` (re-applied after every deep-retention wakeup in `nfc_restore_gpio()` because `gpio_init(0)` clears `PC4` input enable).
  - Requires a `3 s` post-boot settle guard plus **15 ms sustained LOW** on `PC4` (and `5 s` cooldown) before incrementing `nfc_taps` and awarding `+5 XP`.
  - Supports BLE NDEF URI (`0x21 0x00`), UTF-8 Text (`0x21 0x01`), raw read (`0x22`), and raw write (`0x20`) with automatic backup to flash (`0x61000`).
- **RGB LED Indicators (`Firmware/src/led.c`):**
  - **Quick Welcome / Discovery Flashes:** `25 ms` **BLUE** flash when a brand-new MAC appears (`10 s` cooldown), or `25 ms` **MAGENTA** flash when a new Playdate begins.
  - **Heartbeat Blink (every `30s` if `led_mode=1`, `10s` if `led_mode=2`, `5 ms` duration):**
    - `RED`: Tracker alert active, `hunger < 15%`, or `battery < 15%`.
    - `YELLOW`: Overcrowded (`DEV > limit`), `stress >= 60%`, or temp `<15 °C / >30 °C`.
    - `MAGENTA`: Playdate currently active (`playdate_active == 1`).
    - `CYAN`: Active BLE connection.
    - `GREEN`: Healthy Tamagotchi baseline.

---

## 7. Photo Mode & 12-Slot Flash Slideshow

- **Photo Mode (`DISPLAY_MODE_PHOTO`):** Uploads two 4000-byte planes (BW + RED) or loads a flash slot with a custom countdown in seconds (`0 = Permanent`). While in Photo Mode or Slideshow Mode, background BLE scanning, NFC IRQ polling, LED heartbeats, and 30s simulation ticks pause automatically to maximize coin-cell longevity. When the countdown expires (or `0x14` / `0xE1 0x00` is sent), the tag automatically returns to **Tamagotchi Mode**.
- **Slideshow Mode (`DISPLAY_MODE_SLIDESHOW`):** Stores up to **12 BWR frames** in flash (`0x40000`–`0x57FFF`, 8 KB per slot), tracks individual per-slide durations (`>= 5 s`) and an optional total slideshow duration (`0 = loop forever`), and saves playlist config (`0x62000`).

---

## 8. Building the Firmware

The repository includes the Telink TC32 cross-compiler toolchain and `makefile` inside `/Firmware`.

### Build Commands (Linux / Windows)

```bash
# Linux (using Firmware/tc32_linux)
cd Firmware
make clean && make

# Windows (using Firmware/makeit.exe)
cd Firmware
makeit.exe clean && makeit.exe -j12
```

If using a custom environment, ensure the full `tc32_linux` toolchain (including `libexec/gcc/tc32-elf/.../cc1`) is present in `Firmware/tc32_linux`. Successful compilation outputs **`Firmware/ATC_Paper.bin`** (plus `out/ATC_Paper.elf` and `out/ATC_Paper.lst`) with CRC32 patched by `tl_fireware_tools.py`.

---

## 9. Flashing Over UART (CH340 / USB-TTL)

> **Important:** BLE OTA from legacy stock Hanshow firmware can leave incompatible bootloader/display partitions or fail mid-transfer. Always flash initial firmware over **UART**, and **disconnect TX/RX wires** afterward before testing BLE scanning or phone connections.

1. Remove the rear battery cover and locate the **TLSR8359** debug pads (`VCC`, `GND`, `RX`, `TX`, `RTS` — see `/USB_UART_Flashing_connection.jpg`).
2. Wire a **3.3V USB-to-TTL (CH340)** adapter:
   - Adapter `3.3V` → Tag `VCC`
   - Adapter `GND` → Tag `GND`
   - Adapter `TX` → Tag `RX` (via 1 kΩ resistor or direct 3.3 V logic)
   - Adapter `RTS` → Tag `RTS/RESET` (or tap `RTS` to `GND` right when starting unlock if not wired)
3. Open **`http://localhost:3000/uart_flasher.html`** (or `atc1441.github.io/ATC_TLSR_Paper_UART_Flasher.html`) in Chrome/Edge at **`460800` baud**.
4. Select **`Firmware/ATC_Paper.bin`**.
5. Click **Unlock Flash**, then **Write to Flash**. When finished, unplug UART wires and insert batteries — the screen will draw a full crisp Tamagotchi frame and flash green briefly.

---

## 10. Web Companion Studio & Local Server

Start the lightweight Express server included in the repository root:

```bash
npm install
npm start
# Open http://localhost:3000 in Chrome or Edge
```

### Studio Features (`web_tools/index.html`)
- **3-Color Image Uploader & QR Code Studio (`250×122`):** Drag-and-drop PNG/JPG/WebP/SVG with collapsible settings (`Crop & Fit`, `BWR Atkinson / Floyd-Steinberg`, Brightness, Contrast, B&W Threshold, Invert, Rotate 90°, Quick Sketch pen) plus a built-in **QR Code Generator** (URL, Text, or Wi-Fi join cards with integer scaling, 4-module quiet zone, and optional copy to NFC Writer).
- **Photo Mode & Timed Return:** Preset durations (`Permanent`, `30s`, `2m`, `5m`, `15m`, `1h`, or custom seconds) plus live countdown update without re-uploading (`0x05`) and one-click **Return to Tamagotchi (`0x14`)**.
- **Slideshow & Flash Slots:** Queue up to 12 frames, set per-slide timers and total run time, or directly inspect/load/erase slots `0–11`.
- **Live Telemetry, Playdates & Trust Control:** Displays live Food/Joy/Energy/Stress bars, **Environment Profile** & repeat %, active **Playdate** status, per-brand device counts (`AP`, `SM`, `GG`, `OT`), tracker alert banner with **Trust This Tracker (`0xCF`)** / **Reset Trusted (`0xCE`)**, RTC sync (`0xDD`), and care actions (`Pet Cat`, `Give Treat`, `Scan Area Now`).

---

## 11. BLE GATT Protocol Reference

Advertised device name: **`S24_XXXXXX`** (last 3 bytes of public MAC).

### Services & Characteristics

| Service | Service UUID | Characteristic UUID | Properties |
| --- | --- | --- | --- |
| **EPD / Photo / NFC (`EPD_BLE`)** | `13187b10-eba9-a3ba-044e-83d3217d9a38` | `4b646063-6264-f3a7-8941-e65356ea82fe` | Write / WriteNoRsp / Notify |
| **Telink RxTx Telemetry & Control** | `00001f10-0000-1000-8000-00805f9b34fb` | `00001f1f-0000-1000-8000-00805f9b34fb` | Read / Write / WriteNoRsp / Notify |
| **Telink OTA** | `00010203-0405-0607-0809-0a0b0c0d1912` | `00010203-0405-0607-0809-0a0b0c0d2b12` | Read / WriteNoRsp |

### `EPD_BLE` Commands

| Opcode | Payload Format | Description |
| --- | --- | --- |
| `0x00` | `[0x00][bw_fill][red_fill]` | Initialize `4000 B` upload staging buffers & lock fast BLE conn interval |
| `0x01` | `[0x01][full_flag][dur_4B_BE]` | Display uploaded buffers & enter Photo Mode (`dur = 0` permanent, `>0` auto-return sec) |
| `0x03` | `[0x03][plane][off_hi][off_lo][data...]` | Write up to `240 B` chunk (`plane = 0xFF` BW, other = RED); notifies `[len_hi, len_lo]` |
| `0x04` | `[0x04]` | Decode staged TIFF G4 image & enter permanent Photo Mode |
| `0x05` | `[0x05][dur_4B_BE]` | Update active Photo Mode countdown timer in seconds without re-uploading |
| `0x10` | `[0x10][slot]` | Erase flash photo slot (`0..11`) |
| `0x11` | `[0x11][slot]` | Save staged BW + RED buffers into flash slot (`0..11`); notifies `[0x11, slot, ok]` |
| `0x12` | `[0x12][slot][dur_4B_BE?]` | Load & display flash slot in Photo Mode |
| `0x13` | `[0x13][count][total_4B_BE][s0_2B_BE...]` | Save & start Slideshow across slots `0..count-1` (min `5s`/slide, `total=0` loop forever) |
| `0x14` | `[0x14]` | Stop Photo/Slideshow and return immediately to Tamagotchi Mode |
| `0x20` | `[0x20][off_hi][off_lo][bytes...]` | Write raw bytes to `FM11NC08I` NFC EEPROM |
| `0x21` | `[0x21][type][...]` | Write NDEF record (`type=0` URI `[prefix][utf8]`, `type=1` UTF-8 Text) + flash backup |
| `0x22` | `[0x22][off_hi][off_lo][len]` | Read up to 16 bytes from `FM11NC08I` EEPROM |

### `RxTx` Control & Telemetry Opcodes

| Opcode | Direction | Payload / Meaning |
| --- | --- | --- |
| `0xC0` | Write | Pet Cat (`+8` Joy, `-10` Stress, `+3` XP) + push telemetry |
| `0xC1` | Write | Give RF Treat (`+15` Food, `+4` Joy, `+4` XP) + push telemetry |
| `0xC2` | Write | Rename pet: `[0xC2][len][ASCII...]` (`max 10 chars`) |
| `0xC3` | Write | Set LED mode: `[0xC3][0=Off, 1=30s, 2=10s]` |
| `0xC4` | Write | Set Crowd limit: `[0xC4][3..255]` (default `30`) |
| `0xC5` | Write | Set full-screen refresh interval: `[0xC5][5..120 min]` (default `30`) |
| `0xC6` | Write / Notify | Request / Receive 20B primary telemetry (`mode, stage, mood, food, joy, energy, stress, tempC, batt%, devs, crowded, trkCount, trkMask, trkRssi, age_u16, xp_u16, slideIdx`) |
| `0xC7` | Write | Reset pet progress back to Kitten (`MOCHI`) |
| `0xC8` | Write | Trigger immediate passive BLE RF scan window |
| `0xC9` | Notify | 20B extended telemetry (`brand AP/SM/GG/OT, crowdLim, refMin, ledMode, stalking, persistMon, peakRssi, rfMeals_u16, nfcTaps_u16, totalAlerts_u16, battMv_u16, slideCount`) |
| `0xCA` | Notify | Pet ASCII name packet (`[0xCA][name...]`) |
| `0xCB` | Notify | 20B Radar, Environment & Playdate telemetry (`active, trkType, trkRssi, trkFlags, trkMac[6], envProfile, repeatPct, playdateActive, friendStage, playdateRssi, playdatesTotal_u16, trustedCount, friendMac0`) |
| `0xCE` | Write | Clear all saved trusted tracker MACs (`trusted_count = 0`) |
| `0xCF` | Write | Trust tracker MAC: `[0xCF][mac0..5]` (max `4` slots persisted in flash) |
| `0xDD` | Write | Sync RTC: `[0xDD][unix_4B_BE][year_2B_BE][month][day][weekday]` |
| `0xE1` | Write | Mode switch (`0/1/2` = Tamagotchi, `3` = Photo, `4` = Resume Slideshow) |
| `0xE2` | Write | Force full BWR screen refresh |

---

## 12. Flash Memory Map

| Address Range | Size | Purpose |
| --- | --- | --- |
| `0x40000 – 0x57FFF` | `96 KB` (`12 × 8 KB`) | 12 Photo / Slideshow slots (`+0x0000` BW 4000 B, `+0x1000` RED 4000 B per slot) |
| `0x60000 – 0x60FFF` | `4 KB` | Persisted `pet_state_t` (`"CAT2"` magic + XOR CRC; auto-migrates `"CAT1"`) |
| `0x61000 – 0x61FFF` | `4 KB` | Backup of latest NDEF NFC user area |
| `0x62000 – 0x62FFF` | `4 KB` | Persisted `slideshow_config_t` (`"SLD1"` magic + XOR CRC) |

---

## 13. Optional Apple Find My Broadcast (`AIR_TAG_OPEN`)

In `Firmware/src/ble.c`, `AIR_TAG_OPEN` defaults to `0` (disabled). If you wish to beacon your own Macless-Haystack / OpenHaystack public key every 17 seconds while in Tamagotchi mode:

1. Replace the 28-byte `PUB_KEY[28]` array in `Firmware/src/ble.c` with your own key.
2. Set `RAM uint8_t AIR_TAG_OPEN = 1;`.
3. Rebuild and flash via UART.

---

*Built upon the foundational TLSR8359 e-paper framework by [ATC_TLSR_Paper](https://github.com/atc1441/ATC_TLSR_Paper).*
