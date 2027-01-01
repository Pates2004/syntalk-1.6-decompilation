"""Bindings for the in-process SynTalk renderer."""

import ctypes
import weakref


_AudioSink = ctypes.CFUNCTYPE(
    ctypes.c_int, ctypes.POINTER(ctypes.c_int16), ctypes.c_uint, ctypes.c_void_p,
)
_PitchTransform = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.POINTER(ctypes.c_int16), ctypes.c_uint, ctypes.c_void_p)

class SpeechState(ctypes.Structure):
    _fields_ = [
        (name, ctypes.c_uint32)
        for name in ("pitch", "gain", "fluent", "colloquial", "readCharacters", "abbreviationContext")
    ]

    def __init__(self):
        super().__init__(gain=65536)


class CadenceState(ctypes.Structure):
    _fields_ = [
        ("onset", ctypes.c_int64), ("remaining", ctypes.c_uint64),
        ("length", ctypes.c_uint32), ("accent", ctypes.c_uint32),
        ("cents", ctypes.c_int32), ("accentCents", ctypes.c_int32), ("mark", ctypes.c_uint32),
    ]


class QueueState(ctypes.Structure):
    _fields_ = [("bufferedBytes", ctypes.c_int32), ("parserIterations", ctypes.c_uint32)]

    def nativeHandle(self, voice):
        if not hasattr(self, "_release") or not self._release.alive:
            library = voice._dll
            self._queue = library.SynTalkCreateQueue()
            if not self._queue:
                raise MemoryError("SynTalk could not allocate its speech queue.")
            self._release = weakref.finalize(self, library.SynTalkCloseQueue, self._queue)
            voice._queues[id(self)] = self
        return self._queue

    def close(self):
        if hasattr(self, "_release"):
            self._release()


def loadLibrary(path):
    library = ctypes.CDLL(str(path))
    library.SynTalkOpen.argtypes = (ctypes.c_wchar_p, ctypes.POINTER(ctypes.c_void_p))
    library.SynTalkOpen.restype = ctypes.c_int
    library.SynTalkClose.argtypes = (ctypes.c_void_p,)
    library.SynTalkClose.restype = None
    library.SynTalkRender.argtypes = (
        ctypes.c_void_p, ctypes.c_wchar_p, ctypes.c_uint, _AudioSink, ctypes.c_void_p,
    )
    library.SynTalkRender.restype = ctypes.c_int
    extended = getattr(library, "SynTalkRenderWithOptions", None)
    if extended is not None:
        extended.argtypes = (*library.SynTalkRender.argtypes, *(ctypes.c_uint,) * 5)
        extended.restype = ctypes.c_int
    library.SynTalkRenderWithContext.argtypes = (
        ctypes.c_void_p, ctypes.c_wchar_p, ctypes.c_uint, _AudioSink, ctypes.c_void_p, ctypes.c_void_p,
        *(ctypes.c_uint,) * 5, ctypes.POINTER(ctypes.c_uint),
    )
    library.SynTalkRenderWithContext.restype = ctypes.c_int
    library.SynTalkRenderWithLookaheadV2.argtypes = (
        *library.SynTalkRenderWithContext.argtypes[:3], ctypes.c_uint,
        *library.SynTalkRenderWithContext.argtypes[3:], *(ctypes.c_void_p,) * 4, ctypes.POINTER(SpeechState),
    )
    library.SynTalkRenderWithLookaheadV2.restype = ctypes.c_int
    continuation = getattr(library, "SynTalkRenderWithLookaheadV3", None)
    if continuation is not None:
        continuation.argtypes = (*library.SynTalkRenderWithLookaheadV2.argtypes, ctypes.POINTER(CadenceState))
        continuation.restype = ctypes.c_int
        voiced_pitch = getattr(library, "SynTalkRenderWithLookaheadV4", None)
        if voiced_pitch is not None:
            voiced_pitch.argtypes = (*continuation.argtypes, _PitchTransform)
            voiced_pitch.restype = ctypes.c_int
            independent_pitch = getattr(library, "SynTalkRenderWithLookaheadV5", None)
            if independent_pitch is not None:
                independent_pitch.argtypes = (*voiced_pitch.argtypes, ctypes.c_float)
                independent_pitch.restype = ctypes.c_int
                queue_continuation = getattr(library, "SynTalkRenderWithLookaheadV6", None)
                if queue_continuation is not None:
                    queue_continuation.argtypes = (*independent_pitch.argtypes, ctypes.POINTER(QueueState))
                    queue_continuation.restype = ctypes.c_int
                    full_queue = getattr(library, "SynTalkRenderWithLookaheadV7", None)
                    if full_queue is not None:
                        library.SynTalkCreateQueue.argtypes = ()
                        library.SynTalkCreateQueue.restype = ctypes.c_void_p
                        library.SynTalkCloseQueue.argtypes = (ctypes.c_void_p,)
                        library.SynTalkCloseQueue.restype = None
                        full_queue.argtypes = (*independent_pitch.argtypes, ctypes.c_void_p)
                        full_queue.restype = ctypes.c_int
    counted_end = getattr(library, "SynTalkCountedRepetitionEnd", None)
    if counted_end is not None:
        counted_end.argtypes = (ctypes.c_wchar_p, ctypes.c_uint)
        counted_end.restype = ctypes.c_uint
    tagged_cut = getattr(library, "SynTalkTaggedRepetitionCut", None)
    if tagged_cut is not None:
        tagged_cut.argtypes = (ctypes.c_wchar_p, ctypes.c_uint, ctypes.c_uint, ctypes.c_int)
        tagged_cut.restype = ctypes.c_uint
    return library


