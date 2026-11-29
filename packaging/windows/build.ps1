# Arma Surround BT para Windows (Setup .exe + Portable .zip) en packaging\out\.
# Uso en PowerShell: .\packaging\windows\build.ps1
$ErrorActionPreference = "Stop"

$Root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
Set-Location $Root

$Out = Join-Path $Root "packaging\out"
$Build = Join-Path $Root "packaging\build"
$Venv = Join-Path $Root "packaging\.venv-win"

Remove-Item -Recurse -Force -ErrorAction SilentlyContinue $Out, (Join-Path $Build "dist"), (Join-Path $Build "work")
New-Item -ItemType Directory -Force -Path $Out, $Build | Out-Null

$Py = Join-Path $Venv "Scripts\python.exe"
if (-not (Test-Path $Py)) {
    Write-Host "0/4 Entorno limpio Windows..."
    python -m venv $Venv
    & $Py -m pip install -q --upgrade pip
    & $Py -m pip install -q numpy scipy sounddevice soundfile imageio-ffmpeg "qrcode[pil]" pyaudiowpatch pywebview pyinstaller
}

Write-Host "1/4 Icono .ico..."
$Ico = Join-Path $Build "SurroundBT.ico"
$IconSrc = Join-Path $Root "ui\icon-512.png"
& $Py -c "from PIL import Image; im = Image.open(r'$IconSrc'); im.save(r'$Ico', format='ICO', sizes=[(16,16),(32,32),(48,48),(64,64),(128,128),(256,256)])"

Write-Host "2/4 Compilando Surround BT.exe (PyInstaller)..."
& $Py -m PyInstaller --noconfirm --log-level WARN --onedir --windowed `
    --name "Surround BT" `
    --icon "$Ico" `
    --distpath (Join-Path $Build "dist") `
    --workpath (Join-Path $Build "work") `
    --specpath "$Build" `
    --paths "$Root" `
    --add-data "$Root\ui;ui" `
    --collect-all imageio_ffmpeg `
    --collect-all _sounddevice_data `
    --collect-all pyaudiowpatch `
    --collect-all webview `
    --collect-submodules sbt `
    --hidden-import qrcode --hidden-import qrcode.image.pil --hidden-import PIL.Image `
    --hidden-import scipy.signal --hidden-import scipy.special._cdflib `
    --exclude-module tkinter --exclude-module matplotlib --exclude-module IPython `
    --exclude-module setuptools --exclude-module pip --exclude-module wheel `
    (Join-Path $Root "packaging\windows\app_windows.py")

# Limpiar metadatos con rutas del equipo de compilacion
$DistApp = Join-Path $Build "dist\Surround BT"
Get-ChildItem -Path $DistApp -Recurse -Include "RECORD","direct_url.json" -ErrorAction SilentlyContinue | Remove-Item -Force

Write-Host "3/4 Paquete portable (.zip)..."
$ZipOut = Join-Path $Out "Surround-BT-Windows-Portable.zip"
Compress-Archive -Path "$DistApp\*" -DestinationPath $ZipOut -Force

Write-Host "4/4 Instalador Windows (Inno Setup)..."
$IsccPath = $null
$IsccCmd = Get-Command iscc -ErrorAction SilentlyContinue
if ($IsccCmd) {
    $IsccPath = $IsccCmd.Source
} elseif (Test-Path "C:\Program Files (x86)\Inno Setup 6\ISCC.exe") {
    $IsccPath = "C:\Program Files (x86)\Inno Setup 6\ISCC.exe"
}
if ($IsccPath) {
    & $IsccPath (Join-Path $Root "packaging\windows\installer.iss")
} else {
    Write-Warning "Inno Setup (iscc) no encontrado; se genero solo Surround-BT-Windows-Portable.zip."
}

Get-ChildItem $Out | Format-Table Name, @{n="MB";e={[math]::Round($_.Length/1MB, 1)}}
Write-Host "Listo: $Out"
