# Vintage TV: monochrome composite bring-up

A first-stage firmware for **M5Stamp Pico (classic ESP32-PICO-D4, 4 MB
flash)**. It continuously generates a 320×240 non-interlaced NTSC-compatible
monochrome picture (~60 fields/s) on the internal DAC at **GPIO25**. The
static image contains a white border, 16 grayscale steps, a checker grid,
and a center cross. The optional Spotify client can be paired from a phone
and reports track changes over serial while the video output runs.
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

Run `./package.sh` to export the three images and merged flash image
under `artifacts/`, inspect the firmware header, verify each image's offset
in the merged image, and generate/check SHA256SUMS.

## Spotify development build

Build into a separate directory to keep the original bring-up image available:

```sh
PLATFORMIO_CORE_DIR="$PWD/.pio-core" PLATFORMIO_BUILD_DIR="$PWD/.pio/build-spotify" \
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

1. Flash the Spotify development build. Use the same flash commands below
   with `PLATFORMIO_BUILD_DIR="$PWD/.pio/build-spotify"` exported. The
   existing prebuilt image in `artifacts/` is the test-pattern build.
2. At first boot, copy the device's setup Wi-Fi password from the 115200-baud
   serial log. Include that password with the gift. An unconfigured Stamp
   opens setup for 20 minutes. To reopen setup on a configured Stamp, hold the
   onboard button during power-on.
3. Join **VintageTV-Setup** on the phone and open
   [http://192.168.4.1/](http://192.168.4.1/). If the phone warns that the
   network has no internet, stay connected. Enter the home Wi-Fi credentials,
   followed by the Spotify Client ID and registered callback URL.
4. Copy the generated sign-in link. Switch the phone to its normal Wi-Fi
   or cellular data, open the link in a new browser tab, and sign in to
   Spotify. Copy the pairing response from the callback page.
5. Rejoin **VintageTV-Setup** and paste the response into **Finish pairing**
   within 10 minutes of generating the sign-in link. The Stamp exchanges the
   code over the home Wi-Fi and stores the refresh token on-device. After
   pairing, the setup network closes and the phone can return to its normal
   connection. Track and artist changes appear over serial. The TV continues
   to show the test pattern.

## Flash (only when the Stamp Pico is connected)

The Stamp Pico does **not** have an onboard USB-to-serial programmer. Use
the M5Stack ESP32 Downloader (matches the board pinout) or a suitable
3.3 V logic UART programmer, following the [M5Stack board instructions](https://docs.m5stack.com/en/core/Stamp-Pico).
The board's rated power input is regulated 5 V, 500 mA, not its UART logic voltage; for portable use a suitable regulated 5 V USB power bank or supply. Do not connect a raw battery directly to the 5 V pad. Do not apply
5 V to any GPIO. Disconnect the video and RF cables during first flashing.

```sh
# From the repository root:
export PLATFORMIO_CORE_DIR="$PWD/.pio-core"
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
`components/esp32_composite_video_lib`, pinned to commit
`a1f5c7669aa274f148157947cdb7c94459e23777` of
[ESP32 Composite Video Library](https://github.com/aquaticus/esp32_composite_video_lib/tree/a1f5c7669aa274f148157947cdb7c94459e23777).
Keep its copyright and license notices. The M5Stamp Pico board definition
is from the open-source PlatformIO espressif32 platform's board definitions.
