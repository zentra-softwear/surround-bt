"""Horas del motor de audio del sistema → reloj de pared (time.monotonic).

PortAudio informa en cada callback cuándo se capturó (entrada) o cuándo va a sonar (salida) la primera
muestra del bloque en el reloj de alta resolución del sistema (mach_absolute_time en macOS;
QueryPerformanceCounter / perf_counter en Windows)."""
from __future__ import annotations

import sys
import time

if sys.platform == "darwin":
    import ctypes

    class _Timebase(ctypes.Structure):
        _fields_ = [("numer", ctypes.c_uint32), ("denom", ctypes.c_uint32)]

    _lib = ctypes.CDLL("/usr/lib/libSystem.B.dylib")
    _lib.mach_absolute_time.restype = ctypes.c_uint64
    _tb = _Timebase()
    _lib.mach_timebase_info(ctypes.byref(_tb))
    _K = _tb.numer / _tb.denom * 1e-9

    def host_now() -> float:
        """Ahora, en el reloj de CoreAudio (s)."""
        return _lib.mach_absolute_time() * _K
else:
    def host_now() -> float:
        """Ahora, en el reloj de alta resolución del sistema (s)."""
        return time.perf_counter()


def to_mono(host_t: float) -> float:
    """Una hora del dispositivo de audio pasada a time.monotonic."""
    return host_t + (time.monotonic() - host_now())


def adc_time(t) -> float | None:
    """Hora (monotonic) de captura de la primera muestra del bloque de entrada; None si no la informa."""
    adc = getattr(t, "inputBufferAdcTime", 0.0)
    return to_mono(adc) if adc else None


def dac_time(t) -> float | None:
    """Hora (monotonic) en que sonará la primera muestra del bloque de salida; None si no la informa."""
    dac = getattr(t, "outputBufferDacTime", 0.0)
    return to_mono(dac) if dac else None
