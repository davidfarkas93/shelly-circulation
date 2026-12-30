#!/bin/sh
set -eu
task_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
mkdir -p "$task_dir/build-tests"
"${CXX:-clang++}" -std=c++17 -Wall -Wextra -Wpedantic -Werror \
  -fsanitize=address,undefined -fno-omit-frame-pointer -g \
  -I "$task_dir/firmware/shelly_bootstrap" \
  "$task_dir/tests/core_tests.cpp" \
  "$task_dir/firmware/shelly_bootstrap/ControllerCore.cpp" \
  "$task_dir/firmware/shelly_bootstrap/TemperatureService.cpp" \
  "$task_dir/firmware/shelly_bootstrap/DemandInputs.cpp" \
  "$task_dir/firmware/shelly_bootstrap/ControllerPersistence.cpp" \
  "$task_dir/firmware/shelly_bootstrap/SensorBus.cpp" \
  -o "$task_dir/build-tests/core_tests"
"$task_dir/build-tests/core_tests"
"${CXX:-clang++}" -std=c++17 -Wall -Wextra -Wpedantic -Werror \
  -fsanitize=address,undefined -fno-omit-frame-pointer -g \
  -I "$task_dir/firmware/shelly_bootstrap" \
  "$task_dir/tests/sensor_tests.cpp" \
  "$task_dir/firmware/shelly_bootstrap/SensorBus.cpp" \
  "$task_dir/firmware/shelly_bootstrap/TemperatureService.cpp" \
  "$task_dir/firmware/shelly_bootstrap/ControllerCore.cpp" \
  "$task_dir/firmware/shelly_bootstrap/ControllerPersistence.cpp" \
  -o "$task_dir/build-tests/sensor_tests"
"$task_dir/build-tests/sensor_tests"
"${CXX:-clang++}" -std=c++17 -Wall -Wextra -Wpedantic -Werror \
  -fsanitize=address,undefined -fno-omit-frame-pointer -g \
  -I "$task_dir/firmware/shelly_bootstrap" \
  "$task_dir/tests/learning_tests.cpp" \
  "$task_dir/firmware/shelly_bootstrap/SupplyLearning.cpp" \
  "$task_dir/firmware/shelly_bootstrap/TemperatureService.cpp" \
  -o "$task_dir/build-tests/learning_tests"
"$task_dir/build-tests/learning_tests"

if command -v node >/dev/null 2>&1; then
  (cd "$task_dir" && node tests/learning_ui_tests.js && node tests/dashboard_ui_tests.js && node tests/energy_ui_tests.js)
fi
# Golden record from the v1 codec using synthetic inputs, independent of production code.
python3 - "$task_dir" <<'PYTHON'
from pathlib import Path
import sys
root = Path(sys.argv[1])
record = bytes.fromhex((root / "tests/fixtures/energy-v1.hex").read_text())
(root / "build-tests/energy-v1-fixture.bin").write_bytes(record)
PYTHON
"${CXX:-clang++}" -std=c++17 -Wall -Wextra -Wpedantic -Werror \
  -fsanitize=address,undefined -fno-omit-frame-pointer -g \
  -I "$task_dir/firmware/shelly_bootstrap" \
  "$task_dir/tests/long_energy_tests.cpp" "$task_dir/firmware/shelly_bootstrap/EnergyModel.cpp" \
  -o "$task_dir/build-tests/long_energy_tests"
"$task_dir/build-tests/long_energy_tests" "$task_dir/build-tests/energy-v1-fixture.bin"
"${CXX:-clang++}" -std=c++17 -Wall -Wextra -Wpedantic -Werror \
  -I "$task_dir/firmware/shelly_bootstrap" "$task_dir/tests/ha_schema_tests.cpp" \
  -o "$task_dir/build-tests/ha_schema_tests"
"$task_dir/build-tests/ha_schema_tests"

"${CXX:-clang++}" -std=c++17 -Wall -Wextra -Wpedantic -Werror \
  -fsanitize=address,undefined -fno-omit-frame-pointer -g \
  -I "$task_dir/firmware/shelly_bootstrap" "$task_dir/tests/comfort_tests.cpp" \
  -o "$task_dir/build-tests/comfort_tests"
"$task_dir/build-tests/comfort_tests"
"${CXX:-clang++}" -std=c++17 -Wall -Wextra -Wpedantic -Werror \
  -fsanitize=address,undefined -fno-omit-frame-pointer -g \
  -I "$task_dir/firmware/shelly_bootstrap" "$task_dir/tests/adaptive_tests.cpp" \
  "$task_dir/firmware/shelly_bootstrap/SupplyLearning.cpp" "$task_dir/firmware/shelly_bootstrap/TemperatureService.cpp" \
  -o "$task_dir/build-tests/adaptive_tests"
"$task_dir/build-tests/adaptive_tests"
"${CXX:-clang++}" -std=c++17 -Wall -Wextra -Wpedantic -Werror \
  -fsanitize=address,undefined -fno-omit-frame-pointer -g \
  -I "$task_dir/firmware/shelly_bootstrap" "$task_dir/tests/review_tests.cpp" \
  "$task_dir/firmware/shelly_bootstrap/SupplyLearning.cpp" \
  "$task_dir/firmware/shelly_bootstrap/TemperatureService.cpp" \
  -o "$task_dir/build-tests/review_tests"
"$task_dir/build-tests/review_tests"

"${CXX:-clang++}" -std=c++17 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined -g \
  -I "$task_dir/firmware/shelly_bootstrap" "$task_dir/tests/hygiene_tests.cpp" \
  "$task_dir/firmware/shelly_bootstrap/ControllerCore.cpp" \
  "$task_dir/firmware/shelly_bootstrap/TemperatureService.cpp" \
  -o "$task_dir/build-tests/hygiene_tests"
"$task_dir/build-tests/hygiene_tests"

"${CXX:-clang++}" -std=c++17 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined \
  -I "$task_dir/firmware/shelly_bootstrap" "$task_dir/tests/release_tests.cpp" \
  -o "$task_dir/build-tests/release_tests"
"$task_dir/build-tests/release_tests"
if [ -z "${MBEDTLS_PREFIX:-}" ] && [ -f "$task_dir/build-tests/mbed/usr/include/mbedtls/pk.h" ] && [ -f "$task_dir/build-tests/mbed/usr/include/cjson/cJSON.h" ]; then
  export MBEDTLS_PREFIX="$task_dir/build-tests/mbed/usr"
elif [ -z "${MBEDTLS_PREFIX:-}" ] && [ -f /usr/include/mbedtls/pk.h ] && [ -f /usr/include/cjson/cJSON.h ]; then
  export MBEDTLS_PREFIX=/usr
fi
"${RELEASE_PYTHON:-python3}" "$task_dir/tests/test_release.py"
