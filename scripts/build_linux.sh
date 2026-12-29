#!/usr/bin/env bash
set -euo pipefail

# UnicornEngine Linux (Ubuntu 22.04 / 24.04) build & test helper
# Prerequisites:
#   sudo apt-get update && sudo apt-get install -y \
#     build-essential ninja-build cmake python3 \
#     libsdl2-dev libglm-dev libvulkan-dev vulkan-validationlayers \
#     spirv-tools libspirv-cross-c-shared-dev zenity
#   Plus LunarG Vulkan SDK (or dxc + slangc + volk + vma headers in VULKAN_SDK).

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-${ROOT_DIR}/build-linux}"
BUILD_TYPE="${BUILD_TYPE:-RelWithDebInfo}"

echo "[UnicornEngine] Root: ${ROOT_DIR}"
echo "[UnicornEngine] Build Dir: ${BUILD_DIR} (${BUILD_TYPE})"

python3 "${ROOT_DIR}/scripts/tools/check_shader_contracts.py"

cmake -S "${ROOT_DIR}" -B "${BUILD_DIR}" -G Ninja \
    -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" \
    -DUNICORN_BUILD_TESTS=ON \
    -DUNICORN_ENABLE_VALIDATION=ON

cmake --build "${BUILD_DIR}" --parallel

ctest --test-dir "${BUILD_DIR}" --output-on-failure

echo "[UnicornEngine] Linux build & unit tests completed."
