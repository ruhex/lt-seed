#!/usr/bin/env bash
set -euo pipefail

# Build lt-seed in Release mode with LTO + -march=native on Linux VM.
# Debian/Ubuntu prerequisites:
#   sudo apt update && sudo apt install -y build-essential cmake ninja-build git libboost-dev libssl-dev

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ROOT_DIR}/build/linux-vm-release"

cmake --preset linux-vm-release -S "${ROOT_DIR}"
cmake --build "${BUILD_DIR}" --parallel "$(nproc)"

echo ""
echo "Built binary: ${BUILD_DIR}/lt-seed"
ls -lh "${BUILD_DIR}/lt-seed"
