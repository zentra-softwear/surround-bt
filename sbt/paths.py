"""Dónde vive cada cosa. La configuración del usuario va en la carpeta estándar del sistema operativo
(macOS: ~/Library/Application Support/Surround BT; Windows: %APPDATA%\\Surround BT)."""
from __future__ import annotations

import os
import shutil
import sys
from pathlib import Path

# Recursos (interfaz, íconos, ayudantes): junto al código, o dentro del paquete compilado.
if getattr(sys, "frozen", False):
    RES = Path(getattr(sys, "_MEIPASS", Path(sys.executable).parent))
else:
    RES = Path(__file__).resolve().parent.parent

UI = RES / "ui"
BIN = RES / "bin"
DRIVER = (
    Path(sys.executable).resolve().parent.parent / "driver" / "SurroundBTAudio.driver"
    if getattr(sys, "frozen", False)
    else RES / "packaging" / "build" / "SurroundBTAudio.driver"
)

if sys.platform == "darwin":
    DATA = Path.home() / "Library" / "Application Support" / "Surround BT"
elif sys.platform == "win32":
    DATA = Path(os.environ.get("APPDATA") or (Path.home() / "AppData" / "Roaming")) / "Surround BT"
else:
    DATA = Path(os.environ.get("XDG_CONFIG_HOME") or (Path.home() / ".config")) / "surround-bt"

DATA.mkdir(parents=True, exist_ok=True)
CONFIG = DATA / "config.json"
PROFILES = DATA / "profiles"

# Migración: si había configuración junto al código (versión de desarrollo), se trae una sola vez.
_old = RES / "config.json"
if not CONFIG.exists() and _old.exists():
    shutil.copy(_old, CONFIG)
    if (RES / "profiles").exists() and not PROFILES.exists():
        shutil.copytree(RES / "profiles", PROFILES)
