# esp32-blind: Motorline blinds, bridged to MQTT

Firmware for an ESP32 + CC1101 that speaks the **KeeLoq/HCS200** rolling-code
RF protocol used by Motorline roller-blind motors, and exposes it as plain
MQTT commands, so you can drive blinds that only came with a physical remote
from Home Assistant (or anything else that speaks MQTT).

It behaves like the real remote over RF: same protocol, same rolling-code
counter logic. It does **not** need to be paired as a "new remote" on the
receivers; it reuses the serial number and device key of a remote you
already own, which you configure yourself (see below). It only transmits; it
never needs to receive anything from the blinds.

This started because a friend wanted their brand's roller blinds in Home
Assistant and the motor had no official integration, just the physical
remote. We reverse engineered the RF protocol with an SDR and built this to
drive it.

## Hardware

- An ESP32 board with an onboard SSD1306 OLED (tested on a "Lolin32 OLED"
  board). The OLED is optional, the firmware runs fine without one.
- A CC1101 433 MHz module, wired as:

  | CC1101 | ESP32 GPIO |
  |---|---|
  | SCK  | 14 |
  | MISO | 39 |
  | MOSI | 13 |
  | CS   | 16 |
  | GDO0 | 25 |

  (OLED, if present, uses I2C on GPIO5/SDA and GPIO4/SCL, no extra wiring
  needed beyond what the board already has onboard.)

## Getting your own remote's secrets

The firmware needs, per button you want to control, the serial number and
derived *device key* of a real remote you own. These are never hardcoded in
this repository; you extract them once from your own remote and then type
them into the device's own settings page. Treat them like a password: anyone
with your serial + device key can operate your blinds.

This isn't Motorline-specific. KeeLoq/HCS200 is used by many gate, garage
door and roller-blind brands, and the serial + device key for all of them
are obtained the same way:

1. **Capture a few button presses with an SDR** tuned to your remote's
   frequency (433.92 MHz is common in the EU). Any tool that can decode
   HCS200's OOK/PWM framing works: a Flipper Zero's Sub-GHz app, `rtl_433`,
   or your own decoder against the raw IQ. You want the frame's two
   cleartext fields: the **28-bit serial number** and the **4-bit button
   code**, plus the 32-bit encrypted "hop" part for step 3.
2. **Find your manufacturer's KeeLoq key (MAN)**. The device key for a given
   serial isn't random: it's derived from the serial using a secret key
   shared by every remote of that product line ("Normal Learning", per the
   KeeLoq spec). That manufacturer key is not secret in practice for most
   consumer brands; the Flipper Zero project keeps a public, community
   maintained list of them (`keeloq_mfcodes`). If your brand isn't listed
   there, this method doesn't apply without further reverse engineering.
3. **Derive the device key**, with `KeeLoq_decrypt` keyed by MAN and
   `fix = serial & 0x0FFFFFFF`:
   ```
   k1 = KeeLoq_decrypt(fix | 0x20000000, MAN)
   k2 = KeeLoq_decrypt(fix | 0x60000000, MAN)
   device_key = (k2 << 32) | k1
   ```
4. **Validate it** before trusting it: decrypt one of your captured hop
   codes with the derived `device_key`. The top bits (a "discriminator")
   should come out the same constant value across every capture from that
   remote, and the low 16 bits (the rolling counter) should go up by 1
   between two consecutive presses of the same button. If that doesn't
   hold, double check the serial and the manufacturer key.
5. Type the serial and `device_key` into the settings page's "Remote
   identities" form.

