#!/usr/bin/env bash
# Compila o plugin no container pspdev. Uso: bash build_psp.sh [clean]
set -euo pipefail
ROOT="$(cd "$(dirname "$0")" && pwd -W 2>/dev/null || pwd)"
TARGET="${1:-}"
MSYS_NO_PATHCONV=1 docker run --rm -v "$ROOT:/src" -w /src/psp pspdev/pspdev:latest make $TARGET
if [ -z "$TARGET" ]; then
    mkdir -p "$ROOT/dist/SEPLUGINS"
    cp "$ROOT/psp/pspcast.prx" "$ROOT/dist/SEPLUGINS/"
    echo "OK -> dist/SEPLUGINS/pspcast.prx"
fi
