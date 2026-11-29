"""App nativa de Windows para Surround BT:
Arranca el motor interno sin consola ni servidor manual y abre una ventana nativa (Edge WebView2)."""
from __future__ import annotations

import os
import socket
import sys
import threading
import time
import urllib.request
import webbrowser
from pathlib import Path

from sbt import server as sbt_server


def _port_open(port: int) -> bool:
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.settimeout(0.25)
    try:
        return s.connect_ex(("127.0.0.1", port)) == 0
    finally:
        s.close()


def _is_surround_running(port: int) -> bool:
    if not _port_open(port):
        return False
    try:
        with urllib.request.urlopen(f"http://127.0.0.1:{port}/api/state", timeout=0.6) as r:
            return r.status == 200 and b'"speakers"' in r.read()
    except Exception:
        return False


def _find_free_port(start: int = 8890) -> int:
    for p in range(start, start + 30):
        if not _port_open(p):
            return p
    return start


class _WinAPI:
    def __init__(self):
        self.window = None

    def pick_file(self) -> str:
        if self.window is None:
            return ""
        import webview
        file_types = (
            "Audio y video (*.mp4;*.mkv;*.mov;*.m4v;*.webm;*.avi;*.mp3;*.m4a;*.flac;*.wav;*.aac;*.ogg;*.ac3)",
            "Todos los archivos (*.*)",
        )
        res = self.window.create_file_dialog(webview.OPEN_DIALOG, allow_multiple=False, file_types=file_types)
        if res and len(res) > 0:
            return str(res[0])
        return ""


def _setup_logging():
    log_dir = Path(os.environ.get("LOCALAPPDATA") or Path.home()) / "Surround BT"
    log_dir.mkdir(parents=True, exist_ok=True)
    log_file = log_dir / "SurroundBT.log"
    try:
        fh = open(log_file, "w", encoding="utf-8", buffering=1)
        sys.stdout = fh
        sys.stderr = fh
    except Exception:
        pass


def main():
    if getattr(sys, "frozen", False):
        _setup_logging()

    reused = _is_surround_running(8890)
    port = 8890 if reused else _find_free_port(8890)

    if not reused:
        t = threading.Thread(target=sbt_server.serve, kwargs={"host": "0.0.0.0", "port": port}, daemon=True)
        t.start()
        for _ in range(120):
            if _port_open(port):
                break
            time.sleep(0.1)

    url = f"http://127.0.0.1:{port}/"
    try:
        import webview

        api = _WinAPI()
        win = webview.create_window(
            "Surround BT",
            url,
            width=1240,
            height=860,
            min_size=(400, 580),
            background_color="#0a0a0e",
            js_api=api,
        )
        api.window = win

        def _on_loaded():
            try:
                win.evaluate_js("document.documentElement.classList.add('win-app');")
            except Exception:
                pass

        win.events.loaded += _on_loaded
        webview.start(gui="edgechromium")
    except Exception:
        # Respaldo automático si Edge WebView2 no está presente en el equipo.
        webbrowser.open(url)
        try:
            while True:
                time.sleep(1.0)
        except KeyboardInterrupt:
            pass
    finally:
        if not reused and getattr(sbt_server, "CTRL", None) is not None:
            try:
                sbt_server.CTRL.shutdown()
            except Exception:
                pass
        os._exit(0)


if __name__ == "__main__":
    main()
