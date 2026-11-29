"""Capa de dispositivos de audio del sistema:
- macOS: CoreAudio directo vía ctypes (lectura en vivo, volumen de hardware y driver virtual).
- Windows: PortAudio WASAPI + captura nativa WASAPI Loopback (sin instalar BlackHole ni VB-Cable)."""
from __future__ import annotations

import sys
from pathlib import Path

WIN_LOOPBACK_NAME = "Audio del sistema (Windows WASAPI)"

if sys.platform == "darwin":
    import ctypes
    import ctypes.util

    _ca = ctypes.cdll.LoadLibrary(ctypes.util.find_library("CoreAudio"))
    _cf = ctypes.cdll.LoadLibrary(ctypes.util.find_library("CoreFoundation"))

    def _fourcc(s: str) -> int:
        return int.from_bytes(s.encode(), "big")

    class _Addr(ctypes.Structure):
        _fields_ = [("selector", ctypes.c_uint32), ("scope", ctypes.c_uint32), ("element", ctypes.c_uint32)]

    SYSTEM = 1
    GLOBAL, OUTPUT, INPUT = _fourcc("glob"), _fourcc("outp"), _fourcc("inpt")
    DEVICES, NAME, VOLUME = _fourcc("dev#"), _fourcc("lnam"), _fourcc("volm")
    STREAMS = _fourcc("stm#")
    TRANSPORT = _fourcc("tran")
    _KINDS = {_fourcc("blue"): "bluetooth", _fourcc("blea"): "bluetooth", _fourcc("bltn"): "builtin",
              _fourcc("virt"): "virtual", _fourcc("usb "): "usb", _fourcc("airp"): "airplay",
              _fourcc("hdmi"): "hdmi", _fourcc("dprt"): "displayport", _fourcc("aggr"): "aggregate"}

    _ca.AudioObjectGetPropertyDataSize.argtypes = [ctypes.c_uint32, ctypes.POINTER(_Addr), ctypes.c_uint32,
                                                   ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint32)]
    _ca.AudioObjectGetPropertyData.argtypes = [ctypes.c_uint32, ctypes.POINTER(_Addr), ctypes.c_uint32,
                                               ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint32), ctypes.c_void_p]
    _ca.AudioObjectSetPropertyData.argtypes = [ctypes.c_uint32, ctypes.POINTER(_Addr), ctypes.c_uint32,
                                               ctypes.c_void_p, ctypes.c_uint32, ctypes.c_void_p]
    _ca.AudioObjectHasProperty.argtypes = [ctypes.c_uint32, ctypes.POINTER(_Addr)]
    _ca.AudioObjectHasProperty.restype = ctypes.c_bool
    _cf.CFStringGetCString.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_long, ctypes.c_uint32]
    _cf.CFRelease.argtypes = [ctypes.c_void_p]

    def _devices() -> list:
        addr = _Addr(DEVICES, GLOBAL, 0)
        size = ctypes.c_uint32(0)
        _ca.AudioObjectGetPropertyDataSize(SYSTEM, ctypes.byref(addr), 0, None, ctypes.byref(size))
        n = size.value // 4
        ids = (ctypes.c_uint32 * n)()
        _ca.AudioObjectGetPropertyData(SYSTEM, ctypes.byref(addr), 0, None, ctypes.byref(size), ids)
        return list(ids)

    def _name(dev: int) -> str:
        addr = _Addr(NAME, GLOBAL, 0)
        ref = ctypes.c_void_p()
        size = ctypes.c_uint32(ctypes.sizeof(ref))
        if _ca.AudioObjectGetPropertyData(dev, ctypes.byref(addr), 0, None, ctypes.byref(size), ctypes.byref(ref)):
            return ""
        buf = ctypes.create_string_buffer(256)
        _cf.CFStringGetCString(ref, buf, 256, 0x08000100)  # UTF-8
        _cf.CFRelease(ref)
        return buf.value.decode("utf-8", "replace")

    def _has_output(dev: int) -> bool:
        addr = _Addr(STREAMS, OUTPUT, 0)
        size = ctypes.c_uint32(0)
        _ca.AudioObjectGetPropertyDataSize(dev, ctypes.byref(addr), 0, None, ctypes.byref(size))
        return size.value > 0

    def _has_input(dev: int) -> bool:
        addr = _Addr(STREAMS, INPUT, 0)
        size = ctypes.c_uint32(0)
        _ca.AudioObjectGetPropertyDataSize(dev, ctypes.byref(addr), 0, None, ctypes.byref(size))
        return size.value > 0

    def _find(name: str):
        for d in _devices():
            if _name(d) == name and _has_output(d):
                return d
        return None

    def _elements(dev: int) -> list:
        for elems in ([0], [1, 2]):
            if all(_ca.AudioObjectHasProperty(dev, ctypes.byref(_Addr(VOLUME, OUTPUT, e))) for e in elems):
                return elems
        return []

    def get_volume(name: str):
        dev = _find(name)
        if dev is None:
            return None
        vals = []
        for e in _elements(dev):
            v = ctypes.c_float()
            size = ctypes.c_uint32(4)
            if not _ca.AudioObjectGetPropertyData(dev, ctypes.byref(_Addr(VOLUME, OUTPUT, e)), 0, None,
                                                  ctypes.byref(size), ctypes.byref(v)):
                vals.append(v.value)
        return sum(vals) / len(vals) if vals else None

    def set_volume(name: str, value: float) -> bool:
        dev = _find(name)
        if dev is None:
            return False
        ok = False
        for e in _elements(dev):
            v = ctypes.c_float(max(0.0, min(1.0, value)))
            ok |= _ca.AudioObjectSetPropertyData(dev, ctypes.byref(_Addr(VOLUME, OUTPUT, e)), 0, None, 4,
                                                 ctypes.byref(v)) == 0
        return ok

    def default_output_name() -> str:
        addr = _Addr(_fourcc("dOut"), GLOBAL, 0)
        dev = ctypes.c_uint32(0)
        size = ctypes.c_uint32(4)
        _ca.AudioObjectGetPropertyData(SYSTEM, ctypes.byref(addr), 0, None, ctypes.byref(size), ctypes.byref(dev))
        return _name(dev.value)

    def default_input_name() -> str:
        addr = _Addr(_fourcc("dIn "), GLOBAL, 0)
        dev = ctypes.c_uint32(0)
        size = ctypes.c_uint32(4)
        _ca.AudioObjectGetPropertyData(SYSTEM, ctypes.byref(addr), 0, None, ctypes.byref(size), ctypes.byref(dev))
        return _name(dev.value)

    def use_builtin_mic(speaker_names) -> str | None:
        cur = default_input_name()
        if not any(n and n.lower() in cur.lower() for n in speaker_names):
            return None
        want = preferred_mic()
        for d in _devices():
            name = _name(d)
            if _has_input(d) and name == want:
                dev = ctypes.c_uint32(d)
                _ca.AudioObjectSetPropertyData(SYSTEM, ctypes.byref(_Addr(_fourcc("dIn "), GLOBAL, 0)), 0, None, 4,
                                               ctypes.byref(dev))
                return f"{cur} → {name}"
        return None

    def output_ids(names) -> dict:
        out = {}
        devs = [(d, _name(d)) for d in _devices()]
        for n in names:
            out[n] = next((d for d, nm in devs if nm == n and _has_output(d)), None)
        return out

    def _transport(dev: int) -> str:
        v = ctypes.c_uint32(0)
        size = ctypes.c_uint32(4)
        if _ca.AudioObjectGetPropertyData(dev, ctypes.byref(_Addr(TRANSPORT, GLOBAL, 0)), 0, None,
                                          ctypes.byref(size), ctypes.byref(v)):
            return "unknown"
        return _KINDS.get(v.value, "unknown")

    def list_devices() -> list:
        out = []
        for d in _devices():
            out.append({"name": _name(d), "kind": _transport(d), "output": _has_output(d), "input": _has_input(d)})
        return out

    def preferred_mic() -> str | None:
        devs = [d for d in list_devices() if d["input"]]
        for kind in ("builtin", "usb", "unknown"):
            for d in devs:
                if d["kind"] == kind:
                    return d["name"]
        return None

    def loopback_name() -> str | None:
        virtuals = [d["name"] for d in list_devices() if d["kind"] == "virtual" and d["input"] and d["output"]]
        for preferred in ("Surround BT Audio", "BlackHole"):
            for name in virtuals:
                if preferred.lower() in name.lower():
                    return name
        return virtuals[0] if virtuals else None

    def driver_installed() -> bool:
        return Path("/Library/Audio/Plug-Ins/HAL/SurroundBTAudio.driver").is_dir()

    def set_default_output(name: str) -> bool:
        for d in _devices():
            if _name(d) == name and _has_output(d):
                dev = ctypes.c_uint32(d)
                return _ca.AudioObjectSetPropertyData(SYSTEM, ctypes.byref(_Addr(_fourcc("dOut"), GLOBAL, 0)), 0,
                                                      None, 4, ctypes.byref(dev)) == 0
        return False

