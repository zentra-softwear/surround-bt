#!/bin/zsh
# Arma «Surround BT.app» y «Surround BT.dmg» en packaging/out/. Uso: ./packaging/build.sh
set -e
cd "$(dirname "$0")/.."
ROOT=$PWD
OUT=$ROOT/packaging/out
rm -rf "$OUT" "$ROOT/packaging/build/dist" "$ROOT/packaging/build/work" "$ROOT/packaging/build/dmg" "$ROOT/packaging/build/tmp.dmg"
mkdir -p "$OUT" "$ROOT/packaging/build"

# Entorno limpio: solo lo que la app usa (si no, PyInstaller arrastra todo lo instalado en la Mac).
VENV="$ROOT/packaging/.venv"
if [ ! -x "$VENV/bin/python" ]; then
  echo "0/5 Entorno limpio…"
  python3 -m venv "$VENV"
  "$VENV/bin/pip" install -q --upgrade pip
  "$VENV/bin/pip" install -q numpy scipy sounddevice soundfile imageio-ffmpeg "qrcode[pil]" pyinstaller
fi
PY="$VENV/bin/python"

ARCH=$(uname -m)
TARGET="${ARCH}-apple-macos12.0"

# Herramienta de reconexión Bluetooth (no se versiona el binario)
swiftc -O -target "$TARGET" "$ROOT/bin/btconnect.swift" -o "$ROOT/bin/btconnect" -framework IOBluetooth

echo "1/6 Driver de audio virtual (SurroundBTAudio.driver)…"
DRV="$ROOT/packaging/build/SurroundBTAudio.driver"
rm -rf "$DRV"
mkdir -p "$DRV/Contents/MacOS"
clang -O2 -Wall -Wextra -Werror -bundle -target "$TARGET" \
  "$ROOT/driver/SurroundBTAudio.c" \
  -o "$DRV/Contents/MacOS/SurroundBTAudio" \
  -framework CoreAudio -framework CoreFoundation
cp "$ROOT/driver/Info.plist" "$DRV/Contents/Info.plist"
codesign --force --sign - "$DRV" >/dev/null 2>&1

echo "2/6 Motor (PyInstaller)…"
"$PY" -m PyInstaller --noconfirm --log-level WARN --onedir --name sbt-server \
  --distpath "$ROOT/packaging/build/dist" --workpath "$ROOT/packaging/build/work" --specpath "$ROOT/packaging/build" \
  --paths "$ROOT" \
  --add-data "$ROOT/ui:ui" --add-binary "$ROOT/bin/btconnect:bin" \
  --collect-all imageio_ffmpeg --collect-all _sounddevice_data --collect-submodules sbt \
  --hidden-import qrcode --hidden-import qrcode.image.pil --hidden-import PIL.Image \
  --hidden-import scipy.signal --hidden-import scipy.special._cdflib \
  --exclude-module tkinter --exclude-module matplotlib --exclude-module IPython \
  --exclude-module setuptools --exclude-module pip --exclude-module wheel \
  "$ROOT/packaging/server_main.py"

echo "3/6 App nativa (Swift)…"
APP="$OUT/Surround BT.app"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources/driver"
swiftc -O -target "$TARGET" "$ROOT/packaging/SurroundBT.swift" -o "$APP/Contents/MacOS/SurroundBT"
cp "$ROOT/packaging/Info.plist" "$APP/Contents/Info.plist"
cp -R "$ROOT/packaging/build/dist/sbt-server" "$APP/Contents/Resources/server"
find "$APP/Contents/Resources/server" \( -name "RECORD" -o -name "direct_url.json" \) -delete
cp -R "$DRV" "$APP/Contents/Resources/driver/SurroundBTAudio.driver"

echo "4/6 Ícono…"
ICONSET="$ROOT/packaging/build/AppIcon.iconset"
rm -rf "$ICONSET"
mkdir -p "$ICONSET"
for s in 16 32 128 256 512; do
  sips -z $s $s "$ROOT/ui/icon-512.png" --out "$ICONSET/icon_${s}x${s}.png" >/dev/null
  d=$((s*2)); sips -z $d $d "$ROOT/ui/icon-512.png" --out "$ICONSET/icon_${s}x${s}@2x.png" >/dev/null