This firmware only ever *encrypts* (see `lib/keeloq/keeloq.h`); it has no use
for `KeeLoq_decrypt` once your keys are set up, so steps 1-4 need a separate
KeeLoq implementation that supports decryption (most public ones do; this
repo doesn't include one).

## First boot

With nothing configured yet, the device starts its own WiFi access point
(shown on the OLED, if present: SSID and password), so you can reach its
settings page and finish setup from a phone or laptop, the same idea as a
Tasmota device's fallback AP. Once it joins your WiFi, the AP turns off and
the page is reachable at the device's IP instead.

The settings page (HTTP, login required) lets you set:
- WiFi network + MQTT broker
- Device hostname (defaults to a MAC-derived unique name, e.g.
  `esp-blind-A1B2C3`). This also doubles as the MQTT topic base, so renaming
  it moves the device's topics too
- Admin login password
- OTA update password (see below)
- Up to 8 remote "channels" (label, serial, device key, and a *group*, see
  below), each becoming a Home Assistant button via MQTT discovery
- Manual Open/Close/Stop test buttons, no MQTT required

### Channels and groups

A real remote usually has several buttons (e.g. "all blinds", "blind 1",
"blind 2"...), and, this is the part that isn't obvious until you sniff one,
**all of a remote's buttons share one rolling-code counter**, not one
counter each. So channels that belong to the same physical remote must share
a *group*; the firmware keeps one counter per group, not per channel. If you
have two separate physical remotes controlling different blinds, give their
channels different group numbers so their counters never interfere with each
other.

## MQTT

Every topic starts with the fixed prefix `esp-blind/`, then the device's own
hostname (`<hostname>`, set on the settings page) to tell instances apart,
then the usual cmnd/stat/tele split. One command set per channel `<n>` (0-7):

| Topic | Direction | Payload |
|---|---|---|
| `esp-blind/<hostname>/cmnd/open<n>` | subscribe | empty = full open, or seconds to auto-stop after |
| `esp-blind/<hostname>/cmnd/close<n>` | subscribe | empty = full close, or seconds to auto-stop after |
| `esp-blind/<hostname>/cmnd/pause<n>` | subscribe | ignored |
| `esp-blind/<hostname>/stat/RESULT` | publish | `{"info":"close2"}`, value is the same shape as the command that caused it |
| `esp-blind/<hostname>/tele/LWT` | publish, retained | `Online` / `Offline` |
| `esp-blind/<hostname>/tele/STATE` | publish, retained | `{"IPAddress":"..."}` |

Home Assistant MQTT discovery is published automatically for every
configured channel (`homeassistant/button/.../config`), so blinds show up as
button entities with no YAML to write.

## Resyncing

If a blind stops responding, usually because its real remote was used while
this device was off or out of range, the settings page has a per-group
**Resync** button. It sweeps a wide range of counters as single-shot frames,
the firmware equivalent of holding a remote's button down until the receiver
catches up, and saves the new counter position once done.

## Updating the firmware over WiFi

Once the device is mounted somewhere, there's no USB cable to flash new
firmware. It runs [ArduinoOTA](https://docs.espressif.com/projects/arduino-esp32/en/latest/ota_web_update.html),
password-protected with the "OTA update password" set on the settings page
(same catchy default as the other passwords, change it there).

There's a second PlatformIO environment for this, `lolin32-ota`:

```
pio run -e lolin32-ota -t upload
```

Its `upload_port` and `upload_flags` (`--auth=...`) in `platformio.ini` are
just placeholders, since your device's hostname and OTA password are secrets
of a sort (whoever has them can flash your board), so they don't belong in
the repo. Copy `platformio_override.ini.dist` to `platformio_override.ini`
(gitignored, PlatformIO merges it on top automatically) and fill in your
real values there instead.

## Repository layout

```
src/main.cpp        setup()/loop()
lib/radio/          CC1101 driving + bit-banged KeeLoq/HCS200 TX
lib/blind/          channel/group config, counters, high-level actions
lib/network/        WiFi, MQTT, settings web page
lib/display/        onboard OLED status screen
lib/keeloq/         the KeeLoq block cipher
```

## Building

Standard [PlatformIO](https://platformio.org/) project:

```
pio run             # build
pio run -t upload   # build + flash
```

## License

MIT, see [LICENSE](LICENSE). `lib/keeloq/keeloq.h` is a C port of a
WTFPL-licensed KeeLoq implementation; its header keeps the original
attribution.
