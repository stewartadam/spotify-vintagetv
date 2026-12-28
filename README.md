# Vintage TV: monochrome composite bring-up

A first-stage firmware for **M5Stamp Pico (classic ESP32-PICO-D4, 4 MB
flash)**. It continuously generates a 320×240 non-interlaced NTSC-compatible
monochrome picture (~60 fields/s) on the internal DAC at **GPIO25**. The
static image contains a white border, 16 grayscale steps, a checker grid,
and a center cross. The optional Spotify client can be paired from a phone
and displays album covers with an optional TV tuning effect.
Not for Stamp C3, S3, ESP32-C6, or any other chip lacking this DAC.

## Desktop preview

Run `./simulate.sh` from the project root with a C compiler, SDL2 and
pkg-config installed (`brew install sdl2 pkgconf` on macOS). The 960×720
window shows the firmware's 320×240 pattern at 3× magnification.
Press **C** to toggle simulated scanlines and **Q** or **Esc** to quit.

The window title shows mock inputs. **B** toggles the simulated GPIO39
boot button state, **Space** toggles playback and **Left/Right** change
sample tracks. These controls only affect the title. The preview runs
`src/pattern.c` directly and skips networking, pairing and ESP32 hardware.
Composite timing and DAC levels still need testing on the board.

Run `./simulate.sh --snapshot build/preview.bmp` to save the unfiltered
320×240 image without opening a window.

### Live Spotify artwork

Run `./simulate.sh --spotify` with Python 3 and Pillow installed. The simulator
reads `SPOTIFY_APP_CLIENT_ID` and `REDIRECT_URI` from the environment or
a local `.env` file. Use the HTTPS callback page described under **Register
the app once**. PKCE uses the public Client ID alone. Leave out the secret.

Sign in with Spotify, click **Copy pairing response**, and paste it into the
Vintage TV dialog on macOS or the terminal prompt elsewhere. Credentials
last for this run. Start a song in Spotify. Every two seconds the preview
checks playback and updates the title and centered 240×240 cover when
needed. **O** opens the track in Spotify. **Esc** or **Q** quits. Playback
is read-only. Idle playback clears the screen. This mode uses a Python
Spotify client and the same C tuning renderer as the ESP32.

### TV tuning effect

