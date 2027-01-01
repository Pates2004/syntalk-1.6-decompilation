"""Play SynTalk PCM directly through NVDA's audio pipeline."""

import ctypes
import re
import threading
from collections import OrderedDict, deque
from pathlib import Path

import config
from characterProcessing import processSpeechSymbols, SymbolLevel
import nvwave
from autoSettingsUtils.driverSetting import BooleanDriverSetting, DriverSetting, NumericDriverSetting
from languageHandler import getLanguage
from logHandler import log
from speech.commands import BreakCommand, CharacterModeCommand, IndexCommand, PitchCommand, RateCommand, VolumeCommand
from speech.extensions import filter_speechSequence
from synthDriverHandler import (
    SynthDriver as BaseSynthDriver,
    VoiceInfo,
    getSynth,
    synthDoneSpeaking,
    synthIndexReached,
)
from ._syntalkNative import CadenceState, NativeVoice, QueueState, SpeechState, loadLibrary
from ._syntalkSonic import SonicStream


_RATE = 22050
_VOICE = "syntalk"
_BACKEND = Path(__file__).resolve().parents[1] / "engine"
_LIBRARY = _BACKEND / ("x64" if ctypes.sizeof(ctypes.c_void_p) == 8 else "x86") / "SynTalkNative.dll"
_SONIC = _LIBRARY.with_name("SynTalkSonic.dll")
_RUNTIME = _BACKEND / "runtime"
_BUFFER_BYTES = _RATE // 10 * 2
_INITIAL_TEXT_LIMIT = 80
_TEXT_LIMIT = 300
_NATIVE_TEXT_LIMIT = 4096
_NATIVE_REPETITION_LIMIT = 8192
_BOOST_FACTOR = 1.7
_SEPARATE_WORDS_FLAG = 16
_READ_DATE_AS_WRITTEN_FLAG = 32
_READ_SEPARATORS_FLAG = 256
_SYMBOLS_PROCESSED_FLAG = 512
_CONTINUES_UTTERANCE_FLAG = 1024
_SYSTEM_DATE_FLAG = 2048
_FULL_NASAL_VOWELS_FLAG = 4096
_DISABLE_ABBREVIATIONS_FLAG = 8192
_DISABLE_ADDRESS_RECOGNITION_FLAG = 16384
_DISABLE_EXTERNAL_DICTIONARY_FLAG = 131072
_DISABLE_CONTEXTUAL_ABBREVIATIONS_FLAG = 262144
_IY_RINGING_FLAG = 1 << 19
_IY_LETTERS_FLAG = 1 << 20
_MARKED_IY_ONLY_FLAG = 1 << 21
_LEGACY_AUDIO_QUEUE_FLAG = 1 << 22
_ORDINARY_REPETITIONS_FLAG = 1 << 23
_REPETITION_READING_FLAGS = {"literal": 2, "ordinary": _ORDINARY_REPETITIONS_FLAG}
_WORD_BOUNDARY_SAMPLES = 1536
_TIME_READING_FLAGS = {"24h": 0, "12h": 8, "colloquial24h": 4, "colloquial12h": 12, "written": 64}
_PAUSES = frozenset(".,-–—…·")
_LINE_END = r"(?:\r\n|\r(?!\n)|(?<!\r)\n)"
_BLANK_LINE = rf"{_LINE_END}(?:[ \t]*{_LINE_END})+"
_PARAGRAPH_BREAK = re.compile(rf"(?:{_BLANK_LINE}|\u2029+|\f+)")
_INNER_BLANK_LINE = re.compile(rf"(?<=\S)[ \t]*{_BLANK_LINE}[ \t]*(?=\S)")
_PARAGRAPH_MARKER = "\uf8fd"
_QUEUE_LINE_END = "\uf8fe"
_LEADING_PARAGRAPH_LAYOUT = re.compile(rf"^[ \t]*(?:(?:{_LINE_END}|[\u2029\f])[ \t]*)+")
_TRAILING_PARAGRAPH_LAYOUT = re.compile(rf"[ \t]*(?:(?:{_LINE_END}|[\u2029\f])[ \t]*)+$")
_QUOTATION_COLON = re.compile(r'(:[ \t]*["„“«»])(?=\S)')
_WHITESPACE = re.compile(r"[^\S\u00a0\u202f]+")
_HARD_SPACES = frozenset("\u00a0\u202f")
_WORD_SEPARATORS = " \u00a0\u202f"
_CHUNK_SEPARATOR = re.compile(r"[ \f\u00a0\u202f]")
_LEGACY_CHUNK_SEPARATOR = re.compile(r"[ \f]")
# The marker must survive NVDA normalization without colliding with U+2060 WORD JOINER.
_HARD_SPACE_MARKER = "\uf8f2"
_PRESERVE_HARD_SPACES = str.maketrans({space: space + _HARD_SPACE_MARKER for space in _HARD_SPACES})
_RESTORE_HARD_SPACE = re.compile(r"[ \u00a0\u202f]" + _HARD_SPACE_MARKER)
_STANDALONE_IY_MARKER = "\uf8f7"
# Keep the parameter of an empty historical pause out of NVDA's symbol substitutions.
_EMPTY_PAUSE_MARKER = "\uf8f8"
_TAG_ENCODE_START = 0xE100
_TAG_ENCODE_END = _TAG_ENCODE_START + 255
_TAG_SENTINEL = "\uf8f9"
_QUEUE_PERIOD_MARKER = "\uf8fa"
_QUEUE_EDGE_SPACES = re.compile(r"^[ \t]+|[ \t]+$")
_PROTECT_QUEUE_SPACES = str.maketrans({" ": "\uf8fb", "\t": "\uf8fc"})
_RESTORE_QUEUE_SPACES = str.maketrans({"\uf8fb": " ", "\uf8fc": "\t"})
_VULGAR_FRACTION_GLYPHS = "\u00bc\u00bd\u00be" + "".join(chr(code) for code in range(0x2150, 0x215F))
_POLISH_FRACTION_NAMES = (
    "jedna czwarta", "jedna druga", "trzy czwarte", "jedna siódma", "jedna dziewiąta", "jedna dziesiąta",
    "jedna trzecia", "dwie trzecie", "jedna piąta", "dwie piąte", "trzy piąte", "cztery piąte",
    "jedna szósta", "pięć szóstych", "jedna ósma", "trzy ósme", "pięć ósmych", "siedem ósmych",
)
_MIXED_FRACTION = re.compile(r"(?<=[0-9])([ \u00a0\u202f]?)([" + _VULGAR_FRACTION_GLYPHS + "])")
_FRACTION_MARKER_START = 0xE200
_MARKED_FRACTION = re.compile(r"([\ue200-\ue211])([^\ue200-\ue212]*)\ue212")
_FRACTION_MARKERS = re.compile(r"[\ue200-\ue212]")
_ADDRESS_TOKEN = re.compile(r"[^\s<>()\[\]{},;!?\"'“”‘’]+")
_ADDRESS_PART = re.compile(r"[^\W_][\w-]*(?:\.[\w-]+)+|[\w.+%-]@|://")
_STANDALONE_IY = re.compile(r"(?<![\w/@])(?ai:(?:iy)+i?|(?:yi)+y?)(?![\w@])")
_LONG_RUN = re.compile(r"(?<![\w/@])(?:([^\W_])\1{7,}|(([^\W_])[^\W_])\2{3,}\3?)(?![\w@])")
_NONZERO_CONTROL_PARAMETER = r"[ \t\r\n]*[+-]?0*[1-9][^\\]*\\"
_VOICE_CONTROL = re.compile(
    r"\\(?:rst\\|pau=[^\\]{1,5}\\"
    r"|(?:pit|spd)=(?=[^\\]{1,3}\\)" + _NONZERO_CONTROL_PARAMETER
    + r"|(?:vol|mrk)=(?=[^\\]{1,5}\\)" + _NONZERO_CONTROL_PARAMETER
    + r"|(?:rms|rmw)=[^\\]?\\|(?:pro|drv)=(?:[^\\]\\|\\[\s\S]?)"
    r"|alf=\([^\\]{0,2040}\)\\|(?:com|ctx)=\"[^\"]+\"\\"
    r"|(?:chr|eng|pra|prn|prt|rpit|rprn|rspd|vce)=[^\\]*\\|pnm=[^\\]{0,3}\\)",
    re.IGNORECASE | re.ASCII,
)
_EMPTY_PAUSE = re.compile(r"\\pau=(?=[^\\]{1,5}\\)(?>[ \t\r\n]*[+-]?0*)(?:[^0-9\\][^\\]*)?\\",
                          re.IGNORECASE | re.ASCII)


