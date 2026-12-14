#!/usr/bin/env bash
# Gera o programa do PC: dist/PSPCast/PSPCast.exe (sem terminal, com icone).
# Uso: bash build_pc.sh
set -euo pipefail
cd "$(dirname "$0")"
PY="${PY:-.venv/Scripts/python}"   # no CI: PY=python

$PY tools/make_icon.py >/dev/null
$PY -m PyInstaller --noconfirm --clean --log-level WARN \
    --name PSPCast --windowed --icon assets/pspcast.ico \
    --paths pc \
    --add-data "assets;assets" \
    --collect-all _sounddevice_data \
    --distpath dist --workpath build \
    pc/launcher.py

echo "OK -> dist/PSPCast/PSPCast.exe"