Try `./simulate.sh --art path/to/cover.jpg` with a local image. Press **T**
to toggle the effect in either artwork mode. On the Stamp, tap the onboard
button after startup to toggle it. Holding the button during boot still
opens setup. The Stamp enables effects on boot. Use **Settings** to toggle
them. In the simulator effects start enabled for local images and disabled
for Spotify. Use artwork you have permission to modify. [Spotify's visual
content rules](https://developer.spotify.com/documentation/web-api/reference/get-track)
require preserving artwork in its original form.

With effects enabled, **N** starts a new random intro in the simulator.
**F** skips to the outro. Press **F** again to try another one. The
window title identifies the active effect. These keys leave playback alone.

Each reveal randomly picks one of eight intros and one of six outros.
The last intro and last displayed outro are excluded from their respective
draws. A new track interrupts the current effect even if the cover stays
the same. Pausing and resuming the same track preserves the sequence.

- Intros include horizontal sync lock, vertical hold, channel surfing,
  ghost reception, fine tuning, tube warm-up, antenna adjustment and
  flyback distortion.
- Outros include signal drift, loss of horizontal sync, vertical collapse,
  ghost separation, weak broadcast and tracking failure. Ghost separation
  uses one slow and two fast echoes before the final split.

The first intro has two seconds (2.08 for vertical hold) followed by eight
seconds of clear artwork. The five-second outro window includes any snow
after a quick transition. The cover remains faintly visible through 30–60
seconds of moving snow. Later cycles use 4–7 seconds for the intro and
3–6 seconds of clear artwork. Each row renews its grain at a variable
speed independent of the playback clock.

Both clients wait two seconds between successful playback polls. Network
latency, cover downloads and rate limits can extend the time to first
display. Both reuse the current cover when its URL stays the same.

The simulator targets 30 fps. The ESP32 waits for the end of visible
video on alternating NTSC fields. The serial log
reports frame rate, peak render time, over-budget frames and stack headroom
when an effect changes or reaches 300 frames. Check these measurements on
the board with Wi-Fi active.
A single framebuffer keeps RAM low but can show tearing under load.
The clean 240×240 packed cover uses 28,800 bytes and a 60×60 blur map
uses 3,600 bytes in addition to the existing 38,400-byte framebuffer.
The renderer uses about 1.2 KiB of state including two scratch rows and
a noise phase per scanline. It regenerates grain from seeds and uses
integer pixel offsets in place of the desktop studies’ full image history
and subpixel sampling. The decoder borrows the playback response buffer after JSON parsing.

The standalone firmware requests the square JPEG closest to 300 pixels
from the Spotify CDN. The ESP32 ROM decoder requires baseline JPEG.
When no cover is available the Stamp shows moving snow. Select the
diagnostic pattern explicitly under **Settings**.
Check the serial log for decoder status and minimum free heap.

Test the playback bridge offline from the project root with the following commands.

```sh
mkdir -p build
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -Isrc \
  tests/simulator_stream.c simulator/stream.c -o build/test_stream
PYTHONPATH=. python3 tests/spotify_simulator.py | build/test_stream
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -Isrc \
  src/tuning.c tests/tuning_test.c -lm -o build/tuning_test
build/tuning_test
```

## Build the firmware

The board definition, driver source and SDK settings are in this directory.
Use Python 3.11 and PlatformIO Core 6.1.18. The espressif32 5.4.0 platform
selects ESP-IDF 4.4.5, the supported 4.4 series for this composite driver.
The local PlatformIO core directory isolates packages from other projects.

```sh
# From the repository root, run this one-time setup:
uv venv --python 3.11 .venv
uv pip install --python .venv/bin/python platformio==6.1.18 setuptools==80.9.0 pip==25.3

# Every build:
export PLATFORMIO_CORE_DIR="$PWD/.pio-core"
.venv/bin/pio run
```

The host-side diagnostic pattern test can be run separately:
```sh
mkdir -p build
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  src/pattern.c tests/pattern_test.c -o build/pattern_test
build/pattern_test
```

Run `./package.sh` to export the OTA application and serial flash images to
`artifacts/ota/` and verify their checksums. That directory is reserved for
the new build. The original test-pattern images are in `artifacts/`.

## Spotify development build

Build into a separate directory to keep the original bring-up image available:

```sh
PLATFORMIO_CORE_DIR="$PWD/.pio-core" PLATFORMIO_BUILD_DIR="$PWD/.pio/build-ota" \
  .venv/bin/pio run
```

### Register the app once

1. Use the site's HTTPS URL shown in **Settings → Pages**, or publish
   [callback/index.html](callback/index.html) at your own HTTPS URL.
   The page displays the one-time pairing response.
2. Create a project in the [Spotify Developer Dashboard](https://developer.spotify.com/dashboard)
   using **Web API** and enter that exact HTTPS URL under **Redirect URIs**.
   Keep the Client ID and URL handy for setup. The firmware uses OAuth with
   PKCE and requests only `user-read-currently-playing`.
3. Add the recipient's Spotify account under **User Management** in the
   dashboard before they sign in.

### Pair from a phone

1. Flash the OTA development build using the USB instructions below. The
   prebuilt image in `artifacts/` is the original test-pattern build.
2. Scan the TV's Wi-Fi QR code or join **VintageTV-Setup** with the
   case-sensitive password on screen. This password changes on reboot.
   Stay connected when the phone warns that this network has no internet.
3. Open [192.168.4.1](http://192.168.4.1/) on the setup network. Enter the
   2.4 GHz Wi-Fi credentials and tap **Connect the Stamp**.
4. Switch the phone back to home Wi-Fi. Open
   [vintagetv.local](http://vintagetv.local/) or the home IP shown by the
   portal. On **Setup**, enter the Spotify
   Client ID and registered HTTPS callback URL. Select **Sign in with
   Spotify**. If the new tab was blocked, use the link under **Finish
   pairing**. The browser console also logs the temporary authorization URL.
5. After signing in, copy the pairing response from the callback page and
   paste it into **Finish pairing** within 10 minutes. The Stamp exchanges
   the code and stores the refresh token on-device. A supported album cover
   appears when a track is available.

The portal shows the saved pairing and playback state. Client IDs persist.
Older pairings have no stored callback URL until the next sign-in.
On home Wi-Fi, **Status** opens first with the Spotify state, TV output,
render rate, free heap and an optional preview. **Settings** controls the
display mode and effects. **Setup** contains pairing and firmware updates.

The preview uses a same-origin WebSocket. Smooth mode samples alternate
pixels and rows (160×120, 9,600 bytes). Full resolution keeps all 320×240
pixels (38,400 bytes). The browser unpacks 4-bit grayscale and scales the
canvas, requesting up to 30 frames per second with at most two pulls pending.
The preview rate depends on Wi-Fi. Render FPS counts TV redraws. As with
scanout, a read can span two renders. Preview stops on tab changes, pauses
while hidden and is unavailable when the TV displays setup credentials.

The Stamp opens its setup network immediately if it has no credentials.
If it cannot join or reconnect to the saved Wi-Fi for 30 seconds, it opens
setup while continuing to retry. It closes setup when home Wi-Fi returns.
When joining a newly entered network, it keeps setup open for 15 more seconds
so you can see the assigned IP. Holding the onboard button during power-on reopens setup. This session can stay open
for up to ten minutes while connected with previously saved credentials.
Use only on a trusted home network. Anyone who can reach the LAN portal
can preview the screen, change the Spotify pairing and install firmware
without a password. Keep it off public networks. Wi-Fi changes are only
available on the password-protected setup access point.

## Flash (only when the Stamp Pico is connected)

The Stamp Pico does **not** have an onboard USB-to-serial programmer. Use
the M5Stack ESP32 Downloader (matches the board pinout) or a suitable
3.3 V logic UART programmer, following the [M5Stack board instructions](https://docs.m5stack.com/en/core/Stamp-Pico).
The board's rated power input is regulated 5 V, 500 mA, not its UART logic voltage; for portable use a suitable regulated 5 V USB power bank or supply. Do not connect a raw battery directly to the 5 V pad. Do not apply
5 V to any GPIO. Disconnect the video and RF cables during first flashing.

```sh
# From the repository root:
export PLATFORMIO_CORE_DIR="$PWD/.pio-core"
export PLATFORMIO_BUILD_DIR="$PWD/.pio/build-ota"
.venv/bin/pio device list
# Replace this example with the programmer's actual port:
PORT=/dev/cu.usbserial-XXXX
.venv/bin/pio run -t upload --upload-port "$PORT"
.venv/bin/pio device monitor --port "$PORT" --baud 115200
```

If the uploader cannot enter ROM download mode, refer to the board's
downloader instructions (GPIO0 low during reset, then release). On reboot,
the 115200 baud log should include
`NTSC 320x240, 4bpp pattern active; GPIO25 -> video`.
An existing firmware on the Stamp is overwritten by flashing; save it
first if needed.

The OTA layout keeps NVS at `0x9000`. To migrate an already-paired device
without replacing NVS, use the upload command above or flash the four
individual images from `artifacts/ota/` at these offsets:

| Offset | Image |
|---|---|
| `0x1000` | `bootloader.bin` |
| `0x8000` | `partitions.bin` |
| `0x10000` | `firmware.bin` |
| `0x3f0000` | `ota_data_initial.bin` |

### Update over Wi-Fi

After the one-time serial install, expand **Setup → Firmware update**.
**Check for Updates** asks the ESP32 to fetch the GitHub Pages manifest
over HTTPS. A newer compatible release shows a separate install button.
There is no background polling or automatic installation. **Manual upload**
accepts the OTA application `artifacts/ota/firmware.bin` independently of Pages.
Keep the Stamp powered while it installs and restarts.

To publish a release, increment `PROJECT_VER` in `CMakeLists.txt` (for
example, `ota-2` to `ota-3`) and run `./package.sh`. Publish the matching
`ota-N.bin` and `manifest.json` from `artifacts/ota/firmware/` together under
`firmware/` on the `gh-pages` branch of `stewartadam/spotify-vintagetv`.
Link the manifest to its exact source commit on main and include the license notices. Keep old binaries
for cached manifests. Never upload the merged serial image as an OTA update.
The device accepts the fixed HTTPS origin, checks the target, increasing
version, image header, size and SHA-256 against the checked manifest.
These checks trust the Pages publisher. The manifest is not independently signed.

The update writes to the inactive slot. The new build confirms its boot
after starting the portal and keeping home Wi-Fi or the setup network
available through the startup check. If the new build resets before that
confirmation, the bootloader returns to the previous app.

### Flash the prebuilt standalone image (no rebuild)

If you only have the supplied ZIP, install esptool v4.4 in a Python 3.11
environment, then unzip and change into the package directory. If you have
the project build environment, use its bundled esptool:

```sh
# From the repository root:
(cd artifacts && shasum -a 256 -c SHA256SUMS)
.venv/bin/pio device list
PORT=/dev/cu.usbserial-XXXX  # Replace with the actual serial device.
.venv/bin/python .pio-core/packages/tool-esptoolpy/esptool.py \
  --chip esp32 --port "$PORT" --baud 115200 write_flash \
  --flash_mode dio --flash_freq 40m --flash_size 4MB \
  0x0 artifacts/vintagetv-ntsc-stamp-pico.bin
```

The single image is verified to contain bootloader at `0x1000`,
partition table at `0x8000`, app at `0x10000` and padding between
them. This overwrites the initial flash region, including areas that
could hold existing settings. The alternative of using the individually
supplied binaries at their three respective offsets avoids overwriting
the padding region. Do not flash any existing device you want to preserve.
The merged binary is not an OTA image.

## Bench wiring and checks

1. Start with the Stamp and a suitable, known isolated composite-video
   receiver/test instrument. The upstream driver documents GPIO25 directly
   to RCA center and GND to RCA shell, no external components. This is its
   reference output circuit, not yet a measurement of our board/modulator.
   The driver sets DAC levels 0/23/77 for sync/black/white (nominally
   0/0.3/1.0 V unloaded). A 75 Ω terminated input can reduce amplitude.
   If available, check the waveform with an oscilloscope and suitable
   termination: approximately 1 Vpp nominal into the actual 75 Ω video
   input, with negative-going sync. Do not use a 5 V logic/PWM output
   or add arbitrary resistor dividers. If signal level is insufficient,
   confirm the levels under load and use a properly designed buffer/driver
   rather than increasing the DAC code blindly.
2. When ready, with equipment powered off, connect a short pair of wires
   from GPIO25 (RCA center) and GND (RCA shell) to the modulator's yellow
   composite input. Use a suitable isolated 5 V supply for the Stamp and
   the modulator's own rated power supply. Leave audio inputs unused.
3. The external RF modulator should output analog NTSC channel 3 or 4.
   Connect its threaded RF OUT to the RG179 75 Ω F-male-to-F-male jumper,
   then to the antenna pigtail for the Sears LXI 580.50310650. The expected
   external antenna jack is 3.5 mm mono; its physical size, pinout, and
   impedance have not been confirmed. Verify that the adapter matches the
   documented antenna input before connection. Do not open or modify the
   CRT or connect directly to internal television circuitry.
4. Select channel 3 at the modulator, VHF-L/channel 3 at the television.
   If the picture is noisy or rolls, verify composite output and signal
   levels before tuning or changing firmware. A small amount of overscan
   is normal; all central pattern elements should remain visible. Some
   modulators may reject this non-interlaced timing, so an independent
   known-good composite display or scope is useful for fault isolation.

## Licensing and provenance

The original Vintage TV source, including the callback, is available under
the [MIT License](LICENSE). Files marked `MIT OR GPL-3.0-or-later` are also
available under GPL-3.0-or-later.

The firmware built with the composite video driver is distributed as a whole
under [GPL-3.0-or-later](LICENSE-GPL-3.0). The complete driver is vendored in
`components/esp32_composite_video_lib`, based on commit
`a1f5c7669aa274f148157947cdb7c94459e23777` of
[ESP32 Composite Video Library](https://github.com/aquaticus/esp32_composite_video_lib/tree/a1f5c7669aa274f148157947cdb7c94459e23777).
The QR code encoder is Project Nayuki’s MIT-licensed qrcodegen from ESP-IDF 4.4.5.
The local driver uses an interrupt-safe binary semaphore for frame
notifications to the single display task. Keep its copyright and license notices. The M5Stamp Pico board definition
is from the open-source PlatformIO espressif32 platform's board definitions.