def _isEmptyPause(text):
    return _EMPTY_PAUSE_MARKER in text or any(
        _EMPTY_PAUSE.fullmatch(control[0]) for control in _VOICE_CONTROL.finditer(text)
    )


def _hasEmptyPause(sequence):
    spell = False
    for item in sequence:
        if isinstance(item, CharacterModeCommand):
            spell = item.state
        elif not spell and isinstance(item, str) and _isEmptyPause(item):
            return True
    return False


def _joinSplitRepetitions(sequence):
    # NVDA processes symbols and appends separators to each string separately.
    # Rejoin only an unbroken run spanning the boundary between two strings.
    result = []
    spell = False
    for item in sequence:
        if isinstance(item, CharacterModeCommand):
            spell = item.state
        if not spell and isinstance(item, str) and result and isinstance(result[-1], str):
            previous = result[-1]
            if previous and item and (previous[-1].isalnum() or item[0].isalnum()):
                combined = previous + item
                boundary = len(previous)
                if any(match.start() <= boundary <= match.end() for match in _LONG_RUN.finditer(combined)):
                    result[-1] = combined
                    continue
        result.append(item)
    return result


def _protectVoiceControls(text, preserveQueueBoundaries):
    protected = []
    start = 0
    for match in _VOICE_CONTROL.finditer(text):
        prefix = text[start:match.start()]
        if preserveQueueBoundaries and prefix.endswith("."):
            # NVDA can remove a period immediately before a protected control.
            prefix = prefix[:-1] + _QUEUE_PERIOD_MARKER
        value = match[0]
        protected.append(prefix)
        if _EMPTY_PAUSE.fullmatch(value):
            protected.append(_EMPTY_PAUSE_MARKER)
        else:
            encoded = "".join(chr(_TAG_ENCODE_START + byte) for byte in value.encode("utf-8", errors="surrogatepass"))
            protected.append(_TAG_SENTINEL + encoded + _TAG_SENTINEL)
        start = match.end()
    protected.append(text[start:])
    return "".join(protected)

_PROTECTED_CONTROL = re.compile(rf"{_TAG_SENTINEL}([{chr(_TAG_ENCODE_START)}-{chr(_TAG_ENCODE_END)}]+){_TAG_SENTINEL}")


def _restoreVoiceControls(text):
    def restore(match):
        try:
            decoded = bytes(ord(char) - _TAG_ENCODE_START for char in match[1]).decode("utf-8", errors="surrogatepass")
        except UnicodeDecodeError:
            return match[0]
        return decoded if _VOICE_CONTROL.fullmatch(decoded) else match[0]

    return _PROTECTED_CONTROL.sub(restore, text.replace(_EMPTY_PAUSE_MARKER, "\\Pau=0\\")
                                    .replace(_QUEUE_PERIOD_MARKER, "."))


_MULTIWORD_NUMBER = re.compile(
    r"(?<![0-9])(?:[0-9]+[ \t]*(?:Jan|Feb|Mar|Apr|May|Jun|Jul|Aug|Sep|Oct|Nov|Dec)[ \t]*[0-9]+"
    r"|[0-9]{1,2}:[0-9]*(?::[0-9]*)?[ \t]+[aApP][mM](?!\w)"
    r"|-?[0-9]+(?:[ \u00a0\u202f][0-9]{3})*[ \u00a0\u202f]?[" + _VULGAR_FRACTION_GLYPHS + "]"
    r"|-?(?:[0-9]+(?:[\u00a0\u202f][0-9]{3})+|[0-9]{1,3}(?: [0-9]{3})+))(?![0-9])"
)
_NORMALIZED_NUMBER_GROUP = re.compile(r"(?<![\w.,:/])[0-9]+(?: [0-9]{3})+(?!\w)")
_SENTENCE_BOUNDARY = re.compile(r"(?:[.!?]+[\"'”’»)]*|\f)(?=\s|$)")
_SENTENCE_PUNCTUATION = (".", "?", "!")
_CLAUSE_PUNCTUATION = (",", ";", ":")
_ELLIPSIS_ENDING = re.compile(
    r"""(?<![.!?…])(?=[.!?…]*[!?])(?=[.!?…]*(?:…|\.{3}))[.!?…]+(?=["'”’»)\]\s]|$)"""
)
_LEADING_TERMINAL_MARKS = re.compile(r"""^[ \t]*([.!?]+)(?=[\s"'”’»)\]]|$)""")
_LEADING_CLAUSE_MARK = re.compile(r"^[ \t]*([:;\u2013\u2014-])(?=\s|$)")
_DIALOGUE_DASH = r"(?:[\u2013\u2014]|-(?=[ \t]|$))"
_LINE_BEFORE_DIALOGUE = re.compile(rf"{_LINE_END}([ \t]*)(?={_DIALOGUE_DASH})")
_LINE_ENDING = re.compile(rf"{_LINE_END}[ \t]*$")
_STARTS_DIALOGUE = re.compile(rf"^[ \t]*{_DIALOGUE_DASH}")
_DASH_CADENCE_MARKER = "\uf8f6"
_RETAINED_DASH = re.compile(r"^\uf8f6[ \t]*([^\s\u2013\u2014-]*)[\u2013\u2014-](?=\s|$)")
_CADENCE_MARKERS = {
    "?": "\uf8f0", "!": "\uf8f1", ".": "\uf8f3", ":": "\uf8f4", ";": "\uf8f5",
    "-": _DASH_CADENCE_MARKER, "\u2013": _DASH_CADENCE_MARKER, "\u2014": _DASH_CADENCE_MARKER,
}


