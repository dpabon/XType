# XType

## What is different in this fork

This fork of XType adds:

- **Keychron V1 Ultra 8K BLE pairing:** fixes for pairing and typing on the **Keychron V1 Ultra 8K** over its stock Bluetooth LE HID mode, including Secure Connections passkey pairing, Just Works fallback, robust security handling, Keychron report decoding, and UI diagnostics. See [Keychron V1 Ultra 8K pairing details](#keychron-v1-ultra-8k-pairing-details).
- **About screen and build stamp:** **Settings → About** shows the device profile, firmware version, build commit/time, chip, flash size, SD card usage, display controller, resolution, touch/frontlight/RTC/IMU presence, and MAC address; `xt version` reports the same firmware/build info over the USB serial console.
- **Nextcloud Notes sync:** on-demand two-way sync with a Nextcloud Notes category using an app password over HTTPS, including a Conflicts screen for notes changed on both sides. See [Nextcloud Notes](#nextcloud-notes).
- **Prebuilt X3 image:** [`dist/XType-x3.bin`](dist/XType-x3.bin), built from this fork with the Keychron pairing fixes, About screen, and Nextcloud Notes two-way sync with conflict resolution.

The rest of this README describes XType itself.

## About XType

A bare-bones, distraction-free writing firmware for the **Xteink X3**
(ESP32-C3, 792×528), **Xteink X4 v1 (USB-C)** (ESP32-C3, 800×480), **Xteink X4 v2
("Classic")** (ESP32-S3, 800×480 — Beta, not device tested), and **Xteink X4
Pro** (ESP32-S3, 800×480). Install it in your browser over USB alongside
[CrossPoint Reader](https://github.com/crosspoint-reader/crosspoint-reader), as
the sole firmware, or launch it on the X4 v1 (USB-C) through
[Launcher-X4](https://github.com/juicecultus/Launcher-X4).

- **[Web Flasher & Browser Emulator (USB in Chrome / Edge / Brave / Opera)](https://xtype.aboutrussell.com/)** — try the live Landscape WASM emulator or flash **XType Only** or **Dual Boot (XType + CrossPoint)** with SHA-256 & MD5 verification
- **[User Guide, Architecture & CrossPoint Dual-Boot Manual (PDF)](docs/XType-Guide.pdf)** — how to use XType (with Landscape screen captures), how it was built, and switching between XType and CrossPoint
- **[Privacy Policy](https://xtype.aboutrussell.com/privacy.html)** · **[Terms of Service](https://xtype.aboutrussell.com/terms.html)** · **[App Branding Logo (512×512 PNG)](docs/xtype-logo.png)**

Pair a Bluetooth LE keyboard and write. Bold, italic, underline, headings,
quotes, inline code, lists, and horizontal rules are a key command away — or
typed live in Markdown (`# `, `**bold**`, `*italic*`, `__underline__`, `> `,
`` `code` ``, `- `, `1. `, `---`) with one clean Rich Text view — the page
scrolls in half-pages, and notes back up to Google Drive or Nextcloud Notes
over your phone's hotspot, or go to and from a computer's browser over Wi-Fi
with no account at all.

## Keychron V1 Ultra 8K pairing details

This fork includes a prebuilt **Xteink X3** image, [`dist/XType-x3.bin`](dist/XType-x3.bin), with fixes for pairing and typing on the **Keychron V1 Ultra 8K** over its stock Bluetooth LE HID mode, plus the About screen and Nextcloud Notes sync described elsewhere in this README.

- **Secure Connections passkey pairing:** displays a random 6-digit passkey and accepts it when typed on the keyboard followed by Enter (matching a `DISPLAY_ONLY` host with a `KEYBOARD_ONLY` keyboard).
- **Just Works fallback:** if an attempt fails before any passkey action (for example, a page-turner remote that does not support MITM), the host retries with `mitm=false` so such remotes still pair.
- **Robust security handling:** waits for security asynchronously with a bounded timeout instead of blocking indefinitely inside NimBLE; tolerates already-encrypted links and repeated initiation; handles stale bonds (`PINKEY_MISSING`) with NimBLE's delete-and-retry path; reports exact failures as `Pairing failed (<code>)`.
- **Keychron report decoding:** parses Report Map keyboard array/bitmap layouts, carries modifiers across split NKRO reports, filters synthetic report IDs `0x10`/`0x11`/`0x12`, resolves the peer identity address, and truncates oversized Keychron GATT read answers to the 8-byte keyboard report prefix while preserving XType's 9-byte report cap.
- **UI diagnostics:** the pairing and keyboard-switch screens show the failure reason when a connection attempt fails.
- **Existing XType BLE behavior preserved:** report/answer/scan taps, liveness `requestInputReport()`, raw-button edge tracking, and the keyboard repeat guard are unchanged.

The prebuilt image is for **Xteink X3 only** (ESP32-C3, 792×528) and was built from this fork's current source with `pio run -e x3`. It reports **Settings → About → Firmware: `XType v2026.12.19-14-gf9ef4da`**. The Keychron V1 Ultra 8K pairing fixes were verified on an X3 with an earlier build; this image also includes the About screen, Nextcloud Notes two-way sync, and the Conflicts screen, which have not yet been tested on physical hardware. SHA-256:

```text
07a087508bfed116fafa3d09ab5720a054061a4b43792143b90892fb1f92794f
```

## Status

Running on an **Xteink X4 v1 (USB-C)** side by side with patched CrossPoint Reader
(`dist/XType.bin` in `ota_0`; `dist/CrossPoint-XType.bin` in `ota_1`); before
that it ran standalone and under Launcher-X4. Checked on the device over its USB
console, by reading back what the firmware drew and serial logs, and confirmed
on hardware by the owner: starting at power-on and after sleep, new note,
typing, word wrap, editing, the menus, font and orientation settings, renaming a
note, autosave and reopening after a reset, an SD-card write/verify self-test,
switching from XType's menu into CrossPoint, and switching back from
CrossPoint's home screen into XType. A Bluetooth keyboard has been paired and
typed on, Wi-Fi joined, the Google sign-in completed, and a sync run: both
notes on the test device then showed a sync time, and the clock it set survived
a restart.

That was with earlier builds. The current build has been flashed and verified
on both the X4 v1 (USB-C) and X4 Pro (see [Not yet verified](#not-yet-verified)
for the remaining untested edge cases).

**Xteink X3 (ESP32-C3, 792×528)** images (`dist/XType-x3.bin`)
are verified on physical X3 (`UC8253`) hardware: BQ27220 fuel gauge, GPIO13
SD rail gating, `PTIN` narrow partial-window typing at 16 MHz SPI and max PLL (`0x0F`, 11 frames, ~89 ms warm / ~153 ms every 16th full-panel `TypeHold`),
clean-refresh rail reset (`~2.1 s`), BLE keyboard typing, and full two-way
**Dual Boot (`XType + CrossPoint`)** using `partitions_dual.csv` (`XType-x3.bin`
in `ota_0`, `CrossPoint-XType.bin` in `ota_1`), switching cleanly from XType into
CrossPoint and back while keeping NVS Wi-Fi and BLE pairings intact.

**Xteink X4 v2 ("Classic") (ESP32-S3, 800×480 — Beta, not device tested)**
images (`dist/XType-x4c.bin` and `dist/CrossPoint-XType-x4c.bin`) are built from
FreeInk SDK's `XTEINK_X4_CLASSIC` board profile (buttons-only navigation with 2
side keys + 4 front bottom keys, no touch or frontlight, 1-bit SDMMC, CW2017
gauge, BM8563 RTC, 256 KB PSRAM undo history, and runtime panel-controller
detection for `SSD1677`, `UC8179`, and `UC8279`). **These images have not yet
been tested on physical X4 v2 ("Classic") hardware** and are labeled **Beta** on
the Web Flasher.

**Xteink X4 Pro (ESP32-S3)** images (`dist/XType-x4pro.bin` and
`dist/CrossPoint-XType-x4pro.bin`) are verified on physical X4 Pro hardware:
native SDMMC storage, CW2017 battery gauge, UC8179 quick partial-window
updates, GT911 touch menus, touch cursor placement and swipe
half-page scrolling, on-screen touch keyboard, capacitive Home short/long-press
navigation, BLE keyboard typing, Google Drive sync, Time zone picker, and
dual-booting with CrossPoint. See [Not yet verified](#not-yet-verified) for the
few edge cases not yet exercised.

## Install

### Web Flasher (easiest — Chrome, Edge, Brave or Opera)

Open **[https://xtype.aboutrussell.com/](https://xtype.aboutrussell.com/)**:

1. **Connect your device**: plug it in via USB (USB-C, or the magnetic pogo adapter on X4 v2 ("Classic"); hold power ~1 s if asleep), click **Connect via
   USB**, and verify the detected chip (`ESP32-C3` or `ESP32-S3`) and layout.
2. **Select the device you just connected**: **Xteink X3**, **Xteink X4 v1 (USB-C)**, **Xteink X4 v2 ("Classic")** *(Beta — not device tested)*, or **Xteink X4 Pro**. *(Before flashing
   an X3, X4 v2 ("Classic"), or X4 Pro for the first time, expand **More tools** and download
   a **16 MB flash backup** first.)*
3. **Select the firmware you want**: **Dual Boot: XType + CrossPoint** (recommended) or **XType Only**.
4. **Flash my device**: click the **Flash my … with …** button. The log under it opens and shows each step.

All firmware binaries are verified with SHA-256 before flashing and checked by
on-chip MD5 after writing; existing SD card files and NVS settings (Wi-Fi,
keyboard pairing, Google sign-in, and panel calibration) are preserved.

Prefer manual `esptool` USB flashing, Launcher-X4 SD installation, or offline
local-file flashing? See **[Direct download bin files](https://xtype.aboutrussell.com/#direct-downloads)**
on the flasher site for ready-to-flash `.bin` images (`XType-x3.bin`, `XType.bin`,
`XType-x4c.bin`, `XType-x4pro.bin`, patched CrossPoint dual-boot partners,
bootloaders, and partition tables) with per-file instructions and SHA-256 checksums.

### Updating an X3 with this fork's prebuilt `.bin` via the official Web Flasher

You can use the official Web Flasher with this repo's Keychron build as a **local XType firmware** override. The page still supplies the bootloader and partition table (and the official patched CrossPoint image when Dual Boot is selected).

1. Download [`dist/XType-x3.bin` from this repo](https://raw.githubusercontent.com/dpabon/XType/main/dist/XType-x3.bin) and optionally verify its SHA-256 against the value above.
2. Open **[https://xtype.aboutrussell.com/](https://xtype.aboutrussell.com/)** in desktop Chrome, Edge, Brave, or Opera.
3. Plug the Xteink X3 in over USB and wake it, then click **Connect via USB**. Before the first flash, expand **More tools** and save a **16 MB flash backup**.
4. Select **Xteink X3** and choose **Dual Boot: XType + CrossPoint** (recommended) or **XType Only**.
5. Expand **More tools → Use local firmware .bin files**, then under **Local XType .bin (slot ota_0 / factory)** select the downloaded `XType-x3.bin`.
6. For Dual Boot, leave **Local CrossPoint .bin** empty to use the official hosted patched CrossPoint image. Only choose a file there if you have your own patched `dist/CrossPoint-XType.bin`.
7. Click **Flash my X3 with …**. The flasher checks the image, writes the selected layout, and restarts the device. The SD card and existing NVS settings (Bluetooth pairings, Wi-Fi, Google sign-in) are preserved.

Use the app-only `XType-x3.bin` image above; do not upload `.pio/build/x3/firmware.factory.bin` or another combined flash image. This prebuilt file is for Xteink X3 only—do not flash it to an X4 model.

### From the command line (X3, X4 v1, X4 v2 & X4 Pro)

Build `dist/XType.bin` (X4 v1 (USB-C)), `dist/XType-x3.bin` (X3),
`dist/XType-x4c.bin` (X4 v2 ("Classic")), or `dist/XType-x4pro.bin` (X4 Pro)
first (see [Building](#building); apart from this fork's prebuilt
`dist/XType-x3.bin`, binaries are not kept on `main`). Then choose one of the
following (on X3 you can also update a legacy stock two-slot `ota_1` install via
`scripts/flash_app.sh --bin dist/XType-x3.bin --start-xtype`):

### Side by side with CrossPoint

```sh
crosspoint/build.sh --target all
scripts/flash_dual.sh --replace-firmware dist/CrossPoint-XType.bin               # X4 v1 (USB-C)
scripts/flash_dual.sh --x3 --replace-firmware dist/CrossPoint-XType.bin          # X3
scripts/flash_dual.sh --x4c --replace-firmware dist/CrossPoint-XType-x4c.bin     # X4 v2 ("Classic")
scripts/flash_dual.sh --x4pro --replace-firmware dist/CrossPoint-XType-x4pro.bin # X4 Pro
```

with the device awake and connected over USB. This puts XType and a patched build
of CrossPoint Reader (`crosspoint/switch-to-xtype.patch`) in separate app
slots (`partitions_dual.csv`):

- XType's menu gets **Switch to CrossPoint**; CrossPoint gets **Switch to
  XType** in all five UI themes (on the home menu in Classic, Lyra, Lyra 3
  Covers, and RoundedRaff, as an `XT` tab in Cover Grid's bottom bar, and at
  the bottom of CrossPoint's top-level Settings menu).
- Whichever firmware you chose last keeps starting across sleep and power-off.
- CrossPoint's in-app OTA and SD-card firmware updates are refused in this
  build so they cannot overwrite XType; rebuild with `crosspoint/build.sh`
  and re-flash to update CrossPoint.
- Both firmwares share the chip's `nvs` storage (including Bluetooth bond
  records, so a CrossPoint BLE page-turner and XType's keyboard share the
  paired-device list).
- To force the device back into XType over USB at any time, run
  `scripts/flash_app.sh --start-xtype` (pass `--bin dist/XType-x4c.bin` or
  `--bin dist/XType-x4pro.bin` for ESP32-S3 targets; blanks `otadata` at `0xE000`).

The SD card is not touched, and existing XType or CrossPoint settings in `nvs`
(keyboard pairing, Wi-Fi passwords, Google sign-in, CrossPoint settings) are
kept.

### As the only firmware

```sh
scripts/flash_standalone.sh --replace-launcher
```

with the X4 v1 (USB-C) (or pass `--x3`, `--x4c`, or `--x4pro` before
`--replace-launcher`) awake and connected over USB. This writes a bootloader, a
partition table with a single app, and XType; it replaces Launcher-X4 and
whatever was installed through it. The device then starts XType directly at
power-on and when it wakes. The SD card is not touched, and a keyboard
pairing, Wi-Fi passwords and Google sign-in made under Launcher are kept.

### Through Launcher-X4 (X4 v1 only)

1. Copy `dist/XType.bin` to the X4 v1 (USB-C)'s SD card (any folder).
2. Wake the X4 v1 and press **OK** on Launcher's start screen.
3. In Launcher: **SD**, select `XType.bin`, **Install**. Launcher writes it to
   its app slot and starts it.

Launcher-X4 has a single app slot, so XType and CrossPoint take turns in it:
keep both `.bin` files on the card, and install whichever you want to use from
Launcher's SD menu. Notes, settings and the keyboard pairing survive the swap
(notes and settings are on the SD card under `/XType`; pairing, Wi-Fi passwords
and the Google sign-in are in the chip's settings storage, which Launcher's
installer does not touch: it writes only the app slot).

Under Launcher, every power-on and wake shows Launcher's start screen for
about five seconds before XType starts. Pressing **OK** during it opens
Launcher instead; restarting from Launcher's settings should start XType again
(not tried). XType's menu then has an **Exit to Launcher** item.

## Using it

On first start the menu opens. Pair a keyboard first (**Keyboard >
Pair a new keyboard**, with the keyboard in pairing mode); after that it
reconnects by itself. The device buttons work in every menu, so no keyboard is
needed to get that far.

In every orientation on the X3, X4 v1 (USB-C), and X4 v2 ("Classic"), each screen draws icon boxes (`↩` Back, `✓` OK, `▲` Up, `▼` Down) directly along the edge closest to the four front buttons, and both the front and side rocker buttons follow the active screen orientation automatically. The touch-enabled X4 Pro shows the same plain lists without the button boxes: tap a row to choose it, tap the square Back button beside the title to go back, and tap the square `<` / `>` buttons to turn the page of a long list. An on-screen touch keyboard with letters (`Shift` / `Caps`), numbers (`123`), and full special characters (`#+=`) is available inside every note and text prompt; the keyboard button in the top bar opens and closes it, in all four orientations.

Menus can also be worked from the keyboard: Up and Down move, Enter or the Right arrow opens an item or steps a setting to its next value, and Esc or the Left arrow goes back. On inner screens, Up from the first row (or Down from the last) reaches the Back arrow/button, and Enter goes back. In a list that runs to several pages the Back arrow is on the first page only, which is where Up from the first row finds it.

The home screen is a list: New note, the three most recent notes (each in an outline with a folded corner), All notes, then Settings, Keyboard, Wi-Fi, Sync / Save and, on the X4 Pro, Backlight.

**Keyboard** and **Wi-Fi** share one layout: the keyboard or network in use heads the list with a checkmark (`Connected` / `Active`), and nothing sits in the upper-right corner of these pages or of **Sync / Save**. On **Sync / Save**, **Sync now** renders as a rounded card with the mark of the chosen service (Google Drive's logo or a cloud for Nextcloud Notes), the last-sync line, and a third `Wi-Fi:` row for the network that will be used to sync (highlighted with CrossPoint's 25% stipple fill when selected). Below it are three more cards in the same style: **Sync settings** (the selected service, the Conflicts row when notes need attention, and the rows to disconnect either account), **Share by hotspot**, and **Share over Wi-Fi**. Completing a sync cleanly refreshes both the QR sign-in (Google only) and result screens and lands focus on the Back arrow.

An earlier, rounded look for the X4 Pro (round buttons with drop shadows, note cards) is kept in the source as the "Bubble UI": the git tag `bubble-ui` is a snapshot of it, and one line in `App::begin()` (`ui::setPlainUi(...)`) switches it back on.

| Menu item | What it does |
| --- | --- |
| New note | Asks for a name (leave it empty for "Untitled N"), then opens the note |
| *(three notes, with a note icon)* | The most recently opened notes. Under each name: its word count, when it was last saved, and when it was last synced, as `11/28/26 9:02 PM` (or "not synced"). The text takes a further line when it does not fit on one |
| All notes | Lists every note in `/XType/notes` |
| Settings | Font (Serif or Sans), Font size (XS to XXL), Orientation (defaults to **Landscape**), **Time zone** (23 global zones saved to `/XType/config.json`), **Keyboard layout** (US English, or one of 29 others for keyboards of other countries; see [Keyboard layouts](#keyboard-layouts)), **Typing refresh** on the X4 Pro (**Two-step** — what is typed shows sooner, lighter, then darkens — or **One-step**, a single, longer refresh, as before), and **About** (read-only device, hardware, SD card and firmware/build information) |
| Keyboard | The connected keyboard at the top of the list with a checkmark (a line above the list says "Searching..." or that none is paired when none is connected), **Switch to** saved keyboards (each with a two-arrows mark), **Pair a new keyboard** and **Keyboard layout** (the same list as in Settings), each in a rectangle of its own, and **Forget** rows (each with a bin mark) |
| Wi-Fi | The network in use at the top of the list with a checkmark, **Switch to** saved networks (two-arrows mark), **Find a network** in a rectangle (up to four remembered for syncing), and **Forget** rows (bin mark) |
| Sync / Save | Rounded **Sync now** card for the chosen service, with its mark, last-sync line and a 3rd `Wi-Fi:` active network row (with 3× clock handshake retries), then a matching **Sync settings** card (choose Google Drive or Nextcloud Notes; open Conflicts when notes need attention; disconnect either account without removing its existing files). If no saved network is in range, offers **Wi-Fi settings**, **Try again** or **Cancel**. Two more cards of the same kind: **Share by hotspot** (the device's own Wi-Fi network) and **Share over Wi-Fi** (a network it joins), each putting the notes, the card's books and the Nextcloud setup form in a computer's browser; see [Sharing files over Wi-Fi](#sharing-files-over-wi-fi) |
| Backlight (X4 Pro) | On/off, brightness and warmth. By keyboard: Up/Down choose a row, Left/Right change it, and **Done** closes the panel |
| Exit to Launcher | Only when installed through Launcher: saves and returns to it |
| Switch to CrossPoint | Only when installed side by side with CrossPoint: saves, disconnects Bluetooth, and restarts into CrossPoint |

The fonts are Literata (serif) and Atkinson Hyperlegible (sans). The text of a
note is set a little lighter than the fonts' regular weight (about 7% less
ink); menus, bars and dialogs use the full regular weight, and bold is
unchanged. Orientation defaults to Landscape (`800×480`) and cycles portrait,
landscape and their flipped versions.

### Power button

- **Quick press**, on any screen: redraws the screen with a clean-up refresh,
  clearing ghosting (`Cmd/Ctrl+R` triggers the same clean refresh from any
  screen).
- **Hold** (about 0.7 s): saves and goes to sleep, showing the XType mark.
- **Asleep, hold** (a little under a second): wakes. A short press, or a knock
  in a bag, does nothing: the device goes straight back to sleep with the
  screen untouched. The power button stays disarmed until you let go of it
  completely, so holding past wake will not trigger sleep again right away.
  (When XType runs under Launcher, Launcher wakes first and a short press is
  enough.)

### In a note

| Key | Action |
| --- | --- |
| Esc, or the Back button | X3 / X4 v1 / X4 v2 ("Classic"): Menu · X4 Pro: short press bottom Home opens/closes Note settings, long press goes straight to Home menu |
| Cmd/Ctrl+B / I / U, Cmd/Ctrl+Shift+1 / 2 / 3 / 7 / 8 | Formatting (see [Formatting](#formatting)) |
| Shift + arrows, Home, End, Page Up/Down | Highlight text |
| Cmd/Ctrl+A | Highlight the whole note |
| Cmd/Ctrl+C / Cmd/Ctrl+X / Cmd/Ctrl+V | Copy / cut / paste (formatting included) |
| Cmd/Ctrl+Z / Cmd/Ctrl+Shift+Z | Undo / redo (see below) |
| Cmd/Ctrl+F | Toggle full-screen mode (hide or show the top bar; the text moves up into its room). A touch on the screen, or leaving and re-entering the note, also brings it back |
| Cmd/Ctrl+H | Hide or show the text cursor (caret). While hidden, arrow/navigation keys or tapping temporarily reveal it until you resume typing |
| Cmd/Ctrl+M or the OK button | Note settings (see below) |
| Tap / swipe note (X4 Pro) | Tap to move the cursor, double-tap to highlight a word, triple-tap a paragraph, press and hold then drag to highlight a stretch; swipe up/down or left/right to scroll half a page |
| Cmd/Ctrl+S | Save now (saving is otherwise automatic) |
| Cmd/Ctrl+= / Cmd/Ctrl+- | Larger / smaller text |
| Cmd/Ctrl+L / Cmd/Ctrl+R | Redraw the screen cleanly, clearing ghosting (`Cmd/Ctrl+R` works on every screen like a quick Power press) |
| Cmd/Ctrl+O | Rotate orientation 90° (Portrait → Landscape → flipped) and save |
| Arrows, Home, End, Page Up/Down | Move |
| Cmd/Ctrl+Left/Right, Cmd/Ctrl+Backspace | Move / delete by word (Alt works too) |
| Cmd/Ctrl+Home / Cmd/Ctrl+End | Start / end of the note |
| Cmd/Ctrl+Shift+Down | Jump to the end of the note (nothing is highlighted), for keyboards with no End key |
| Side and Left/Right buttons | Half a page up / down |

`Cmd` and `Ctrl` work identically for every keyboard shortcut across multi-OS BLE keyboards (including keyboards whose physical `⌘ / Alt` key emits HID `Alt` or modifier usages in key slots).

A keyboard only says when a key goes down and when it comes up; the repeats in
between are generated by XType. Printable keys (`Char`, `Enter`, `Tab`) never
auto-repeat — so fast double letters like "Mississippi" work normally while a
dropped "key up" packet can never print runaway text. Only `Backspace`,
`Delete`, and navigation keys repeat (at most one queued repeat per tick, capped
at 5 s, and cleared on any report change, touch, or button press). While a
repeatable key is held, XType also polls the keyboard every 150 ms via GATT and
stops repeating if no answer arrives within 450 ms.

Some keyboards report a key that is not pressed when a modifier and an arrow
key go down together (one test keyboard sends L with Ctrl+Left and Page Up with
Ctrl+Right). When, with a modifier held, a single report brings an arrow key
and other new keys with it, XType takes only the arrow. A key already held
before the arrow arrived still counts.

Moving by a word (Ctrl+Left/Right) passes over a note's hidden formatting, so
it stops once at each word whether or not the text is bold, italic or
underlined.

Undo takes back typing a word at a time, a run of Backspace or Delete in one
step, and a formatting change, paste or cut in one step each; a new edit after
an undo discards what could have been redone. The history lasts while the note
stays open (it is cleared when the note is opened, and on returning from the
menu) and is limited in size: about 256 KB on the X4 Pro and X4 v2 ("Classic") (PSRAM) and 12 KB on the X3 and X4 v1 (USB-C),
oldest steps dropped first. An edit larger than the limit clears it.

The bar at the top of a note shows the note's name, the page, and on button
models the battery level. On the X4 Pro it also has the on-screen keyboard
button, `<` and `>` to turn half a page (`<` is left out on page 1, where
there is nothing to go back to), and, when no Bluetooth keyboard is
connected, a **Keyboard not connected** button that opens the Keyboard screen
for pairing.

The text moves half a page at a time. When typing runs off the bottom of the
screen, the lower half of the page moves to the top and you carry on in the
middle, so the last half page stays in view; the bar then reads `Page 1-1/2`,
then `Page 2`, `Page 2-1/2`, and so on. Moving up off the top does the same in
the other direction, and Page Up / Page Down and the page buttons move half a
page too.

### Keyboard layouts

A keyboard only tells XType which key is down, by its place on the board. What
that key types is decided by **Settings > Keyboard layout** (also under
**Keyboard**). It starts as **US English**. For a keyboard bought in another
country, choose the layout printed on its keys:

Belgian, Canadian French, Croatian / Slovenian, Czech, Czech (QWERTY), Danish,
Dutch, Finnish, French, German, Hungarian, Icelandic, Italian, Norwegian,
Polish, Portuguese, Portuguese (Brazil), Romanian, Romanian (Programmers),
Slovak, Spanish, Spanish (Latin America), Swedish, Swiss French, Swiss German,
Turkish, UK English, US Dvorak and US International.

Every layout but US English is marked **Beta** in the list: they are the
layouts Windows ships, taken from the Unicode CLDR project's record of them
(`tools/keyboards`), and are checked by the host tests and in the browser
emulator, but none has been tried on a keyboard of its own yet. A keyboard with
Mac legends may differ from them in where a few signs sit.

- **Letters and signs** are where the layout puts them: A and Q, Z and W
  change places on a French keyboard (AZERTY), Y and Z on a German one
  (QWERTZ); ñ, ç, ä, ö, ü, ß, å, ø, ă, ș, ț, ł, ő and the like have keys of
  their own.
- **AltGr** (the Alt key on the right; Ctrl and Alt together do the same) gives
  the third sign on a key: `@`, `€`, `{`, `[`, `|`, `\`. On US English and US
  Dvorak the right Alt key stays an Alt key.
- **Dead keys**: an accent key (`´`, `` ` ``, `^`, `¨`, `~`) types nothing by
  itself and puts its accent on the letter typed next: `^` then `e` gives `ê`.
  Followed by a space it types the accent alone; followed by a letter that
  takes no such accent it types both (`^t`); Backspace takes the accent back.
- **Caps Lock** does what it does on that country's keyboards: capitals only on
  most, the digits as well on a French or German one.
- **Shortcuts** go by what is printed on the key: Ctrl+Z is the key marked Z,
  Ctrl+A the key marked A. The digit keys count as their digits in a shortcut
  whether or not the digits need Shift, and Ctrl with `+` makes the text larger.
- **The extra key** of European (ISO) keyboards beside the left Shift, and the
  extra key of Brazilian ones, type what the layout gives them.

The name of a note keeps to plain letters, so an accented letter typed in a
name is written without its accent (`é` as `e`, `ß` as `ss`); a Wi-Fi password
takes plain characters only. The X4 Pro's on-screen keyboard is not changed by
the layout. Slovak `ĺ` cannot be typed yet (one of the typefaces lacks it). The
sans-serif typeface has no Turkish dotted capital `İ` of its own, so
`tools/fontgen.py` makes one from that typeface's `I` and the dot of its `i`.
The Turkish lira sign `₺` cannot be typed yet (two of the typefaces lack it).

The tables are generated by `tools/layoutgen.py` into
`lib/xcore/src/KeyLayoutData.cpp`; adding a layout is one line there and its
file from CLDR.

### Formatting

Formatting can be triggered either with **key commands** (`Cmd` or `Ctrl`) or by
**typing Markdown live** — both convert directly into Rich Text so the page always
reads cleanly as it will look (no second preview pane):

| Format | Key command (Cmd or Ctrl) | Live Markdown trigger |
| --- | --- | --- |
| **Bold** | `Cmd/Ctrl + B` | `**bold text**` |
| *Italic* | `Cmd/Ctrl + I` | `*italicized text*` or `_italic_` |
| ***Bold + Italic*** | `Cmd/Ctrl + B` + `I` | `***both***` |
| Underline | `Cmd/Ctrl + U` | `__underline__` or `<u>underline</u>` |
| Heading 1 / 2 / 3 | `Cmd/Ctrl + Shift + 1` / `2` / `3` | `# ` / `## ` / `### ` at start of line |
| Blockquote | — | `> ` at start of line (renders indented with a 3 px left bar) |
| Ordered list | `Cmd/Ctrl + Shift + 7` | `1. ` or `1) ` (up to 9 digits) at start of line |
| Bullet list | `Cmd/Ctrl + Shift + 8` | `- `, `* `, or `+ ` at start of line |
| Inline `code` | — | `` `code` `` (JetBrains Mono + subtle stipple pill) |
| Horizontal rule | — | `---` on a blank line (full-width 2 px divider + new line below) |
| Current date / time | — | `@today` (`MMM DD, YYYY`) · `@time` (`HH:MM AM/PM`, using Settings Time zone when clock is set) |

- **With text highlighted** (Shift + arrows, Home, End, Page Up/Down, or
  Cmd/Ctrl+A for the whole note), bold, italic and underline apply to the
  highlighted text; pressing the same keys again removes the format.
- **With nothing highlighted**, style keys apply to what you type next: press
  Cmd/Ctrl+B, type a word, press Cmd/Ctrl+B again. On all devices (X3, X4 v1,
  X4 v2 ("Classic"), and X4 Pro), the top bar shows `B`, `I`, and `U` badges
  while they are on (unless hidden in full-screen mode via Cmd/Ctrl+F).
- **Live Markdown**: `# `, `## `, `### `, `> `, `- `, `* `, `+ `, and `1. ` / `1) `
  convert on `Space`; `---` converts immediately on the third hyphen; inline spans
  convert when you type the closing delimiter (with `Cmd/Ctrl+Z` restoring the raw
  characters). Non-matching, escaped, or mid-line punctuation (`2 * 3 * 4`,
  `foo_bar_baz`, `\*literal\*`, `hello ---`) stays literal text, and `*` / `_` /
  `<u>` inside `` `backticks` `` stay literal. `@today` and `@time` expand on the
  final letter (case-insensitive) to `"Dec 05, 2026"` / `"09:11 PM"` in the
  configured **Time zone** once the clock is set (staying literal inside
  backticks, email addresses, or when escaped/unset).
- **Headings, blockquotes, lists & rules**: headings/lists toggle back to plain
  text with the same key command; `Enter` inside a blockquote or list continues
  the block (and `Enter` on an empty item exits to a plain paragraph);
  `Backspace` at the start of any formatted block returns it to plain text.

While text is highlighted, a bar along the bottom helps: on the X3, X4 v1 (USB-C),
and X4 v2 ("Classic") it lists the key commands; on the X4 Pro it has buttons
to tap for **B**, *I*, U, H1, H2, H3, Copy, Cut and Delete (Paste once
something has been copied). The text area ends above the bar, so it never
covers the line you are on.

Notes are saved as Rich Text (`.rtf`) files in `/XType/notes`, a standard format that
Word, Pages, Google Docs and TextEdit can open (preserving headings, bold, italic,
underline, inline `Courier New` code, left-bordered blockquotes, and horizontal
rules). Notes written with earlier versions of XType (Markdown `.md` files) are
converted once, the first time this version starts: each is rewritten as `.rtf`,
read back to check it, and only then is the old file removed.

### Note settings and times

In a note, press the OK button or `Cmd/Ctrl+M` or on X4 Pro short-press the
bottom capacitive Home button (short-pressing again returns to the note;
long-pressing exits straight to the Home menu). The screen shows the note's
name and a table of **Last saved** and **Last synced** (each with its word
count and time), then **Save / Sync** (starts a sync with the chosen service,
Google Drive or Nextcloud Notes, directly from the open note, with up to 3
handshake retries), **Rename** (the next sync renames the cloud copy instead of
uploading a second one), **Delete note** (removes the note from the device
while keeping any copy already synced to Google Drive or Nextcloud),
**Backlight** on the X4 Pro, and **Go home**.

The X3 and X4 v1 (USB-C) have no battery-backed clock (X4 Pro and X4 v2
("Classic") include a BM8563 RTC). XType sets its clock from the network at
each sync and carries it across sleep and restarts with the chip's low-power
timer, which is not precise: expect it to drift, probably by minutes a day
(not measured). If the clock has never been set, or power was lost since, times
show as "Time not known" until the next sync and the main menu leaves them out.
Times default to UTC unless configured under **Settings → Time zone** (23 global
zones saved to `/XType/config.json`) or via `xt tz <posix-tz>` over USB.

### Screen speed

The X3's, X4 v1's, X4 v2 ("Classic")'s, and X4 Pro's panels sit behind a controller chip, and every change to
the screen is one update that has to finish before the next can start. XType
splits non-flashing updates into two paths so typing stays fast while full page
changes stay crisp:

- **Typing, cursor movement, highlighting, and moving within a menu**: uses
  XType's short custom waveform over only the region that changed. On the X4 Pro
  (UC8179) what changes is driven for 12 frames at the panel's fastest frame
  rate: by default in two steps, the first on the screen in about 55 ms (see
  below), or in one refresh of about 97 ms (measured). On the X4 v1 (USB-C) (SSD1677), the
  typing waveform runs 4 frames at 50 Hz (~86 ms measured) with zero white-hold
  blink per keystroke, alternating with a trailing 200 Hz `TypeHold` every 8th
  update (`~89 ms`) to keep menus and sustained typing crisp. On the X3
  (UC8253, 792×528), changed columns and rows are sent via `PTIN` narrow partial
  window at 16 MHz SPI and driven inside `PTIN` at max PLL (`0x0F`, 11 frames,
  `~89 ms` warm measured) alongside a `RISING`-edge `BUSY` interrupt wait,
  byte-blitted `Canvas::drawGlyph()` fast paths, 32-bit word-wise `rehash()`,
  and instant FreeRTOS input task notifications. On X4 v2 ("Classic") (Beta),
  `SSD1677` and `UC8179` panel batches use these same fast quick waveforms,
  while `UC8279` batches safely use FreeInk SDK partial refreshes until tuned
  on physical hardware.
- **Page flips** (the text moving on by half a page or a page in a note,
  another page of a long list or menu, a change of type size): the whole screen
  is redrawn with each panel's built-in factory partial waveform
  (`FAST_REFRESH`, the same method CrossPoint uses), with no black-and-white
  flash and with power rails kept up between updates (`0xFC`/`0x3C` on
  X4 v1 (USB-C) so internal temperature reloads cleanly, ~499 ms warm; ~660 ms warm on
  X4 Pro).
- **When you pause** after a quick update (about 0.6 s), a short settle pass
  darkens the new text. It does not flash the screen. The pause is long enough
  that the pass does not start between two words and hold up the next key.
- **Small changes far apart** (the cursor leaving one line for another) are
  sent on the X4 Pro as separate small windows rather than one large one.
- **A clean refresh**, the one that flashes the whole screen black and white
  and removes all ghosting (about 2 s on the X4 Pro), happens when you arrive
  on a new screen: a note opened or created, a menu or submenu opened, a
  message, going back Home, a rotation, the sleep and hand-over screens, the
  first screen after start-up. It also happens when you ask for it (a quick
  press of the power button, `Cmd/Ctrl+R` on any screen, or `Cmd/Ctrl+L` in a
  note). It is never slipped in on a count of updates: typing and moving along
  a menu do not flash.
- **On the X4 Pro (`UC8179`)** the panel's rails are never powered up within
  300 ms of being powered down, and they stay up after a clean refresh. Powered
  up within a few milliseconds of a power-down, the controller reports its
  usual timings but does not drive the panel, which is what keys typed during
  a refresh used to run into.
- **On the X4 Pro, a quick update goes out as short scans** (covered by host
  tests, its refreshes timed on an X4 Pro and used there for a short session,
  not yet for long writing). After [InkBoy](https://github.com/kuslota/InkBoy), every pixel that
  changes is given a budget of drive frames (the same 12), kept per pixel in
  software, and the panel is refreshed in short scans that drive only the
  pixels with budget left. The first scan is 4 frames and runs at once; the
  scan that finishes the job runs while XType waits for the next key, and a key
  typed before then joins it instead of waiting. The two refreshes take 47.5 ms
  and 68.6 ms (measured), so a keystroke should be on the screen, lightly, in
  about 55 ms instead of 97, and fully driven at about 125 ms instead of 97
  (typing itself has not been timed). A pixel turned back before it arrived (the caret
  moving on) is driven back only as far as it had come. **Settings → Typing
  refresh** chooses between this (**Two-step**) and single refreshes
  (**One-step**), and the choice is kept; `xt pipe 0|1` on the USB console
  does the same for the session. Per update the panel spends 13 to 18% longer
  refreshing in two steps than in one (measured); what that costs the battery
  has not been measured. No other device has the scans. See
  [docs/scan-pipeline.md](docs/scan-pipeline.md).

Button presses and keys made while the screen is updating are queued, so you
can type ahead of the display.

On X3 (`UC8253`), every 16th update resets `PTL` to the full panel inside `PTIN`
to give unchanged pixels a 5-frame hold (`~153 ms` warm); on X4 v1 (`SSD1677`), every 8th update runs a 10 ms
trailing hold at 200 Hz so normal typing has no background blink. Paired-keyboard
reconnect status stays steadily on `"Searching..."` so idle menus never redraw.

Some ghosting does build up between clean refreshes; that is the price of the
speed. Panel rails drop **1.5 s** after the last update, and on X4 v1 (USB-C) (`SSD1677`)
the controller enters **Deep Sleep Mode 2** (`0x10 = 0x03`) after **2.5 s**
idle so bright lighting never greys or speckles a static note or menu (waking on
the next keystroke in ~296 ms or page transition in ~378 ms). On X3 (`UC8253`),
idle settle runs inside `PTIN` at 600 ms and `POF` at max PLL (`~21 ms`) + full-window reset
drop the rails after 1.5 s (`~127 ms` PON / `~2.1 s` clean on the next wake). On X4 Pro, the first keystroke after a rail drop takes
about 125 ms longer while rails power up again.

### Saving

A note is written to the SD card 2.5 seconds after you stop typing, at least
every 20 seconds while you keep typing, and whenever you leave the note, sleep,
sync or exit. Each save writes a temporary file and then swaps it in, so a
power cut leaves either the previous version or the new one. If a save fails,
a message says so, the status bar shows **NOT SAVED**, XType keeps retrying,
and it will not sleep, switch notes or exit over the unsaved text without
telling you.

The device sleeps after 10 minutes without input. On waking, XType reopens the
note at the cursor.

### Nextcloud Notes

XType can sync notes both ways with one category (default `XType`) in a
Nextcloud account with the Notes app installed, using a Nextcloud **app
password** over HTTPS. New and changed notes upload from XType, and new and
changed notes in Nextcloud download to XType. Uploads carry the last-seen ETag
(`If-Match`), so a note changed on both sides is never overwritten silently.

A note changed on both sides, or deleted on one side and edited on the other,
is left untouched and listed under **Sync / Save → Sync settings → Conflicts**.
There each note can take the XType version, take the Nextcloud version, or keep
both. Existing Rich Text notes stay `.rtf` by importing the downloaded Markdown;
Markdown notes stay `.md`; notes that exist only in Nextcloud are saved as
`.md`. Renames and deletions sync both ways, unless the other side also changed
the note, in which case it becomes a conflict.

The connection is strictly manual and used only for a sync or a conflict
resolution: **Sync now**, a note's **Save / Sync**, or a resolution in
**Conflicts** saves the note, joins Wi-Fi, transfers changes, and turns Wi-Fi
off again when it finishes, fails or is cancelled. Saving settings never
contact Nextcloud, and no timer or background task starts a sync.

Enter the server address, user name, app password and category on the browser
page while **Share by hotspot** or **Share over Wi-Fi** is showing: open the
**Nextcloud** tab, fill in the form and press **Save**. The app password is
kept in the device's internal NVS storage and is never sent back to the page.
If Google Drive is also set up, **Sync / Save → Sync settings** chooses which
service **Sync now** uses and can forget either account.

See [docs/nextcloud-setup.md](docs/nextcloud-setup.md) for creating the app
password, the exact steps and troubleshooting. A standard Nextcloud app password
still has full access to its own account; to limit what it can reach, see
[Limit access with a dedicated user](docs/nextcloud-setup.md#limit-access-with-a-dedicated-user).

### Sharing files over Wi-Fi

The notes can also be taken off the device (and put on it) from any browser
without a cloud account. **Sync / Save** has a card for each of two ways:

- **Share by hotspot**: the device becomes a Wi-Fi network of its own
  (`XType-` and four characters that tell one device from another). Join it
  from the computer with the password on the screen (a phone's camera joins
  from the QR code), then open `http://192.168.4.1`. Nothing else is needed: no
  router, no internet.
- **Share over Wi-Fi**: the device joins the first of its saved networks in
  range, and the screen shows the address to open from a computer or phone on
  the same network (and a QR code of it): `http://xtype.local`, or the numbers.

Either way the browser gets one plain page, served by the device, in the look
of its own screens:

- **Notes**: the notes as Rich Text (`.rtf`) files, to download, rename,
  delete, or add to. An uploaded `.rtf` is a note as it is (one of the same
  name is replaced); `.md` and `.txt` files are turned into notes when sharing
  stops, and are refused if a note of that name exists. A note's name keeps
  only what the device can show and type. Renaming or deleting a note here
  does what doing so on the device does: the menus and the Drive sync records
  follow.
- **Books and files**: the rest of the card, folder by folder (the books and
  folders CrossPoint reads): download, upload into the folder in view, rename,
  move to another folder, delete a file or an empty folder, make a folder.
- **Nextcloud**: the server address, user name, app password and category for
  Nextcloud Notes sync, and a button to forget the saved app password.
  Saving this form only writes to the device; it never contacts Nextcloud or
  uploads a note. See [Nextcloud Notes](#nextcloud-notes).

Pressing a note's name opens it on the page, to read and to edit: type, paste
(text only), and format with the row of buttons (bold, italic, underline,
code, three headings, plain paragraph, bullets, numbers, quote, rule), which
are what a note on the device can hold. The **Aa** button at the end of the
row shows the note in serif or sans-serif, as the device's Font setting does;
it changes how the page looks, not the note, and the browser remembers it.
**Save** (or `Cmd/Ctrl+S`) writes it to
the card as the device writes any note; the device reads and writes the Rich
Text file itself, so the page never handles RTF. A note longer than the device
can open is refused, and the note on the card stays as it was. Leaving with
unsaved changes asks first, and if a save fails (sharing was stopped, say) the
text stays on the page. Typing in the page keeps sharing from timing out. The
note you had open on the device is reopened from the card when sharing stops,
so edits made in the browser are there.

Uploading and making a folder are two small buttons at the top of the list;
each file has its own (download, a pencil to rename, a folder to move, a bin to
delete), drawings rather than words, named when the pointer rests on them. To
move something, press its folder button, open the folder it should go to, and
press **Move here**.

Never offered, whatever address is asked for: XType's own files (settings, the
Google client secret in `config.json`, the sync records), CrossPoint's
`.crosspoint` folder (its saved Wi-Fi passwords), dot-files, and the litter
computers leave on a card. A file arrives under a temporary name and takes its
own only when complete.

Sharing lasts as long as its screen shows: any button (a tap, on the X4 Pro)
stops it, and so does ten minutes without a request, to save the battery. The
keyboard is disconnected meanwhile and reconnects afterwards. Nothing asks the
browser who it is: the hotspot is protected by its Wi-Fi password (made up once
per device and kept), and on a shared network anyone on that network can open
the page while the screen shows, so share over the hotspot when the network is
not yours. Pages are plain HTTP.

On an X4 Pro over a home network, a 2 MB file went up at about 150 KB/s and
came down at about 330 KB/s (measured); a book of a few megabytes takes well
under a minute. While a file is on its way the device attends to nothing else,
so a button press stops sharing once that file is through.

## Limits

- **Keyboards**: Bluetooth LE only (the ESP32-C3 has no Bluetooth Classic
  radio), standard 6-key reports. US English is the layout tested on a real
  keyboard; the 29 others are Beta (see [Keyboard layouts](#keyboard-layouts)).
- **Note size**: a note is held in memory while open, up to 48 KB (roughly
  8,000 words). That is what still fits once Wi-Fi has been used, which keeps
  about 22 KB of memory for good.
- **Characters**: the typefaces carry the Latin letters of Western, Central
  and Eastern European languages (Latin-1, Latin Extended-A, and the Romanian
  ș and ț) and typographic punctuation; a keyboard layout types those. Other
  scripts show as boxes (and are preserved in the file).
- **Sync** runs only when started by hand. Google Drive is one-way, device to
  Drive. Nextcloud Notes is two-way inside one category; conflicting notes are
  stopped for resolution on the device rather than merged. Nextcloud notes are
  Markdown and at most 48 KB; larger downloaded notes are reported and left
  alone.
- **Files**: notes are Rich Text (`.rtf`). In other apps a list item appears
  as its bullet or number, a tab, and the text, rather than as that app's own
  list. Fonts and sizes other than XType's headings, colours, tables and
  pictures in a `.rtf` file put on the card by hand are not kept.
- **Clock**: set only by a sync, approximate between syncs (see
  [Note settings and times](#note-settings-and-times)).

## Not yet verified

- **Xteink X4 v2 ("Classic") (`x4c`) is Beta and not yet device tested:** Built
  from FreeInk SDK's hardware-mapped `XTEINK_X4_CLASSIC` profile (`[env:x4c]` and
  `crosspoint/build.sh --target x4c`), verified to compile cleanly into
  `dist/XType-x4c.bin` and `dist/CrossPoint-XType-x4c.bin`, and simulated via
  WASM; physical button mapping/hint order, panel orientation on
  `SSD1677`/`UC8179`/`UC8279` production batches, charge status, and power/wake
  behavior await confirmation on a physical X4 v2 ("Classic") unit.
- **Version v2026.12.12.3 on the X3, X4 v2 ("Classic") and X4 Pro.** The
  images of this version (keyboard layouts, and typefaces grown by the letters
  of Central and Eastern European languages, which makes each image about
  0.9 MB larger, to 4.3 MB of the 6.25 MB slot) were built for all four
  devices, pass the host tests, and run in the browser emulator. Only the
  X4 v1 (USB-C) has been flashed with it (from the web flasher) and used.
- **Keyboard layouts other than US English.** Each is checked against what
  its keys should type by the host tests (`testKeyLayouts`), and French,
  German and Romanian were typed in the browser emulator. On an X4 v1 (USB-C),
  German and French key reports sent over the console (`xt hid`) typed what
  they should (Y and Z changed over, AltGr+Q for `@`, a dead `^`). No layout
  has been used with a physical keyboard of its own.
- Keyboards that ask for a passkey when pairing (one keyboard has been paired,
  used for typing, and reconnected by itself after restarts).
- The guard on auto-repeat doing its job in a real stall. The test keyboard
  answers the question it relies on in about 45 ms, and the decoder's part is
  covered by host tests, but a stalled link could not be produced on demand.
- Renaming a note that is already on Drive (the next sync should rename the
  Drive file), and a second sync after editing a note. One sync has completed
  on the device; the files it put on Drive were not inspected by the author.
- How far the clock drifts between syncs.
- Holding the physical power button to sleep, and holding the physical OK
  button for note settings (both were triggered over the USB console only).
- Waking by a long press. Nothing but the button can wake the device, so this
  could not be run from the console at all. In case the button should read
  wrongly, the fourth press in a row wakes the device however short it is.
- Installing through Launcher's SD menu (development used USB; the result is the
  same image in the same slot).
- Sleep/wake in each dual-boot firmware keeping that firmware selected, and
  CrossPoint's refusal of in-app OTA/SD firmware updates while XType is in
  and X4 Pro (both XType -> CrossPoint and CrossPoint -> XType switching have been
  verified on both X4 v1 (USB-C) and X4 Pro).
- X4 Pro `EXT1` long-press wake from deep sleep, non-UC8179 X4 Pro panel
  batches (physical verification used a UC8179 X4 Pro unit; SSD1677 X4 Pro builds
  remain untested in hardware), and the latest UI/display updates on X4 Pro.
- X3 `UC8279d` panel batch (physical verification used a `UC8253` X3 unit).
- Flashing via the Web Serial browser UI against physical hardware (checked in
  host `node:test` suites and Chromium UI load against `manifest.json`).
- X4 v1 (USB-C) battery sampling through a full discharge (verified plugged in and full at
  4.17–4.19 V reading 100%, not yet watched down through lower charge levels).
- Undo and redo on a device: covered by host tests (including random edits
  undone and redone in full), not yet used for real writing.
- Disconnecting Google Drive and signing in to a second account, and the
  Wi-Fi page's Forget: written and compiled, not exercised on a device by the
  author.
- Whether text drawn at the X4 Pro's fastest frame rate is as dark and even as
  before. It was timed, not judged by eye by the author.
- Opening a note's `.rtf` file in Word, Google Docs or Pages. The files were
  checked with macOS `textutil`, which read the text, bold, italic, underline
  and heading sizes back correctly.
- A Google Drive sync from this build (the first one uploads every note again
  as a `.rtf` file).
- Nextcloud Notes two-way sync on a physical device: uploads, downloads,
  format preservation, deletion propagation, `If-Match` conflicts, and the
  Conflicts screen are covered by compilation but have not yet been run
  against a live Nextcloud server on the device.
- The touch Copy and Cut buttons, and the "No keyboard" pill in portrait: drawn
  and covered by host tests, not pressed on the device by the author.
- How much ghosting builds up in a long stretch of typing on one half page:
  a clean refresh now runs on every new screen and never on a count of
  updates. The waveforms were written from the controllers' documentation and
  timed on the device.
- Sharing files over Wi-Fi: on an X4 Pro joined to a home network, a script on
  a computer listed, uploaded, downloaded (2 MB, checked byte for byte),
  replaced, renamed, moved and deleted files, folders and notes, and was
  refused everything it should be; a `.txt` note was converted on stopping.
  The page's list buttons (rename, move, delete, new folder) were pressed only
  against a stand-in browser (`tests/host/share_page.test.mjs`), not in a real
  one. The note editor was driven in headless Chrome
  (`tests/host/share_page_chrome.py`): 16 sample notes and the 22 notes on the
  test device went through it untouched, and 35 edits made with Chrome's own
  editing were saved as the notes they looked like, the last also through to
  the device. Not tried: a person typing in it, Safari, Firefox, a phone's
  browser, undo, drag and drop of text, and editing a note on a device with
  little memory. The hotspot started and showed its screen, but no computer or
  phone has joined it yet (by the author; a script cannot join it from the
  computer it runs on). On an X3 and an X4 v1 (USB-C) the Sync /
  Save cards and the sharing screens were looked at and the hotspot was
  started (about 66 KB of memory free while serving), but no file has been
  fetched from either by the author: the X3 had no network saved, and the
  X4 v1 heard the network too faintly to join it (-87 to -90 dBm; `xt
  wifiscan` shows what a device hears). The X4 v2 ("Classic") is built and
  has not run at all. Also not tried: a phone's browser, Windows, files of
  tens of megabytes, a card that fills up mid-upload.
- The X4 Pro's quick updates as short scans with per-pixel drive budgets: the
  bookkeeping is covered by host tests against a model of the controller's two
  image memories, and it runs on an X4 Pro, where its refreshes were timed and
  it was used for a short session. Not yet known: how text, the caret's trail
  and unchanged paper look after a long run of typing, and what it costs the
  battery.
- The rules for which update a screen change gets (quick, page flip, clean
  refresh), the Back arrow on the first page only, and `Cmd/Ctrl+M`: used on
  the X4 Pro. On the X3, X4 v1 (USB-C) and X4 v2 ("Classic") they are the same
  code, built and covered by host tests, not yet watched on those screens.

On its first ever start on the test device, creating the `/XType` folder failed
partway and left an empty file of that name. The cause was not found: it has
not recurred, and a 25-round write/verify self-test passes. XType now removes
such a leftover and retries, verifies every save by reading it back before the
previous version is replaced, and builds SdFat with CrossPoint's fixes for the
X4 v1 (USB-C)'s shared display/SD bus.

## Building

```sh
.tools/venv/bin/pio run                       # builds dist/XType.bin (ESP32-C3 X4 v1 (USB-C))
.tools/venv/bin/pio run -e x3                 # builds dist/XType-x3.bin (ESP32-C3 X3)
.tools/venv/bin/pio run -e x4c                # builds dist/XType-x4c.bin (ESP32-S3 X4 v2 ("Classic"), Beta)
.tools/venv/bin/pio run -e x4pro              # builds dist/XType-x4pro.bin (ESP32-S3 X4 Pro)
crosspoint/build.sh --target all              # builds CrossPoint-XType.bin, -x4c.bin, and -x4pro.bin
scripts/build_guide_pdf.sh                    # regenerates docs/XType-Guide.pdf
scripts/build_web.sh                          # assembles web/firmware/ + web/emu/ + manifest.json
scripts/deploy_web.sh                         # publishes web/ to orphan gh-pages branch
node --test web/test.mjs                      # Web Flasher unit & manifest checks
tests/host/run.sh                             # host tests (AddressSanitizer + UBSan)
node --test tests/host/share_page.test.mjs    # the file-sharing page's script, against a stand-in browser
tests/host/share_page_chrome.py               # the page's note editor in headless Chrome (--device URL: against a device)
tests/host/render.sh out/                     # renders sample screens to PNG
.tools/venv/bin/python tools/fontgen.py       # regenerates the bitmap fonts
scripts/flash_app.sh [--start-xtype]          # write dist/XType.bin over USB (or --bin dist/XType-x3.bin / -x4c.bin / -x4pro.bin)
scripts/flash_standalone.sh [--x3|--x4c|--x4pro] --replace-launcher
                                              # make XType the only firmware on the device
scripts/flash_dual.sh [--x3|--x4c|--x4pro] --replace-firmware dist/CrossPoint-XType.bin
                                              # install XType and CrossPoint side by side
.tools/venv/bin/python tools/x4.py            # USB console: logs, screen dumps, test keys
```

The firmware's own Google sign-in credentials are built in from `config.json`
in the project directory (`google_client_id`, `google_client_secret`; never
committed), or from `XTYPE_GOOGLE_CLIENT_ID` / `XTYPE_GOOGLE_CLIENT_SECRET`. A
git worktree has no `config.json` of its own and uses the main checkout's. The
build says which it used (`Built-in Google OAuth defaults: configured (from
...)`) and warns when there are none: such an image starts and types as usual
but cannot sync unless the SD card's `/XType/config.json` supplies them.
`scripts/build_web.sh` refuses to publish an XType image that does not carry
them.

The USB console (`src/Console.h`) accepts `xt` commands for provisioning and
testing: `xt config <id> <secret>` writes `/XType/config.json`, `xt type` and
`xt key` inject input, `xt screen` dumps the display contents, `xt sdtest N`
runs the card self-test, `xt info` reports memory, battery percentage/voltage (mV), and Bluetooth state, `xt version` reports the firmware version, commit, build time and build environment, `xt tz`
sets the time zone, `xt time` shows the clock, `xt lut N` tries a frame count
for the quick screen updates, `xt pll N` tries a frame-rate setting for them on
the X4 Pro, `xt pipe 0|1` switches the X4 Pro's quick updates between single
refreshes and short scans (`xt pipe` alone reports scan timings, `xt scan N`
sets the length of a change's first scan, `xt scanbench` times refreshes that
drive nothing), `xt keylog 1` logs every report the keyboard sends and the key it
becomes (off by default: it puts what is typed in the log), `xt epd` reads the display controller's status
and factory settings, `xt replay` / `xt replaystat` measure how promptly keys reach the app, `xt kb`
asks the keyboard whether it is there and dumps recent raw HID reports/decoder
state, `xt kbreconnect` drops and re-establishes the BLE link, and `xt wifiscan`
lists the Wi-Fi networks in range with how strongly each is heard (a failed join
is also logged with the network's reason and the signal).

Log lines are never waited for: if nothing is reading the USB port they are
dropped. (Waiting for room in the port's buffer, which is the Arduino default,
froze the app for two seconds at every log line whenever a device was plugged
into a computer with no program reading the port. `xt txwait 100` brings that
back for testing, and `xt replay` types by itself so the port can be closed.)

`scripts/flash_app.sh` reads the device's partition table first and refuses to
write unless it finds Launcher-X4's layout, XType's own standalone layout, or
the two-slot XType + CrossPoint layout (`partitions_dual.csv`); it only writes
the app (unless `--start-xtype` is passed on a dual-boot device, which also
blanks `otadata` at `0xE000` so the device restarts into XType).

The toolchain lives in `.tools/` (a standalone Python with PlatformIO) and
PlatformIO's packages in `~/.platformio`.

## Layout

| Path | Contents |
| --- | --- |
| `lib/xcore` | Portable core, no Arduino dependencies, host-tested |
| `src` | Device code: hardware, keyboard, storage, Wi-Fi, Drive, file sharing, screens |
| `lib/BleKeyboardHost` | FreeInk's BLE HID host with one addition (see its README) |
| `freeink-sdk` | FreeInk SDK (submodule): display, buttons, SD card, power |
| `crosspoint` | Reproducible CrossPoint Reader dual-boot patch and isolated build script |
| `web` | Browser Web Serial flasher (`index.html`, `app.js`, `partitions.js`, `md5.js`, `test.mjs`) |
| `partitions_dual.csv` | Two-slot partition table for XType (`ota_0`) + CrossPoint (`ota_1`) |
| `tools`, `tests`, `scripts`, `docs` | Font generator, keyboard layout generator (`tools/layoutgen.py`, from the layouts in `tools/keyboards`), tests, build/deploy helpers, PDF manual (`docs/XType-Guide.pdf`) |

## Credits and licences

XType is licensed under the [MIT License](LICENSE).

- The keyboard layouts are from the [Unicode CLDR](https://cldr.unicode.org/)
  project, release 43 (`keyboards/windows`), under the Unicode License
  (`tools/keyboards/UNICODE-LICENSE.txt`).

- [InkBoy](https://github.com/kuslota/InkBoy) (MIT), and
  [PaperBoy](https://gitlab.com/zephray/paperboy) before it, for the idea
  behind the X4 Pro's two-step typing refresh: a drive budget kept for every
  pixel in software, spent over short scans. No code was taken from either.
- [FreeInk SDK](https://github.com/Free-Ink/freeink-sdk) (MIT) for the X3 / X4 v1 (USB-C) / X4 v2 ("Classic") / X4 Pro
  display, input, storage and Bluetooth host drivers, and
  [CrossPoint Reader](https://github.com/crosspoint-reader/crosspoint-reader)
  (MIT) as the reference for bringing the board up and for its direct
  `otadata` slot-switching logic (`src/network/OtaBootSwitch.cpp`, used in
  `src/Hw.cpp`). Its file transfer over Wi-Fi is the model for XType's sharing
  (a hotspot or a joined network, every name on the hotspot answered by the
  device, 8.3 aliases of protected files refused); the code here is XType's
  own.
- [esptool-js](https://github.com/espressif/esptool-js) (Apache-2.0) for in-browser
  Web Serial flashing in `web/`.
- Fonts: [Literata](https://github.com/googlefonts/literata),
  [Atkinson Hyperlegible](https://www.brailleinstitute.org/freefont/) and
  [JetBrains Mono](https://github.com/JetBrains/JetBrainsMono), all under the
  SIL Open Font License 1.1 (texts in `tools/fonts/`).
- NimBLE-Arduino, SdFat, ArduinoJson and QRCode under their own licences.
