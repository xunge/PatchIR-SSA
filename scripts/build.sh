#!/bin/bash
set -eu
cd "$(dirname "$0")/.."
cmake -S . -B "${1:-build}" -G Ninja -DCMAKE_CXX_COMPILER=clang++-18 -DLLVM_DIR="$(llvm-config-18 --cmakedir)" -DCMAKE_BUILD_TYPE=Release
cmake --build "${1:-build}"