def _markMixedFraction(match):
    glyph = match[2]
    return match[1] + chr(_FRACTION_MARKER_START + _VULGAR_FRACTION_GLYPHS.index(glyph)) + glyph + "\ue212"


def _restoreMixedFraction(match):
    index = ord(match[1]) - _FRACTION_MARKER_START
    glyph = _VULGAR_FRACTION_GLYPHS[index]
    # Keep any other replacement chosen by NVDA or by its speech dictionaries.
    return glyph if match[2].strip() in (glyph, _POLISH_FRACTION_NAMES[index]) else match[2]


def _restoreDashCadence(match):
    # NVDA can retain the original mark beside its spoken name.
    name = match[1]
    return name + " " + _DASH_CADENCE_MARKER if name else _DASH_CADENCE_MARKER


def _markStandaloneIy(match):
    token = match[0]
    if _ADDRESS_PART.search(token):
        return token
    return _STANDALONE_IY.sub(_STANDALONE_IY_MARKER + r"\g<0>", token)


def _preserveStandaloneIy(text):
    parts = []
    start = 0
    for control in _VOICE_CONTROL.finditer(text):
        parts.append(_ADDRESS_TOKEN.sub(_markStandaloneIy, text[start:control.start()]))
        parts.append(control[0])
        start = control.end()
    parts.append(_ADDRESS_TOKEN.sub(_markStandaloneIy, text[start:]))
    return "".join(parts)


def _label(english, polish):
    return polish if getLanguage().lower().replace("-", "_").split("_")[0] == "pl" else english


def _pauseSetting(identifier, english, polish):
    return NumericDriverSetting(identifier, _label(english, polish), availableInSettingsRing=False,
                                defaultVal=0, maxVal=1000, minStep=10, largeStep=100)


def _loadEngine():
    return NativeVoice(loadLibrary(_LIBRARY), _RUNTIME)


class _Cancelled(Exception):
    pass


def _utf16PrefixLength(text, limit):
    prefix = text[:limit]
    utf16 = prefix.encode("utf-16-le", errors="surrogatepass")
    if len(utf16) <= 2 * limit:
        return len(prefix)
    if 0xD8 <= utf16[2 * limit - 1] <= 0xDB and 0xDC <= utf16[2 * limit + 1] <= 0xDF:
        limit -= 1
    return len(utf16[:2 * limit].decode("utf-16-le", errors="surrogatepass"))


def _preserveParagraphLayout(sequence, legacyQueue):
    result = []
    pending = ""
    previousText = None
    spell = False
    for item in sequence:
        if isinstance(item, CharacterModeCommand):
            spell = item.state
            pending = ""
            previousText = None
        elif isinstance(item, str) and not spell:
            if not item.strip():
                if previousText is not None and (pending or item.strip(" \t")):
                    pending += item
                    item = ""
            else:
                leading = _LEADING_PARAGRAPH_LAYOUT.match(item)
                separator = pending + (leading[0] if leading else "")
                if previousText is not None and _PARAGRAPH_BREAK.search(separator):
                    if leading:
                        item = item[leading.end():]
                    if legacyQueue:
                        result[previousText] += separator
                    else:
                        item = _PARAGRAPH_MARKER + item
                elif pending:
                    result[previousText] += pending
                previousText = len(result)
                trailing = _TRAILING_PARAGRAPH_LAYOUT.search(item)
                pending = trailing[0] if trailing else ""
                if trailing:
                    item = item[:trailing.start()]
        elif isinstance(item, BreakCommand) and item.time > 0:
            pending = ""
            previousText = None
        result.append(item)
    if pending:
        result[previousText] += pending
    return result


