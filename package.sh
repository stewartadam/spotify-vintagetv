#!/bin/sh
# Build and export binaries without connecting to or flashing a device.
set -eu
cd "$(dirname "$0")"
export PLATFORMIO_CORE_DIR="$PWD/.pio-core"
export PLATFORMIO_BUILD_DIR="${PLATFORMIO_BUILD_DIR:-$PWD/.pio/build-ota}"
# PlatformIO only tracks the CMakeLists files when deciding to reconfigure.
if [ src/setup.html -nt "$PLATFORMIO_BUILD_DIR/m5stamp-pico/esp-idf/src/setup_page.h" ]; then
    touch src/CMakeLists.txt
fi
.venv/bin/pio run
out=artifacts/ota
mkdir -p "$out"
for image in bootloader partitions firmware ota_data_initial; do
    cp "$PLATFORMIO_BUILD_DIR/m5stamp-pico/$image.bin" "$out/"
done
esptool="$PLATFORMIO_CORE_DIR/packages/tool-esptoolpy/esptool.py"
.venv/bin/python "$esptool" --chip esp32 image_info "$out/firmware.bin"
.venv/bin/python "$esptool" --chip esp32 merge_bin \
    -o "$out/vintagetv-ota-serial.bin" \
    --flash_mode dio --flash_freq 40m --flash_size 4MB \
    0x1000 "$out/bootloader.bin" \
    0x8000 "$out/partitions.bin" \
    0x10000 "$out/firmware.bin" \
    0x3f0000 "$out/ota_data_initial.bin"
.venv/bin/python - <<'PY'
from pathlib import Path
p = Path("artifacts/ota")
assert Path("src/setup.html").read_bytes() in (p / "firmware.bin").read_bytes(), "Stale embedded portal"
merged = (p / "vintagetv-ota-serial.bin").read_bytes()
for name, offset in (("bootloader.bin", 0x1000), ("partitions.bin", 0x8000),
                     ("firmware.bin", 0x10000), ("ota_data_initial.bin", 0x3f0000)):
    image = (p / name).read_bytes()
    assert merged[offset:offset + len(image)] == image, f"{name} mismatch"
    print(f"{name}: verified at 0x{offset:x}, {len(image)} bytes")
PY
(cd "$out" && shasum -a 256 ./*.bin > SHA256SUMS && shasum -a 256 -c SHA256SUMS)

# Stage only the application and its public metadata for GitHub Pages.
.venv/bin/python - <<'PY'
import hashlib, json, re
from pathlib import Path
image = Path("artifacts/ota/firmware.bin").read_bytes()
# ESP image header + segment header + esp_app_desc_t.version and project_name.
version = image[48:80].split(b"\0")[0].decode("ascii")
assert image[80:112].split(b"\0")[0] == b"vintagetv"
assert re.fullmatch(r"ota-[1-9][0-9]{0,8}", version) and len(image) <= 0x1f0000
manifest = dict(target="m5stamp-pico-4mb-ota", version=version, size=len(image),
                sha256=hashlib.sha256(image).hexdigest())
out = Path("artifacts/ota/firmware")
out.mkdir(exist_ok=True)
(out / (version + ".bin")).write_bytes(image)
(out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
print("GitHub Pages files staged in", out, version)
PY
