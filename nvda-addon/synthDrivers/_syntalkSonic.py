"""Bindings for the Sonic library shipped with SynTalk."""

import ctypes
from functools import lru_cache


@lru_cache(maxsize=1)
def loadLibrary(path):
    sonic = ctypes.CDLL(str(path))
    handle = ctypes.c_void_p
    integer = ctypes.c_int
    signatures = (
        ("sonicCreateStream", handle, (integer, integer)),
        ("sonicDestroyStream", None, (handle,)),
        ("sonicSetSpeed", None, (handle, ctypes.c_float)),
        ("sonicSetPitch", None, (handle, ctypes.c_float)),
        ("sonicSetVolume", None, (handle, ctypes.c_float)),
        ("sonicSetQuality", None, (handle, integer)),
        ("sonicWriteShortToStream", integer, (handle, handle, integer)),
        ("sonicReadShortFromStream", integer, (handle, handle, integer)),
        ("sonicFlushStream", integer, (handle,)),
    )
    for name, result, arguments in signatures:
        function = getattr(sonic, name)
        function.restype, function.argtypes = result, arguments
    voiced = getattr(sonic, "sonicShiftVoicedRegion", None)
    if voiced is not None:
        voiced.restype, voiced.argtypes = integer, (handle, handle, integer)
    return sonic


class SonicStream:
    def __init__(self, path, rate, speed, pitch, volume):
        self._sonic = loadLibrary(path)
        self._stream = self._sonic.sonicCreateStream(rate, 1)
        if not self._stream:
            raise MemoryError("Could not allocate a Sonic stream.")
        self._buffer = (ctypes.c_short * 2048)()
        self._sonic.sonicSetSpeed(self._stream, speed)
        self._sonic.sonicSetPitch(self._stream, pitch)
        self._sonic.sonicSetVolume(self._stream, volume)
        self._sonic.sonicSetQuality(self._stream, 1)

    def __del__(self):
        if getattr(self, "_stream", None):
            self._sonic.sonicDestroyStream(self._stream)

    def writeShort(self, samples, count):
        if not self._sonic.sonicWriteShortToStream(self._stream, samples, count):
            raise MemoryError("Could not buffer Sonic input.")

    def readShort(self):
        pcm = bytearray()
        while count := self._sonic.sonicReadShortFromStream(self._stream, self._buffer, len(self._buffer)):
            pcm.extend(ctypes.string_at(self._buffer, count * ctypes.sizeof(ctypes.c_short)))
        return pcm

    def flush(self):
        if not self._sonic.sonicFlushStream(self._stream):
            raise MemoryError("Could not flush Sonic output.")

    def shiftVoicedRegion(self, samples, count):
        return bool(self._sonic.sonicShiftVoicedRegion(self._stream, samples, count))