def _chunks(text, wordPause, separated=False, readSeparators=False, inflection=False, readCharacters=False,
            withLookahead=False, spell=False, countedRepetitionEnd=None, taggedRepetitionCut=None, legacyQueue=False):
    paragraphs = [text] if legacyQueue else _PARAGRAPH_BREAK.split(text)
    controlText = "\f".join(paragraphs)
    hasControls = bool(_VOICE_CONTROL.search(controlText))
    preserveText = readSeparators or readCharacters or hasControls or legacyQueue
    if preserveText:
        remaining = controlText
    else:
        remaining = "\f".join(
            _WHITESPACE.sub(" ", paragraph).strip(" ")
            for paragraph in paragraphs
        )
    wholeLimit = _NATIVE_REPETITION_LIMIT if legacyQueue else _NATIVE_TEXT_LIMIT
    if (hasControls or readCharacters or legacyQueue) and _utf16PrefixLength(remaining, wholeLimit) == len(remaining):
        yield (remaining, 0, False, "", True) if withLookahead else (remaining, 0, False)
        return
    wordSeparators = " " if preserveText or spell else _WORD_SEPARATORS
    chunkSeparator = _LEGACY_CHUNK_SEPARATOR if preserveText or spell else _CHUNK_SEPARATOR

    def lastWordSeparator(start, end):
        return max(remaining.rfind(separator, start, end) for separator in wordSeparators)

    limit = _NATIVE_TEXT_LIMIT if legacyQueue else _INITIAL_TEXT_LIMIT
    while len(remaining) > limit:
        nativeLimit = _NATIVE_TEXT_LIMIT
        paragraphEnd = remaining.rfind("\f", 0, limit)
        split = lastWordSeparator(0, limit + 1)
        groupEnd = 0
        if split >= 0:
            for group in _MULTIWORD_NUMBER.finditer(remaining, 0, min(len(remaining), 2048)):
                if group.start() >= split:
                    break
                if split < group.end():
                    split = lastWordSeparator(0, group.start())
                    groupEnd = group.end()
                    break
        if paragraphEnd >= 0:
            split = max(split, paragraphEnd + 1)
        if inflection and split > 0 and paragraphEnd < 0 and not _SENTENCE_BOUNDARY.match(remaining, split - 1):
            for candidate in _SENTENCE_BOUNDARY.finditer(remaining, limit // 2, limit + 180):
                boundary = candidate.end()
                if boundary < len(remaining) and remaining[boundary] not in wordSeparators + "\f":
                    continue
                split = boundary
                break
        if readSeparators and 0 < split < len(remaining) and remaining[split] == " ":
            split = len(remaining[:split].rstrip(" "))
        if split <= 0:
            start = max(limit, groupEnd)
            maximum = _utf16PrefixLength(remaining, _NATIVE_TEXT_LIMIT)
            run = chunkSeparator.search(remaining, start, maximum)
            split = run.start() if run else maximum
            if split == maximum and split < len(remaining) and countedRepetitionEnd and not spell and not preserveText:
                extended = _utf16PrefixLength(remaining, _NATIVE_REPETITION_LIMIT)
                # Keep the separator and look-ahead when the cut falls just after a counted run.
                if countedRepetitionEnd(remaining[:extended]) >= split - 2:
                    maximum = extended
                    nativeLimit = _NATIVE_REPETITION_LIMIT
                    run = chunkSeparator.search(remaining, split, maximum)
                    split = run.start() if run else maximum
            if (split == maximum and split < len(remaining) and taggedRepetitionCut
                    and hasControls and not spell and not readSeparators):
                extended = _utf16PrefixLength(remaining, _NATIVE_REPETITION_LIMIT)
                taggedCut = taggedRepetitionCut(remaining[:extended], split, extended < len(remaining))
                if taggedCut:
                    split = taggedCut
                    nativeLimit = _NATIVE_REPETITION_LIMIT
        if hasControls and split < len(remaining):
            for control in _VOICE_CONTROL.finditer(remaining, 0, min(len(remaining), split + 2048)):
                if control.start() >= split:
                    break
                if control.end() > split:
                    split = control.start() or control.end()
                    break
        if (split < len(remaining) and remaining[split] == "\f"
                and len(remaining[:split].encode("utf-16-le", errors="surrogatepass")) < 2 * nativeLimit):
            split += 1
        if split == len(remaining):
            yield (remaining, 0, False, "", True) if withLookahead else (remaining, 0, False)
            return
        chunk = remaining[:split]
        separator = remaining[split]
        canAddSeparator = len(chunk.encode("utf-16-le", errors="surrogatepass")) < 2 * nativeLimit
        keepHardSpace = separator in _HARD_SPACES and separator in wordSeparators and canAddSeparator
        if keepHardSpace:
            # The preceding word must retain its nonbreaking separator even without look-ahead.
            chunk += separator
            split += 1
        gap = 0
        if (not readCharacters and separator == " " and chunk[-1].isalnum()
                and remaining[split:].lstrip(" ").removeprefix(_STANDALONE_IY_MARKER)[:1].isalnum()):
            gap = _RATE * wordPause // 1000 + (_WORD_BOUNDARY_SAMPLES if separated else 0)
        if withLookahead:
            lookahead = ""
            coversText = False
            if legacyQueue and not spell:
                end = split + _utf16PrefixLength(remaining[split:], 192)
                lookahead = remaining[split:end]
                coversText = end == len(remaining)
            elif not preserveText and not spell and canAddSeparator and (separator == " " or keepHardSpace):
                contextStart = split + (separator == " ")
                end = min(contextStart + 191, len(remaining))
                if end < len(remaining):
                    end = lastWordSeparator(contextStart, end + 1)
                if end > contextStart:
                    if separator == " ":
                        chunk += separator
                    lookahead = remaining[contextStart:end]
                    coversText = end == len(remaining)
                    gap = 0
            yield chunk, gap, True, lookahead, coversText
        else:
            yield chunk, gap, True
        remaining = remaining[split:] if preserveText else remaining[split:].lstrip(" ")
        limit = _NATIVE_TEXT_LIMIT if legacyQueue else _TEXT_LIMIT
    if remaining:
        yield (remaining, 0, False, "", True) if withLookahead else (remaining, 0, False)


def _speed(rate, rateBoost=False):
    position = max(0, min(100, rate)) - 50
    return 2 ** (position / 38) * (_BOOST_FACTOR if rateBoost else 1)


def _pitchFactor(pitch):
    position = max(0, min(100, pitch)) - 50
    # Preserve the original range (80 to 400) and its neutral pitch (160).
    return 1 + position * (0.01 if position < 0 else 0.03)


def _spokenPunctuationBoundaries(language):
    endings = {}
    prefix = "mama"
    for mark in (*_SENTENCE_PUNCTUATION, *_CLAUSE_PUNCTUATION):
        for suffix in ("", " " + prefix):
            processed = processSpeechSymbols(language, prefix + mark + suffix, SymbolLevel.ALL)
            ending = processed.removeprefix(prefix).removesuffix(prefix if suffix else "").rstrip()
            if ending.startswith(" ") and ending.endswith(mark) and ending[1:-1].strip():
                endings[ending] = mark + ending[:-1] + ("." if mark in _SENTENCE_PUNCTUATION else "")
    return endings


class _PcmProcessor:
    def __init__(self, rate, pitch, volume, rateBoost=False, voicedPitch=False):
        self._speed = _speed(rate, rateBoost)
        self._volume = volume / 100
        self._stream = None
        self._input = 0
        self._output = 0
        self.changePitch = None
        pitchFactor = _pitchFactor(pitch)
        self.independentPitchFactor = 1
        if voicedPitch and pitchFactor != 1:
            self.independentPitchFactor = pitchFactor
            self.changePitch = SonicStream(_SONIC, _RATE, 1, pitchFactor, 1).shiftVoicedRegion
            pitchFactor = 1
        if pitchFactor != 1 or self._speed != 1:
            self._stream = SonicStream(_SONIC, _RATE, self._speed, pitchFactor, self._volume)

    def process(self, pcm):
        if not pcm:
            return b""
        count = len(pcm) // 2
        if self._stream is None and self._volume == 1:
            return pcm
        samples = (ctypes.c_short * count).from_buffer_copy(pcm)
        if self._stream is None:
            for index, sample in enumerate(samples):
                samples[index] = round(sample * self._volume)
            return bytes(samples)
        self._input += count
        self._stream.writeShort(samples, count)
        result = bytes(self._stream.readShort())
        self._output += len(result)
        return result

    def finish(self):
        if self._stream is None or not self._input:
            return b""
        self._stream.flush()
        tail = bytes(self._stream.readShort())
        remaining = max(0, 2 * round(self._input / self._speed) - self._output)
        return tail[:remaining].ljust(remaining, b"\0")


def _process_pcm(pcm, pitch, volume, rate=50):
    processor = _PcmProcessor(rate, pitch, volume)
    return processor.process(pcm) + processor.finish()


class SynthDriver(BaseSynthDriver):
    name = _VOICE
    description = "Neurosoft SynTalk"
    supportedSettings = (
        BaseSynthDriver.VoiceSetting(),
        BaseSynthDriver.RateSetting(),
        BaseSynthDriver.RateBoostSetting(),
        BaseSynthDriver.PitchSetting(),
        BaseSynthDriver.VolumeSetting(),
        NumericDriverSetting("inflection", _label("&Inflection", "&Intonacja"),
                             availableInSettingsRing=True, defaultVal=0),
        _pauseSetting("wordPause", "Between &words (ms)", "Przerwa między &słowami (ms)"),
        _pauseSetting("sentencePause", "Between &sentences (ms)", "Przerwa między &zdaniami (ms)"),
        _pauseSetting("paragraphPause", "Between p&aragraphs (ms)", "Przerwa między &akapitami (ms)"),
        DriverSetting("numberReading", _label("&Numbers", "&Liczby"), defaultVal="whole"),
        DriverSetting("dateReading", _label("&Date format", "Odczyt &dat"), defaultVal="calendar"),
        DriverSetting("timeReading", _label("Time &format", "Odczyt &godzin"), defaultVal="24h"),
        DriverSetting("repetitionReading", _label("Repeated c&haracters", "&Powtórzenia znaków"), defaultVal="count"),
        BooleanDriverSetting("classicRinging", _label("Classic ringing", "Kultowe dzwonienie"),
                             availableInSettingsRing=False, defaultVal=True),
        DriverSetting("wordRhythm", _label("Speech &rhythm", "&Rytm mowy"), defaultVal="fluent"),
        BooleanDriverSetting("readSeparators", _label("Speak &spaces", "Czytaj s&pacje"),
                             availableInSettingsRing=False),
        BooleanDriverSetting("fullNasalVowels", _label("Keep &nasal vowels", "Zachowuj nosowe „ą” i „ę”"),
                             availableInSettingsRing=False),
        BooleanDriverSetting("spellAbbreviations", _label("Spell &abbreviations", "Literuj &skróty"),
                             availableInSettingsRing=False, defaultVal=True),
        BooleanDriverSetting("contextualAbbreviations", _label("Spell W and Z in conte&xt", "Literuj &W i Z zależnie od kontekstu"),
                             availableInSettingsRing=False, defaultVal=True),
        BooleanDriverSetting("recognizeAddresses", _label("Recognize Internet addresses", "Rozpoznawaj adresy internetowe"),
                             availableInSettingsRing=False, defaultVal=True),
        BooleanDriverSetting("useExternalDictionary", _label("Use the pronunciation &dictionary", "Używaj słowni&ka wymowy"),
                             availableInSettingsRing=False, defaultVal=True),
    )
    supportedCommands = frozenset({
        BreakCommand, CharacterModeCommand, IndexCommand, PitchCommand, RateCommand, VolumeCommand,
    })
    supportedNotifications = frozenset({synthIndexReached, synthDoneSpeaking})

    @classmethod
    def check(cls):
        return _LIBRARY.is_file() and _SONIC.is_file() and (_RUNTIME / "client.exp").is_file() and all(
            (_RUNTIME / (bank + ".als")).is_file() or (_RUNTIME / bank).is_dir()
            for bank in ("pln_11", "pln_22")
        )

    def __init__(self):
        super().__init__()
        if not self.check():
            raise RuntimeError("The SynTalk add-on is missing its synthesis files.")
        self._rate = 50
        self._rateBoost = False
        self._pitch = 50
        self._volume = 100
        self._inflection = 0
        self.wordPause = self.sentencePause = self.paragraphPause = 0
        self.numberReading = "whole"
        self.dateReading = "calendar"
        self.timeReading = "24h"
        self.repetitionReading = "count"
        self.classicRinging = True
        self.wordRhythm = "fluent"
        self.readSeparators = False
        self.fullNasalVowels = False
        self.spellAbbreviations = True
        self.contextualAbbreviations = True
        self.recognizeAddresses = True
        self.useExternalDictionary = True
        self._condition = threading.Condition()
        self._queue = deque()
        self._generation = 0
        self._closed = False
        self._paused = False
        self._player = nvwave.WavePlayer(
            channels=1,
            samplesPerSec=_RATE,
            bitsPerSample=16,
            outputDevice=config.conf["audio"]["outputDevice"],
        )
        try:
            self._engine = _loadEngine()
        except Exception:
            self._player.close()
            raise
        self._worker = threading.Thread(target=self._run, name="SynTalkSpeech", daemon=True)
        self._worker.start()
        filter_speechSequence.register(self._preserveSpeechBoundaries)

    def _preserveSpeechBoundaries(self, sequence):
        if getSynth() is not self:
            return sequence
        sequence = _joinSplitRepetitions(sequence)
        preserveQueueBoundaries = _hasEmptyPause(sequence)
        if self.paragraphPause or preserveQueueBoundaries:
            sequence = _preserveParagraphLayout(sequence, preserveQueueBoundaries)
        result = []
        spell = False
        hasPrecedingText = False
        followsLineEnd = False
        for item in sequence:
            if isinstance(item, CharacterModeCommand):
                spell = item.state
            elif isinstance(item, str):
                endsLine = _LINE_ENDING.search(item) is not None
                if not spell and not self.readSeparators and not _VOICE_CONTROL.search(item):
                    # Let NVDA process the actual symbol, and recover the mixed number if it uses the standard name.
                    item = _MIXED_FRACTION.sub(_markMixedFraction, item)
                if not spell and _STANDALONE_IY.search(item):
                    # NVDA can replace address separators with spaces before the native parser runs.
                    item = _preserveStandaloneIy(item)
                # NVDA converts CR and LF to spaces and can remove quotation marks.
                if self.paragraphPause and not preserveQueueBoundaries:
                    item = _INNER_BLANK_LINE.sub("\u2029", item)
                if self.inflection:
                    item = _QUOTATION_COLON.sub("\\1\u2063", item)
                    if not spell and not _VOICE_CONTROL.search(item):
                        if followsLineEnd and _STARTS_DIALOGUE.match(item):
                            item = _CADENCE_MARKERS["."] + " " + item.lstrip(" \t")
                        item = _LINE_BEFORE_DIALOGUE.sub(r"\g<0>" + _CADENCE_MARKERS["."] + " ", item)
                        # NVDA can replace a mark with a space or speak its name before the ellipsis.
                        item = _ELLIPSIS_ENDING.sub(
                            lambda match: _CADENCE_MARKERS["?" if "?" in match[0] else "!"] + match[0], item
                        )
                        if hasPrecedingText and (marks := _LEADING_TERMINAL_MARKS.match(item)):
                            run = marks[1]
                            mark = "?" if "?" in run else "!" if "!" in run else "."
                            # Preserve the tone even if NVDA drops or names a separately supplied mark.
                            item = _CADENCE_MARKERS[mark] + " " + item.lstrip(" \t")
                        elif hasPrecedingText and (mark := _LEADING_CLAUSE_MARK.match(item)):
                            item = _CADENCE_MARKERS[mark[1]] + " " + item.lstrip(" \t")
                if not _HARD_SPACES.isdisjoint(item):
                    # Keep the original space visible to NVDA's symbol processor.
                    item = item.translate(_PRESERVE_HARD_SPACES)
                stripped = item.rstrip()
                if stripped:
                    hasPrecedingText = not spell and stripped[-1].isalnum()
                    followsLineEnd = endsLine
                elif endsLine:
                    followsLineEnd = True
                if not spell and "\\" in item:
                    item = _protectVoiceControls(item, preserveQueueBoundaries)
                if preserveQueueBoundaries and not spell:
                    # NVDA trims layout at the edges of each speech item.
                    # Preserve a sentence boundary before a protected trailing space.
                    item = re.sub(r"(?<!\.)\.(?=[ \t]+$)", _QUEUE_PERIOD_MARKER, item)
                    item = item.replace("\r\n", _QUEUE_LINE_END).replace("\n", _QUEUE_LINE_END)
                    item = item.replace("\u2029", _PARAGRAPH_MARKER).replace("\f", _PARAGRAPH_MARKER)
                    item = _QUEUE_EDGE_SPACES.sub(lambda match: match[0].translate(_PROTECT_QUEUE_SPACES), item)
            elif isinstance(item, BreakCommand) and item.time > 0:
                hasPrecedingText = False
                followsLineEnd = False
            result.append(item)
        return result

    def _getAvailableVoices(self):
        return OrderedDict(((_VOICE, VoiceInfo(_VOICE, self.description, "pl_PL")),))

    def _get_voice(self):
        return _VOICE

    def _set_voice(self, identifier):
        if identifier != _VOICE:
            log.debug("Ignoring an obsolete SynTalk voice ID: %s", identifier)

    def _get_rate(self):
        return self._rate

    def _set_rate(self, value):
        self._rate = max(0, min(100, value))

    def _get_rateBoost(self):
        return self._rateBoost

    def _set_rateBoost(self, value):
        self._rateBoost = value

    def _get_pitch(self):
        return self._pitch

    def _set_pitch(self, value):
        self._pitch = max(0, min(100, value))

    def _get_inflection(self):
        return self._inflection

    def _set_inflection(self, value):
        self._inflection = max(0, min(100, value))

    def _get_volume(self):
        return self._volume

    def _set_volume(self, value):
        self._volume = max(0, min(100, value))

    def _get_availableNumberreadings(self):
        return OrderedDict((key, VoiceInfo(key, label)) for key, label in (
            ("whole", _label("Whole numbers", "Pełne liczby")),
            ("digits", _label("Digit by digit", "Cyfra po cyfrze")),
        ))

    def _get_availableRepetitionreadings(self):
        return OrderedDict((key, VoiceInfo(key, label)) for key, label in (
            ("count", _label("Say the count and character", "Podaj liczbę powtórzeń i znak")),
            ("literal", _label("Say every character", "Czytaj każdy znak")),
            ("ordinary", _label("Read as ordinary text (SynTalk 1.6)", "Czytaj jako zwykły tekst (SynTalk 1.6)")),
        ))

    def _get_availableDatereadings(self):
        return OrderedDict((key, VoiceInfo(key, label)) for key, label in (
            ("calendar", _label("Calendar date", "Data kalendarzowa")),
            ("written", _label("Numbers and separators", "Liczby i separatory")),
            ("system", _label("Windows short date format", "Krótki format daty Windows")),
        ))

    def _get_availableTimereadings(self):
        return OrderedDict((key, VoiceInfo(key, label)) for key, label in (
            ("24h", _label("24-hour clock", "Zegar 24-godzinny")),
            ("12h", _label("12-hour clock", "Zegar 12-godzinny")),
            ("colloquial24h", _label("Colloquial, 24-hour clock", "Potocznie, zegar 24-godzinny")),
            ("colloquial12h", _label("Colloquial, 12-hour clock", "Potocznie, zegar 12-godzinny")),
            ("written", _label("Numbers and separators", "Liczby i separatory")),
        ))

    def _get_availableWordrhythms(self):
        return OrderedDict((key, VoiceInfo(key, label)) for key, label in (
            ("fluent", _label("Fluent", "Płynny")),
            ("separated", _label("Pause between words", "Z pauzami między słowami")),
        ))

    def speak(self, speechSequence):
        with self._condition:
            if self._closed:
                return
            flags = _SYMBOLS_PROCESSED_FLAG | _MARKED_IY_ONLY_FLAG
            flags |= int(self.numberReading == "digits") | _REPETITION_READING_FLAGS.get(self.repetitionReading, 0)
            flags |= _IY_RINGING_FLAG if self.classicRinging else _IY_LETTERS_FLAG
            flags |= _TIME_READING_FLAGS.get(self.timeReading, 0)
            if self.dateReading == "written":
                flags |= _READ_DATE_AS_WRITTEN_FLAG
            elif self.dateReading == "system":
                flags |= _SYSTEM_DATE_FLAG
            if self.wordRhythm == "separated":
                flags |= _SEPARATE_WORDS_FLAG
            if self.readSeparators:
                flags |= _READ_SEPARATORS_FLAG
            if self.fullNasalVowels:
                flags |= _FULL_NASAL_VOWELS_FLAG
            if not self.spellAbbreviations:
                flags |= _DISABLE_ABBREVIATIONS_FLAG
            if not self.contextualAbbreviations:
                flags |= _DISABLE_CONTEXTUAL_ABBREVIATIONS_FLAG
            if not self.recognizeAddresses:
                flags |= _DISABLE_ADDRESS_RECOGNITION_FLAG
            if not self.useExternalDictionary:
                flags |= _DISABLE_EXTERNAL_DICTIONARY_FLAG
            options = (self.wordPause, self.sentencePause, self.paragraphPause, self.inflection, flags)
            request = (self._generation, tuple(speechSequence), self.rate, self.pitch, self.volume, self.rateBoost, options)
            self._queue.append(request)
            self._condition.notify()

    def _current(self, generation):
        return not self._closed and generation == self._generation

    def _requireCurrent(self, generation):
        if not self._current(generation):
            raise _Cancelled

    def cancel(self):
        with self._condition:
            self._generation += 1
            self._paused = False
            self._queue.clear()
            self._condition.notify_all()
        self._player.stop()

    def pause(self, switch):
        with self._condition:
            if self._closed:
                return
            self._player.pause(switch)
            self._paused = switch
            self._condition.notify_all()

    def terminate(self):
        filter_speechSequence.unregister(self._preserveSpeechBoundaries)
        with self._condition:
            self._closed = True
            self._condition.notify_all()
        try:
            self.cancel()
        finally:
            self._worker.join()
            try:
                self._engine.close()
            finally:
                self._player.close()

    def _waitForPlayback(self, generation):
        with self._condition:
            self._condition.wait_for(lambda: not self._current(generation) or not self._paused)
            self._requireCurrent(generation)

    def _render(self, text, consume, options=None, questionLead=None, state=None, lookahead="", cadence=None,
                changePitch=None, independentPitchFactor=1, queueState=None):
        self._engine.render(text, consume, options, questionLead, state, lookahead, cadence, changePitch,
                            independentPitchFactor, queueState)

    def _feed(self, pcm, generation):
        for offset in range(0, len(pcm), _BUFFER_BYTES):
            self._waitForPlayback(generation)
            self._player.feed(pcm[offset:offset + _BUFFER_BYTES])
            if not self._current(generation):
                self._player.stop()
                raise _Cancelled

    def _speak(self, generation, sequence, rate, pitch, volume, rateBoost=False, options=None):
        spell = False
        processor = None
        speechState = SpeechState()
        legacyQueue = _hasEmptyPause(sequence)
        queueState = QueueState() if legacyQueue else None
        questionLead = ctypes.c_uint() if options and options[3] else None
        cadence = CadenceState() if questionLead is not None else None
        phraseEnd = set()
        if questionLead is not None or legacyQueue:
            hasFollowingText = False
            for index in range(len(sequence) - 1, -1, -1):
                item = sequence[index]
                if isinstance(item, BreakCommand) and item.time > 0:
                    hasFollowingText = False
                elif isinstance(item, str) and (item if legacyQueue else item.strip()):
                    if not hasFollowingText:
                        phraseEnd.add(index)
                    hasFollowingText = True
        spokenBoundaries = _spokenPunctuationBoundaries(self.language) if questionLead is not None else {}

        def finish():
            nonlocal processor
            if processor is not None:
                self._feed(processor.finish(), generation)
                processor = None

        def consume(pcm):
            self._feed(processor.process(pcm), generation)

        def shiftVoiced(samples, count):
            self._requireCurrent(generation)
            return processor.changePitch(samples, count)

        def prepareText(item, flags, readCharacters):
            readSeparators = bool(flags & _READ_SEPARATORS_FLAG)
            text = item.replace("\0", " ")
            if legacyQueue:
                text = text.replace(_PARAGRAPH_MARKER, "\f")
            elif text.startswith(_PARAGRAPH_MARKER):
                text = "\f" + text[1:]
            protectedControl = not spell and any(marker in text for marker in (
                _TAG_SENTINEL, _EMPTY_PAUSE_MARKER, _QUEUE_PERIOD_MARKER,
            ))
            if flags & _SYMBOLS_PROCESSED_FLAG and (legacyQueue or readSeparators or protectedControl):
                # NVDA appends two internal separator spaces after symbol processing.
                text = text.removesuffix("  ")
            if legacyQueue:
                text = text.translate(_RESTORE_QUEUE_SPACES).replace(_QUEUE_LINE_END, "\n")
            if protectedControl:
                text = _restoreVoiceControls(text)
            text = _RESTORE_HARD_SPACE.sub("\u00a0", text).replace(_HARD_SPACE_MARKER, "")
            if flags & _SYMBOLS_PROCESSED_FLAG:
                text = _FRACTION_MARKERS.sub("", _MARKED_FRACTION.sub(_restoreMixedFraction, text))
            if not legacyQueue and not readSeparators and not readCharacters and not _VOICE_CONTROL.search(text):
                text = text.strip(" \t\r\n")
            if spell:
                text = " ".join(text)
            if not spell and flags & _SYMBOLS_PROCESSED_FLAG:
                text = _RETAINED_DASH.sub(_restoreDashCadence, text)
                # NVDA's Unicode normalization folds nonbreaking spaces into ordinary spaces.
                if not readSeparators and not readCharacters and not _VOICE_CONTROL.search(text):
                    text = _NORMALIZED_NUMBER_GROUP.sub(lambda match: match[0].replace(" ", "\u00a0"), text)
                for spoken, replacement in spokenBoundaries.items():
                    # Speak NVDA's symbol name after the cadence it describes.
                    text = text.replace(spoken, replacement)
            return text

        def followingQueueContext(index, context, flags, readCharacters):
            for nextIndex in range(index + 1, len(sequence)):
                item = sequence[nextIndex]
                if isinstance(item, str):
                    following = prepareText(item, flags, readCharacters)
                    available = 192 - len(context.encode("utf-16-le", errors="surrogatepass")) // 2
                    end = _utf16PrefixLength(following, available)
                    context += following[:end]
                    if end < len(following):
                        return context, False
                elif isinstance(item, BreakCommand) and item.time > 0:
                    return context, True
                elif isinstance(item, CharacterModeCommand) and item.state != spell:
                    return context, False
            return context, True

        def followingContext(index):
            context = ""
            for nextIndex in range(index + 1, len(sequence)):
                item = sequence[nextIndex]
                if isinstance(item, str):
                    following = _RESTORE_HARD_SPACE.sub("\u00a0", item).replace(_HARD_SPACE_MARKER, "").lstrip(" \t")
                    if following.startswith(_PARAGRAPH_MARKER):
                        # The preceding native plan uses the paragraph to choose its final units.
                        remaining = context.rstrip() + "\f" + following[1:]
                        end = _utf16PrefixLength(remaining, 192)
                        return remaining[:end], False
                    if not following:
                        continue
                    following = _RETAINED_DASH.sub(_restoreDashCadence, following)
                    if following[0] != _DASH_CADENCE_MARKER and following[0] in _CADENCE_MARKERS.values():
                        # The next item alone owns the mark's spoken name and pause.
                        return (context + " " + following[0]).lstrip(), False
                    if any(char in item[:192] for char in "\\\r\n\f\0\u2029"):
                        return context.rstrip(), False
                    for spoken, replacement in spokenBoundaries.items():
                        following = following.replace(spoken, replacement)
                    following = following.rstrip(" \t")
                    if not following:
                        continue
                    if context:
                        context += " "
                    limit = 192 - len(context)
                    if len(following) > limit:
                        end = following.rfind(" ", 0, limit + 1)
                        return (context + following[:max(end, 0)]).rstrip(), False
                    context += following
                    if cadence is None or _SENTENCE_BOUNDARY.search(following) or len(context) >= 190:
                        return context, False
                    continue
                if isinstance(item, BreakCommand) and item.time <= 0:
                    continue
                if not isinstance(item, (PitchCommand, RateCommand, VolumeCommand, IndexCommand)):
                    return context.rstrip(), isinstance(item, BreakCommand) and item.time > 0
            return context.rstrip(), True

        for index, item in enumerate(sequence):
            self._requireCurrent(generation)
            if isinstance(item, str):
                chunkOptions = options
                flags = options[4] if options else 0
                if spell and flags & _READ_SEPARATORS_FLAG:
                    flags &= ~_READ_SEPARATORS_FLAG
                    chunkOptions = (*options[:4], flags)
                readSeparators = bool(flags & _READ_SEPARATORS_FLAG)
                text = prepareText(item, flags, bool(speechState.readCharacters))
                if not text:
                    continue
                separated = bool(flags & _SEPARATE_WORDS_FLAG)
                detectCountedRepetitions = not flags & (3 | _ORDINARY_REPETITIONS_FLAG)
                # The queue can carry the count and the SALS phase across a
                # native buffer boundary. Retain the normal text preparation.
                longRun = not legacyQueue and not spell and len(text) > _NATIVE_REPETITION_LIMIT and (
                    any(match.end() - match.start() >= _NATIVE_TEXT_LIMIT for match in _LONG_RUN.finditer(text))
                )
                if longRun:
                    queueState = QueueState()
                for chunk, gap, continuation, lookahead, coversText in _chunks(
                    text, options[0] if options else 0, separated, readSeparators,
                    bool(options and options[3]), bool(speechState.readCharacters), withLookahead=True, spell=spell,
                    countedRepetitionEnd=self._engine.countedRepetitionEnd if detectCountedRepetitions else None,
                    taggedRepetitionCut=(
                        self._engine.taggedRepetitionCut if detectCountedRepetitions and not (spell or readSeparators) else None
                    ),
                    legacyQueue=legacyQueue or longRun,
                ):
                    self._waitForPlayback(generation)
                    if processor is None:
                        processor = _PcmProcessor(rate, pitch, volume, rateBoost, voicedPitch=True)
                    if (not legacyQueue and not speechState.readCharacters and not readSeparators and "\f" not in chunk
                        and (questionLead is None or "," not in chunk) and all(
                        char in _PAUSES or char.isspace() for char in chunk
                    ) and not any(
                        sequence in chunk for sequence in ("...", "----")
                    )):
                        if "." in chunk or "…" in chunk:
                            speechState.abbreviationContext = 0
                            if questionLead is not None:
                                questionLead.value = 0
                                cadence.length = 0
                            consume(bytes(_RATE // 12 * 2))
                        continue
                    try:
                        reachesEnd = coversText and index in phraseEnd
                        if (legacyQueue or longRun) and not spell:
                            if coversText:
                                lookahead, reachesEnd = followingQueueContext(
                                    index, lookahead, flags, bool(speechState.readCharacters)
                                )
                        elif (not continuation and not lookahead and not spell
                                and not speechState.readCharacters
                                and ("\f" not in text or item.startswith(_PARAGRAPH_MARKER))
                                and len(chunk.encode("utf-16-le", errors="surrogatepass")) < 8192):
                            lookahead, coversPhrase = followingContext(index)
                            if (readSeparators or "\\" in text) and not lookahead.startswith("\f"):
                                lookahead = ""
                            if lookahead and not lookahead.startswith("\f"):
                                chunk += " "
                            if lookahead:
                                reachesEnd = coversPhrase
                        if chunkOptions is None:
                            queueOptions = (0, 0, 0, 0, _LEGACY_AUDIO_QUEUE_FLAG |
                                (0 if reachesEnd else _CONTINUES_UTTERANCE_FLAG)) if legacyQueue else None
                            self._render(chunk, consume, queueOptions, state=speechState, lookahead=lookahead,
                                         changePitch=shiftVoiced if processor.changePitch else None,
                                         independentPitchFactor=processor.independentPitchFactor, queueState=queueState)
                        else:
                            renderFlags = flags | (_LEGACY_AUDIO_QUEUE_FLAG if legacyQueue or longRun else 0)
                            continuesBeyondContext = (not reachesEnd if cadence is not None or legacyQueue or longRun
                                                      else continuation or bool(lookahead))
                            if continuesBeyondContext:
                                renderFlags |= _CONTINUES_UTTERANCE_FLAG
                            self._render(chunk, consume, (*chunkOptions[:4], renderFlags), questionLead, speechState,
                                         lookahead, cadence, shiftVoiced if processor.changePitch else None,
                                         processor.independentPitchFactor, queueState)
                        if gap and not legacyQueue and not speechState.readCharacters:
                            consume(bytes(gap * 2))
                    except (OSError, RuntimeError):
                        self._requireCurrent(generation)
                        speechState.abbreviationContext = 0
                        if legacyQueue:
                            queueState = QueueState()
                        if questionLead is not None:
                            questionLead.value = 0
                            cadence.length = 0
                        finish()
                        log.warning("SynTalk skipped a fragment after a synthesis error", exc_info=True)
                if longRun:
                    queueState = None
            elif isinstance(item, IndexCommand):
                finish()
                self._waitForPlayback(generation)
                self._player.sync()
                self._waitForPlayback(generation)
                synthIndexReached.notify(synth=self, index=item.index)
            elif isinstance(item, BreakCommand) and item.time > 0:
                finish()
                speechState.abbreviationContext = 0
                if legacyQueue:
                    queueState = QueueState()
                if questionLead is not None:
                    questionLead.value = 0
                    cadence.length = 0
                remaining = item.time * _RATE // 1000 * 2
                while remaining:
                    count = min(remaining, _BUFFER_BYTES)
                    self._feed(bytes(count), generation)
                    remaining -= count
            elif isinstance(item, CharacterModeCommand):
                spell = item.state
                if cadence is not None:
                    cadence.length = 0
            elif isinstance(item, PitchCommand):
                finish()
                pitch = max(0, min(100, item.newValue))
            elif isinstance(item, RateCommand):
                finish()
                rate = max(0, min(100, item.newValue))
            elif isinstance(item, VolumeCommand):
                finish()
                volume = max(0, min(100, item.newValue))
        finish()
        self._waitForPlayback(generation)
        self._player.idle()

    def _run(self):
        while True:
            with self._condition:
                self._condition.wait_for(lambda: self._closed or self._queue)
                if self._closed:
                    return
                request = self._queue.popleft()
            generation = request[0]
            try:
                self._speak(*request)
            except _Cancelled:
                continue
            except Exception:
                log.error("SynTalk synthesis failed", exc_info=True)
            finally:
                if self._current(generation):
                    synthDoneSpeaking.notify(synth=self)