done
iconutil -c icns "$ICONSET" -o "$APP/Contents/Resources/AppIcon.icns"

echo "5/6 Firma local (ad hoc)…"
codesign --force --deep --sign - "$APP" >/dev/null 2>&1

echo "6/6 Imagen de disco (DMG)…"
STAGE="$ROOT/packaging/build/dmg"
mkdir -p "$STAGE/.background"
cp -R "$APP" "$STAGE/"
ln -s /Applications "$STAGE/Aplicaciones"
cp "$ROOT/packaging/LEEME.txt" "$STAGE/LÉEME.txt"

# Fondo limpio del instalador DMG (640x400)
"$PY" - "$STAGE/.background/bg.png" <<'PY'
import sys
from PIL import Image, ImageDraw, ImageFont

W, H = 640, 400
img = Image.new("RGB", (W, H), (242, 243, 247))
d = ImageDraw.Draw(img)

# Sutil degradado superior
for y in range(H):
    t = y / H
    r = int(246 - t * 8)
    g = int(247 - t * 8)
    b = int(251 - t * 7)
    d.line([(0, y), (W, y)], fill=(r, g, b))

# Tarjeta interior sutil
d.rounded_rectangle([24, 22, W - 24, H - 22], radius=22, fill=(255, 255, 255), outline=(226, 229, 237), width=2)

# Flecha central elegante entre Surround BT.app (x=175) y Aplicaciones (x=465)
ay = 188
d.line([(268, ay), (372, ay)], fill=(0, 98, 204), width=5)
d.polygon([(382, ay), (362, ay - 12), (362, ay + 12)], fill=(0, 98, 204))

def load_font(size):
    for p in ("/System/Library/Fonts/SFNS.ttf", "/System/Library/Fonts/Helvetica.ttc", "/System/Library/Fonts/Supplemental/Arial.ttf"):
        try:
            return ImageFont.truetype(p, size)
        except Exception:
            pass
    return ImageFont.load_default()

f_title = load_font(22)
f_sub = load_font(13)
title = "Arrastra Surround BT a Aplicaciones"
sub = "Abre la app directamente · Sin terminal ni servidores"
tw = d.textlength(title, font=f_title)
sw = d.textlength(sub, font=f_sub)
d.text(((W - tw) / 2, 46), title, fill=(17, 19, 24), font=f_title)
d.text(((W - sw) / 2, 78), sub, fill=(82, 82, 91), font=f_sub)

img.save(sys.argv[1], "PNG")
PY

# Crear DMG temporal editable para configurar la vista de Finder
TMP_DMG="$ROOT/packaging/build/tmp.dmg"
hdiutil create -quiet -volname "Surround BT" -srcfolder "$STAGE" -ov -format UDRW "$TMP_DMG"
MOUNT_DIR="/Volumes/Surround BT"
if [ -d "$MOUNT_DIR" ]; then hdiutil detach "$MOUNT_DIR" -force >/dev/null 2>&1 || true; fi
hdiutil attach -quiet -readwrite -noverify -noautoopen "$TMP_DMG"

# Configurar ventana limpia en Finder (si hay sesión gráfica activa)
osascript <<'EOF' >/dev/null 2>&1 || true
tell application "Finder"
  tell disk "Surround BT"
    open
    set current view of container window to icon view
    set toolbar visible of container window to false
    set statusbar visible of container window to false
    set the bounds of container window to {180, 140, 820, 540}
    set viewOptions to the icon view options of container window
    set arrangement of viewOptions to not arranged
    set icon size of viewOptions to 96
    set background picture of viewOptions to file ".background:bg.png"
    set position of item "Surround BT.app" of container window to {175, 190}
    set position of item "Aplicaciones" of container window to {465, 190}
    set position of item "LÉEME.txt" of container window to {320, 325}
    close
    open
    update without registering applications
    delay 1
    close
  end tell
end tell
EOF

sync
hdiutil detach "$MOUNT_DIR" -quiet || hdiutil detach "$MOUNT_DIR" -force -quiet || true
hdiutil convert -quiet "$TMP_DMG" -format UDZO -imagekey zlib-level=9 -o "$OUT/Surround BT.dmg"
rm -f "$TMP_DMG"

du -sh "$APP" "$OUT/Surround BT.dmg"
echo "Listo: $OUT"
