#!/usr/bin/env bash
set -euo pipefail

# Always build from the directory containing this script.
SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

CXX="${CXX:-g++}"

if ! command -v "$CXX" >/dev/null 2>&1; then
    printf 'ERROR: %s not found on PATH. Install MinGW-w64 and add its bin directory to PATH.\n' "$CXX" >&2
    exit 1
fi

printf 'Building mfmp4.exe with %s...\n' "$CXX"

"$CXX" \
    -std=c++17 \
    -O2 \
    -Wall \
    -Wextra \
    -municode \
    mf_mp4_encoder.cpp \
    -o mfmp4.exe \
    -lmfplat \
    -lmf \
    -lmfuuid \
    -lshlwapi \
    -lole32 \
    -lpropsys \
    -luuid

printf 'Built successfully: %s/mfmp4.exe\n' "$SCRIPT_DIR"
