#!/usr/bin/env bash
# Builds the reference trace tools (Geargrafx) into tools/reference_trace/build/Release/ (macOS, Linux).
# The counterpart of build.ps1. Needs cmake and ninja in PATH, and reference/Geargrafx (docs/hardware/INDEX.md).
set -euo pipefail
dir="$(cd "$(dirname "$0")" && pwd)"
command -v cmake >/dev/null || { echo "cmake not found in PATH" >&2; exit 1; }
command -v ninja >/dev/null || { echo "ninja not found in PATH (Ninja Multi-Config generator)" >&2; exit 1; }
if [ ! -f "$dir/build/CMakeCache.txt" ]; then
    cmake -S "$dir" -B "$dir/build" -G "Ninja Multi-Config" || { echo "CMake configure failed" >&2; exit 1; }
fi
cmake --build "$dir/build" --config Release --parallel || { echo "Build failed" >&2; exit 1; }
