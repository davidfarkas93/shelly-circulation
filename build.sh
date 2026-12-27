#!/bin/sh
set -eu
task_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
task_cli=${ARDUINO_CLI:-/Applications/Arduino IDE.app/Contents/Resources/app/lib/backend/resources/arduino-cli}
if [ ! -x "$task_cli" ]; then
  task_cli=$(command -v arduino-cli)
fi
if [ ! -f "$task_dir/firmware/shelly_bootstrap/secrets.h" ]; then
  echo 'Missing secrets.h. See README.md.' >&2
  exit 1
fi
if grep -q 'CHANGE-ME' "$task_dir/firmware/shelly_bootstrap/secrets.h"; then
  echo 'Replace the example credentials before building.' >&2
  exit 1
fi
task_output=${OUTPUT_DIR:-$task_dir/dist-learning}
mkdir -p "$task_dir/build-v1" "$task_output"
"$task_cli" compile \
  --fqbn 'esp32:esp32:esp32c6:FlashSize=8M,PartitionScheme=default_8MB,FlashMode=dio,FlashFreq=80,CDCOnBoot=default,UploadSpeed=115200' \
  --warnings all \
  --build-path "$task_dir/build-v1" \
  --output-dir "$task_output" \
  "$task_dir/firmware/shelly_bootstrap"
cp "$task_output/shelly_bootstrap.ino.bin" "$task_output/firmware-ota.bin"
cp "$task_output/shelly_bootstrap.ino.merged.bin" "$task_output/firmware-first-flash.bin"
python3 "$task_dir/verify_artifacts.py" "$task_output"
echo "Ready: $task_output/firmware-ota.bin (web OTA). No device has been updated."
