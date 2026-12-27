#!/bin/sh
# Build and export binaries without connecting to or flashing a device.
set -eu
cd "$(dirname "$0")"
export PLATFORMIO_CORE_DIR="$PWD/.pio-core"
.venv/bin/pio run
mkdir -p artifacts
for image in bootloader partitions firmware; do
    cp ".pio/build/m5stamp-pico/$image.bin" artifacts/
done
esptool="$PLATFORMIO_CORE_DIR/packages/tool-esptoolpy/esptool.py"
.venv/bin/python "$esptool" --chip esp32 image_info artifacts/firmware.bin
.venv/bin/python "$esptool" --chip esp32 merge_bin \
    -o artifacts/vintagetv-ntsc-stamp-pico.bin \
    --flash_mode dio --flash_freq 40m --flash_size 4MB \
    0x1000 artifacts/bootloader.bin \
    0x8000 artifacts/partitions.bin \
    0x10000 artifacts/firmware.bin
.venv/bin/python - <<'PY'
from pathlib import Path
p = Path("artifacts")
merged = (p / "vintagetv-ntsc-stamp-pico.bin").read_bytes()
for name, offset in (("bootloader.bin", 0x1000), ("partitions.bin", 0x8000),
                     ("firmware.bin", 0x10000)):
    image = (p / name).read_bytes()
    assert merged[offset:offset + len(image)] == image, f"{name} mismatch"
    print(f"{name}: verified at 0x{offset:x}, {len(image)} bytes")
PY
(cd artifacts && shasum -a 256 ./*.bin > SHA256SUMS && shasum -a 256 -c SHA256SUMS)