class NativeVoice:
    def __init__(self, library, voiceData):
        self._dll = library
        self._queues = weakref.WeakValueDictionary()
        self._handle = ctypes.c_void_p()
        if self._dll.SynTalkOpen(str(voiceData), ctypes.byref(self._handle)):
            raise RuntimeError("SynTalk could not open its voice data.")

    def close(self):
        if self._handle:
            # The host can unload the library as soon as the voice closes.
            for queue in list(self._queues.values()):
                queue.close()
            self._queues.clear()
            self._dll.SynTalkClose(self._handle)
            self._handle = ctypes.c_void_p()

    def countedRepetitionEnd(self, text):
        utf16 = text.encode("utf-16-le", errors="surrogatepass")
        end = self._dll.SynTalkCountedRepetitionEnd(text, len(utf16) // 2)
        return len(utf16[:2 * end].decode("utf-16-le", errors="surrogatepass"))

    def taggedRepetitionCut(self, text, cut, hasMoreText):
        utf16 = text.encode("utf-16-le", errors="surrogatepass")
        cutUnits = len(text[:cut].encode("utf-16-le", errors="surrogatepass")) // 2
        end = self._dll.SynTalkTaggedRepetitionCut(text, len(utf16) // 2, cutUnits, hasMoreText)
        return len(utf16[:2 * end].decode("utf-16-le", errors="surrogatepass"))

    def render(self, text, consume, options=None, questionLead=None, state=None, lookahead="", cadence=None,
               changePitch=None, independentPitchFactor=1, queueState=None):
        # A zero spoken length tells the native ABI to render the entire supplied buffer.
        if not text:
            return
        errors = []

        @_AudioSink
        def receive(samples, count, _context):
            try:
                consume(ctypes.string_at(samples, count * 2))
                return 1
            except Exception as error:
                errors.append(error)
                return 0

        units = len(text.encode("utf-16-le", errors="surrogatepass")) // 2
        if lookahead or state is not None or cadence is not None or changePitch is not None or queueState is not None:
            tail_units = len(lookahead.encode("utf-16-le", errors="surrogatepass")) // 2
            args = (
                self._handle, text + lookahead, units + tail_units, units, receive, None, None,
                *(options or (0, 0, 0, 0, 0)), None if questionLead is None else ctypes.byref(questionLead),
                None, None, None, None, None if state is None else ctypes.byref(state),
            )
            if changePitch is not None or queueState is not None:
                @_PitchTransform
                def shift(samples, count, _context):
                    try:
                        return changePitch(samples, count)
                    except Exception as error:
                        errors.append(error)
                        return 0

                cadenceRef = None if cadence is None else ctypes.byref(cadence)
                independentPitch = getattr(self._dll, "SynTalkRenderWithLookaheadV5", None)
                if queueState is not None and hasattr(self._dll, "SynTalkRenderWithLookaheadV7"):
                    status = self._dll.SynTalkRenderWithLookaheadV7(*args, cadenceRef,
                        shift if changePitch is not None else _PitchTransform(), independentPitchFactor,
                        queueState.nativeHandle(self))
                elif queueState is not None:
                    status = self._dll.SynTalkRenderWithLookaheadV6(*args, cadenceRef,
                        shift if changePitch is not None else _PitchTransform(), independentPitchFactor,
                        ctypes.byref(queueState))
                elif independentPitch is None:
                    status = self._dll.SynTalkRenderWithLookaheadV4(*args, cadenceRef, shift)
                else:
                    status = independentPitch(*args, cadenceRef, shift, independentPitchFactor)
            elif cadence is None:
                status = self._dll.SynTalkRenderWithLookaheadV2(*args)
            else:
                status = self._dll.SynTalkRenderWithLookaheadV3(*args, ctypes.byref(cadence))
        elif questionLead is not None:
            status = self._dll.SynTalkRenderWithContext(
                self._handle, text, units, receive, None, None, *options, ctypes.byref(questionLead),
            )
        elif options is None:
            status = self._dll.SynTalkRender(self._handle, text, units, receive, None)
        else:
            status = self._dll.SynTalkRenderWithOptions(self._handle, text, units, receive, None, *options)
        if errors:
            raise errors[0]
        if status:
            raise RuntimeError(f"SynTalk PCM stream failed (status {status}).")
