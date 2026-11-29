# Surround BT

Convierte 2 a 4 parlantes Bluetooth en sonido envolvente real en **macOS y Windows** — sin cables, sin terminal y sin instalar BlackHole ni VB-Cable.

| Modo Claro | Modo Oscuro |
| :---: | :---: |
| ![Surround BT Modo Claro](assets/surround-light.png) | ![Surround BT Modo Oscuro](assets/surround-dark.png) |

---

## Descargar

| Sistema | Descarga directa | Audio del sistema (Netflix, Spotify, YouTube) |
| --- | --- | --- |
| **macOS** (Apple Silicon · macOS 12+) | **[Surround-BT.dmg](https://github.com/danielmatzenj-png/surround-bt/releases/latest/download/Surround-BT.dmg)** | Driver virtual `Surround BT Audio` incluido en 1 clic (sin BlackHole) |
| **Windows 10 / 11** (64-bit) | **[Surround-BT-Windows-Setup.exe](https://github.com/danielmatzenj-png/surround-bt/releases/latest/download/Surround-BT-Windows-Setup.exe)** · [Portable .zip](https://github.com/danielmatzenj-png/surround-bt/releases/latest/download/Surround-BT-Windows-Portable.zip) | Captura nativa WASAPI Loopback integrada (sin drivers extra) |

### Instalación en 3 pasos

**En macOS:**
1. Abre `Surround-BT.dmg` y arrastra **Surround BT** a **Aplicaciones**.
2. Ábrela desde Aplicaciones. Si macOS muestra aviso de desarrollador no verificado: **Ajustes del Sistema → Privacidad y seguridad → Abrir igualmente**.
3. Sigue el asistente de 3 minutos (conectar parlantes, ubicar en sala y calibrar con el micrófono).

**En Windows:**
1. Ejecuta `Surround-BT-Windows-Setup.exe` (o descomprime el `.zip` portable y abre `Surround BT.exe`).
2. Si Windows SmartScreen muestra aviso, haz clic en **Más información → Ejecutar de todas formas**.
3. Sigue el asistente de 3 minutos; el audio del sistema funciona directo vía WASAPI Loopback.

---

## Qué hace

- **Sincronía automática por reloj:** compensa retraso y deriva Bluetooth entre marcas distintas (`±1 ms`).
- **Calibración acústica con micrófono:** iguala volumen, retraso y tono en 25 bandas (FIR de fase lineal).
- **Audio del sistema integrado:** driver CoreAudio propio (`Surround BT Audio`, licencia MIT) en macOS y WASAPI Loopback nativo en Windows.
- **Sala 3D y Plano 2D:** arrastra tus parlantes y tu asiento; sugiere mejores ubicaciones según tu sala.
- **Fuentes:** audio del sistema en vivo, archivos 5.1/7.1 o estéreo con sincronización de video, prueba de canales y objeto 3D interactivo.
- **Control desde el móvil:** código QR en la misma Wi-Fi, sin instalar nada en el teléfono.

---

## Compilar desde código

```bash
# macOS (.app y .dmg con driver incluido)
./packaging/build.sh
```

```powershell
# Windows (Setup .exe y Portable .zip)
.\packaging\windows\build.ps1
```

<details>
<summary>Ejecución en desarrollo (CLI)</summary>

```bash
python3 -m sbt ui                 # interfaz local en http://localhost:8890
python3 -m sbt devices            # listar dispositivos de audio
python3 -m sbt init "Parlante A" "Parlante B"
python3 -m sbt calibrate          # calibración acústica con micrófono
python3 -m sbt live               # capturar audio del sistema
```

</details>

## Licencia

MIT. Incluye [three.js](https://threejs.org), PortAudio, NumPy, SciPy y FFmpeg vía `imageio-ffmpeg`.