else:
    # ---- Windows (WASAPI) y otros sistemas vía sounddevice ----
    import sounddevice as sd

    def _wasapi_index() -> int | None:
        try:
            for i, api in enumerate(sd.query_hostapis()):
                if "wasapi" in api.get("name", "").lower():
                    return i
        except Exception:
            pass
        return None

    def _has_wasapi_loopback() -> bool:
        if sys.platform != "win32":
            return False
        try:
            import pyaudiowpatch  # noqa: F401
            return True
        except Exception:
            return False

    def _classify_win_device(name: str) -> str:
        low = name.lower()
        if any(k in low for k in ("vb-audio", "cable ", "voicemeeter", "virtual", "stereo mix", "mezcla estéreo")):
            return "virtual"
        if any(k in low for k in ("bluetooth", "stereo", "hands-free", "a2dp", "bt ", "headset", "speaker", "parlante",
                                  "jbl", "sony", "bose", "anker", "soundcore", "marshall", "beats", "ue ", "harman")):
            if "realtek" not in low and "high definition" not in low and "intel" not in low:
                return "bluetooth"
        if "usb" in low:
            return "usb"
        if any(k in low for k in ("hdmi", "nvidia", "amd ", "display")):
            return "hdmi"
        if any(k in low for k in ("realtek", "intel", "high definition", "speakers", "altavoces", "bocinas", "microphone", "micrófono")):
            return "builtin"
        return "unknown"

    def _filtered_sd_devices() -> list:
        try:
            devs = sd.query_devices()
        except Exception:
            return []
        wasapi = _wasapi_index()
        if wasapi is not None:
            w = [(i, d) for i, d in enumerate(devs) if d.get("hostapi") == wasapi]
            if w:
                return w
        return list(enumerate(devs))

    def list_devices() -> list:
        out = []
        seen = set()
        for _, d in _filtered_sd_devices():
            name = str(d.get("name", "")).strip()
            if not name or name in seen:
                continue
            # Evitar perfiles Bluetooth Hands-Free (8/16 kHz mono): usar siempre el perfil Stereo A2DP.
            if "hands-free" in name.lower() and d.get("max_output_channels", 0) > 0:
                continue
            seen.add(name)
            out.append({
                "name": name,
                "kind": _classify_win_device(name),
                "output": int(d.get("max_output_channels", 0)) > 0,
                "input": int(d.get("max_input_channels", 0)) > 0,
            })
        return out

    def output_ids(names) -> dict:
        devs = {str(d.get("name", "")).strip(): i for i, d in _filtered_sd_devices()
                if int(d.get("max_output_channels", 0)) > 0}
        return {n: devs.get(n) for n in names}

    def default_output_name() -> str:
        try:
            idx = sd.default.device[1]
            if idx is not None and idx >= 0:
                return str(sd.query_devices(idx).get("name", ""))
        except Exception:
            pass
        return ""

    def default_input_name() -> str:
        try:
            idx = sd.default.device[0]
            if idx is not None and idx >= 0:
                return str(sd.query_devices(idx).get("name", ""))
        except Exception:
            pass
        return ""

    def preferred_mic() -> str | None:
        devs = [d for d in list_devices() if d["input"] and "hands-free" not in d["name"].lower()]
        for kind in ("builtin", "usb", "unknown"):
            for d in devs:
                if d["kind"] == kind:
                    return d["name"]
        return devs[0]["name"] if devs else None

    def loopback_name() -> str | None:
        if _has_wasapi_loopback():
            return WIN_LOOPBACK_NAME
        for d in list_devices():
            if d["kind"] == "virtual" and d["input"]:
                return d["name"]
        return None

    def driver_installed() -> bool:
        return _has_wasapi_loopback()

    def get_volume(name: str):
        return None

    def set_volume(name: str, value: float) -> bool:
        return False

    def use_builtin_mic(speaker_names) -> str | None:
        return None

    def set_default_output(name: str) -> bool:
        return True if name == WIN_LOOPBACK_NAME else False
