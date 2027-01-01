"""Verify the standalone package and exercise its in-process renderer."""

import ast
from concurrent.futures import ThreadPoolExecutor
import ctypes
import hashlib
import importlib.util
import math
import struct
import sys
import tempfile
import unicodedata
import zipfile
from pathlib import Path


def verify(bundle, workspace):
    with zipfile.ZipFile(bundle) as archive, tempfile.TemporaryDirectory(dir=workspace) as temp:
        expected = {
            "manifest.ini", "synthDrivers/syntalk.py", "doc/en/readme.html", "doc/pl/readme.html",
            "synthDrivers/_syntalkNative.py", "engine/x86/SynTalkNative.dll", "engine/x64/SynTalkNative.dll",
            "engine/runtime/pln_11.als", "engine/runtime/pln_22.als", "engine/runtime/client.exp",
            "synthDrivers/_syntalkSonic.py", "engine/Sonic-LICENSE.txt",
            "engine/x86/SynTalkSonic.dll", "engine/x64/SynTalkSonic.dll",
        }
        if set(archive.namelist()) != expected or archive.testzip() is not None:
            raise RuntimeError("The add-on archive is invalid")
        ast.parse(archive.read("synthDrivers/syntalk.py"))
        for arch, machine in (("x86", 0x14C), ("x64", 0x8664)):
            for name in ("SynTalkNative.dll", "SynTalkSonic.dll"):
                executable = archive.read(f"engine/{arch}/{name}")
                pe_offset, = struct.unpack_from("<I", executable, 0x3C)
                if executable[:2] != b"MZ" or struct.unpack_from("<H", executable, pe_offset + 4)[0] != machine:
                    raise RuntimeError(f"The {arch} {name} has the wrong machine type")
        archive.extractall(temp)
        engine = Path(temp) / "engine"
        spec = importlib.util.spec_from_file_location(
            "_syntalkNative", Path(temp) / "synthDrivers" / "_syntalkNative.py",
        )
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        arch = "x64" if struct.calcsize("P") == 8 else "x86"
        verify_sonic(Path(temp), engine / arch / "SynTalkSonic.dll")
        library = module.loadLibrary(engine / arch / "SynTalkNative.dll")
        voice = module.NativeVoice(library, engine / "runtime")

        def render(text, options=None, question_lead=None, state=None, pitch_factor=1):
            blocks = []
            if pitch_factor == 1:
                voice.render(text, blocks.append, options, question_lead, state)
            else:
                voice.render(text, blocks.append, options, question_lead, state,
                             changePitch=lambda _samples, _count: 1, independentPitchFactor=pitch_factor)
            return b"".join(blocks)

        assert render("Ola\rOla ma psa.") == render("OlaOla ma psa.")
        assert render("Ola\r\nOla ma psa.") == render("Ola\nOla ma psa.")
        assert render("Ola\vOla ma psa.") == render("Ola Ola ma psa.")
        assert render("\r") == b""
        half = "pół"
        mixed = "pięć i pół"
        assert render("½") == render(half)
        assert render("5½") == render("5 ½") == render("5\u202f½") == render(mixed)
        assert render("-½") == render("minus " + half)
        assert render("-5½") == render("minus " + mixed)
        assert render("5½. Ala") == render(mixed + ". Ala")
        assert render("2⅔ kg") == render("dwa i dwie trzecie kg")
        assert render("⅚") == render("pięć szóstych")
        assert render("⅞") == render("siedem ósmych")
        assert render("½½½½") == render(" ".join([half] * 4))
        assert render("1\u00a0234½") == render("tysiąc dwieście trzydzieści cztery i pół")
        assert render("25½", (0, 0, 0, 0, 1)) == render("dwa pięć i pół")
        legacy_unicode = (0, 0, 0, 0, 1 << 24)
        for glyphs, legacy in (("5½", "51"), ("⅓", "?"), ("1⁄2", "1/2")):
            assert render(glyphs, legacy_unicode) == render(legacy, legacy_unicode)
        short_pause = render(r"\pau=25000\ Ala")
        maximum_pause = render(r"\pau=60000\ Ala")
        assert len(short_pause) == 558588 * 2 and len(maximum_pause) == 1330338 * 2
        assert maximum_pause == bytes((1330338 - 558588) * 2) + short_pause
        assert render(r"\pau=99999\ Ala") == maximum_pause

        try:
            for name in ("s", "si", "sz", "c", "ci", "cz", "f", "k"):
                isolated = f"\\Alf=({name})\\ "
                plain, lowered, raised = (render(isolated, pitch_factor=factor) for factor in (1, 0.5, 2.5))
                assert len(plain) == len(lowered) == len(raised) and any(plain), name
                if name in ("f", "k"):
                    assert plain == raised == lowered, name
                else:
                    assert plain != raised and plain != lowered, name
                    assert plain[:2] == raised[:2] == lowered[:2] and plain[-2:] == raised[-2:] == lowered[-2:], name
            try:
                render(r"\Alf=(si)\ ", pitch_factor=float("nan"))
            except RuntimeError as error:
                assert "status 1" in str(error), error
            else:
                raise RuntimeError("The packaged engine accepted a nonfinite pitch factor")

            texts = ("a", "Zażółć gęślą jaźń.", "Pójdźże, kiń tę chmurność w głąb flaszy. " * 6,
                     "Słowo 😀 tekst.", "JAWS, jaws.", "Spotkanie 17.10.2026 o 12:34.", "café ή tekst.")
            reference = [render(text) for text in texts]
            if any(len(pcm) < 2000 or len(pcm) % 2 for pcm in reference):
                raise RuntimeError("The packaged engine returned invalid PCM")
            for sentence in texts[1:3]:
                if render(unicodedata.normalize("NFD", sentence)) != render(sentence):
                    raise RuntimeError("Decomposed Polish changed the packaged engine's audio")
            for prefix in ("", '("', "\u201e"):
                pair = "i\u0105" * 1750
                for token in (pair, unicodedata.normalize("NFD", pair)):
                    if voice.countedRepetitionEnd(prefix + token + "\U0001f600 i dalej.") != len(prefix + token):
                        raise RuntimeError("The repetition boundary lost its Unicode source position")
            if voice.countedRepetitionEnd("67" * 2500) or voice.countedRepetitionEnd("iy" * 5000):
                raise RuntimeError("The repetition scanner accepted unmatched input or exceeded its buffer")
            repetition = "5.11111111 i dalej."
            counted, literal, digits = (
                render(repetition, (0, 0, 0, 0, flags)) for flags in (512, 514, 513)
            )
            if len(counted) >= min(len(literal), len(digits)):
                raise RuntimeError("The engine ignored the repetition or digit setting after a dot")
            text = "Ala ma kota"
            if len(render(r"Ala \pau=150\ ma kota")) - len(render(text)) != 6614:
                raise RuntimeError("The historical pause did not insert 3307 samples")
            if render(r"Ala \mrk=42\ ma kota") != render(text):
                raise RuntimeError("The historical bookmark affected the spoken audio")
            for setting, words in (
                ("Pit=215", text), ("Spd=57", text), ("Vol=10000", text), ("Pro=0", "id\u0119 przez k\u0105t."),
                ("RmW=1", text), ("RmS=1", "kot ma nos"),
            ):
                command = f"\\{setting}\\"
                state = module.SpeechState()
                plain = render(words)
                expected = render(command + words)
                assert expected != plain and render(command, state=state) == b"", setting
                assert render(words, state=state) == expected, setting
                assert render("\\Rst\\" + words, state=state) == plain, setting
                assert render(words, state=state) == plain, setting
            state = module.SpeechState()
            def cancel(_block):
                raise InterruptedError("cancelled")
            try:
                voice.render(r"\Pit=215\Ala ma kota.", cancel, state=state)
            except InterruptedError:
                pass
            else:
                raise RuntimeError("The PCM callback failed to cancel synthesis")
            assert render(text, state=state) == render(text), "A cancelled buffer committed its voice settings"
            for unicode_text, plain_text in (("3 m\xb2", "3 m2"), ("\u2212123", "-123"), ("\xa3123", "el 123")):
                if render(unicode_text) != render(plain_text):
                    raise RuntimeError(f"Incorrect rendering of {unicode_text!r}")
            for joiner in ("\u200c", "\u200d", "\u2060"):
                assert render(f"syn{joiner}teza.") == render("synteza.")
                assert render(f"12{joiner}34.") == render("1234.")
                assert render(f"po {joiner}kolacji.") == render("po kolacji.")
                assert render(r"\RmS=1\syn" + joiner + "teza.") == render(r"\RmS=1\synteza.")
            assert render("syn\u200bteza.") == render("syn teza.")
            assert render("syn\u200bteza.") != render("synteza.")
            clock = "23:58"
            for flags, sample_count in ((0, 63836), (4, 59603), (12, 44911)):
                if len(render(clock, (0, 0, 0, 0, flags))) != 2 * sample_count:
                    raise RuntimeError(f"Incorrect clock audio for render flags {flags}")
            if len(render("13:25", (0, 0, 0, 0, 8))) != 2 * 45794:
                raise RuntimeError("The clock did not use 12 hours")
            if render(clock, (0, 0, 0, 0, 13)) != render(clock, (0, 0, 0, 0, 1)):
                raise RuntimeError("The clock format overrode digit-by-digit reading")
            digits = (0, 0, 0, 0, 1)
            if len(render("123", digits)) != 2 * 29144:
                raise RuntimeError("Incorrect digit-by-digit timing")
            for gap in ("\u00a0", "\u202f"):
                assert render(f"1{gap}234,56") == render("1234,56")
                assert render(f"-1{gap}234,56") == render("-1234,56")
                assert render(f"1{gap}234,56", digits) == render("1234,56", digits)
                assert render(f"1{gap}24") != render("124")
                assert render(f"po{gap}kolacji.") != render("po kolacji.")
                assert render(r"\RmS=1\Ala" + gap + "ma") == render(r"\RmS=1\Alama")
            for pound_text in ("Ala£ma", r"\RmS=1\Ala£\RmS=0\ma kota.", r"\RmS=1\a£a£a£a£ma"):
                assert render(pound_text) == render(pound_text.replace("£", "L"))
            assert render("0002,05") == render("2,05")
            assert render("0002,05", digits) != render("2,05", digits)
            assert render("-001,05") == render("-1,05")
            assert render("-001,05", digits) != render("-1,05", digits)
            nvda_text = (0, 0, 0, 0, 512)
            for left, right in (("po", "kolacji."), ("brat", "gra."), ("mama.", "Ola."),
                                ("chleb", "dla mamy."), ("mama", "Ola.")):
                parts = []
                voice.render(left + " ", parts.append, (0, 0, 0, 0, 1536), lookahead=right)
                assert b"".join(parts) + render(right, nvda_text) == render(left + " " + right, nvda_text)
            state = module.SpeechState()
            spoken = []
            voice.render("Ala ", spoken.append, (0, 0, 0, 0, 1024), state=state,
                         lookahead="\\Vol=10000\\ ma kota.")
            assert state.gain == 65536
            assert b"".join(spoken) != render("Ala ma kota.")
            legacy_queue = 1 << 22
            ignored = []
            voice.render("", ignored.append, (0, 0, 0, 0, legacy_queue),
                         lookahead="Ola.", state=module.SpeechState(), queueState=module.QueueState())
            assert not ignored
            for first, last in (
                ("\\Pau=0\\ Ala ", "ma kota. Ola."),
                ("Ala ", "\\Pau=0\\ ma kota. Ola."),
                ("\\Pau=0\\ " + "Ala ma kota " * 135, "Ala ma kota " * 15 + "\nOla."),
            ):
                state = module.SpeechState()
                queue = module.QueueState()
                spoken = []
                voice.render(first, spoken.append, (0, 0, 0, 0, legacy_queue | 1024), state=state,
                             lookahead=last, queueState=queue)
                voice.render(last, spoken.append, (0, 0, 0, 0, legacy_queue), state=state, queueState=queue)
                assert b"".join(spoken) == render(first + last, (0, 0, 0, 0, legacy_queue)), (first[-30:], last[:30])
            for token, flags in (("u", 0), ("2a", 0), ("01", 1), ("iy", 1 << 19), ("yi", 1 << 19)):
                phrase = "\\Pit=161\\ Ala. " + (token * 310)[:310] + " Ola."
                queue = module.QueueState()
                state = module.SpeechState()
                spoken = []
                for start in range(0, len(phrase), 91):
                    end = start + 91
                    continuation = 1024 if end + 192 < len(phrase) else 0
                    voice.render(phrase[start:end], spoken.append, (0, 0, 0, 0, flags | legacy_queue | continuation),
                                 lookahead=phrase[end:end + 192], queueState=queue, state=state)
                assert b"".join(spoken) == render(phrase, (0, 0, 0, 0, flags | legacy_queue)), token
            for phrase, preview in (
                ("Ala. " + "b" * 196 + " \\Rst\\\\RmW=1\\ Ola.", 192),
                ("W szkole " + "w " * 17 + " \\Mrk=4\\ Ola.", 4),
                ("W szkole " + "Ala " * 9 + " \\RmW=1\\\\Rst\\ Ola.", 16),
            ):
                queue = module.QueueState()
                state = module.SpeechState()
                spoken = []
                for start in range(0, len(phrase), 3):
                    end = start + 3
                    continuation = 1024 if end + preview < len(phrase) else 0
                    voice.render(phrase[start:end], spoken.append, (0, 0, 0, 0, legacy_queue | continuation),
                                 lookahead=phrase[end:end + preview], queueState=queue, state=state)
                assert b"".join(spoken) == render(phrase, (0, 0, 0, 0, legacy_queue)), (phrase, preview)
            for prefix, token, length, step in (("Ala. ", "iy", 23, 3), ("i ", "yi", 129, 3),
                                                ("Ola i ", "iy", 401, 177), ("na ", "yi", 400, 177)):
                phrase = prefix + "\uf8f7" + (token * length)[:length] + " Ola."
                queue = module.QueueState()
                state = module.SpeechState()
                spoken = []
                flags = legacy_queue | (1 << 9) | (1 << 19) | (1 << 21)
                for start in range(0, len(phrase), step):
                    end = start + step
                    continuation = 1024 if end + 192 < len(phrase) else 0
                    voice.render(phrase[start:end], spoken.append, (0, 0, 0, 0, flags | continuation),
                                 lookahead=phrase[end:end + 192], queueState=queue, state=state)
                assert b"".join(spoken) == render(phrase, (0, 0, 0, 0, flags)), (prefix, token, length)
            for prefix, token, length in (("Ala ", "u", 800), ("W szkole ", "2a", 1600), ("Ala ", "3", 801)):
                phrase = prefix + (token * length)[:length] + " Ola."
                queue = module.QueueState()
                state = module.SpeechState()
                spoken = []
                for start in range(0, len(phrase), 177):
                    end = start + 177
                    continuation = 1024 if end + 192 < len(phrase) else 0
                    voice.render(phrase[start:end], spoken.append, (0, 0, 0, 0, legacy_queue | continuation),
                                 lookahead=phrase[end:end + 192], queueState=queue, state=state)
                assert b"".join(spoken) == render(phrase, (0, 0, 0, 0, legacy_queue)), (prefix, token)
            for fragments in (
                ("\\Pau=0\\ Ala.", "?! ", "Ola."),
                ("\\Pau=0\\ Ala. ", "?! ", "Ola."),
                ("\\Pau=0\\ Ala.\t", " ", "Ola."),
                ("\\Pau=0\\ Ala .", " ", "Ola."),
                ("\\Pau=0\\ Ala.", "\t", "Ola."),
            ):
                for flags in (legacy_queue, legacy_queue | 256, legacy_queue | 384):
                    state = module.SpeechState()
                    queue = module.QueueState()
                    spoken = []
                    for index, fragment in enumerate(fragments):
                        voice.render(fragment, spoken.append, (0, 0, 0, 0, flags), state=state,
                                     lookahead="".join(fragments[index + 1:]), queueState=queue)
                    assert b"".join(spoken) == render("Ola.", (0, 0, 0, 0, flags)), fragments
            for ending in ("Ola.", "Ola?", "Ola!", "Ola .", "Ola ?", "Ola !", "123.", "1/2."):
                for flags in (legacy_queue, legacy_queue | 128, legacy_queue | 512):
                    phrase = "\\Pau=0\\ Ala. " + ending
                    options = (0, 0, 0, 0, flags)
                    state = module.SpeechState()
                    queue = module.QueueState()
                    spoken = []
                    voice.render(phrase[:-1], spoken.append, options, state=state,
                                 lookahead=phrase[-1], queueState=queue)
                    voice.render(phrase[-1], spoken.append, options, state=state, queueState=queue)
                    assert b"".join(spoken) == render(phrase, options), (ending, flags)
            for first, last in (
                ("Ala ma kota \\Pau=0\\ ", "i czyta. Adam czeka."),
                ("\\Pau=0\\ Ala?W ", "szkole. Ola czyta."),
            ):
                options = (0, 0, 0, 0, legacy_queue)
                state = module.SpeechState()
                queue = module.QueueState()
                spoken = []
                voice.render(first, spoken.append, options, state=state, lookahead=last, queueState=queue)
                voice.render(last, spoken.append, options, state=state, queueState=queue)
                assert b"".join(spoken) == render(first + last, options), (first, last)
            queue = module.QueueState()
            try:
                voice.render("\\Pau=0\\ Ala. Ola.", cancel, (0, 0, 0, 0, legacy_queue | 1024), queueState=queue)
            except InterruptedError:
                assert (queue.bufferedBytes, queue.parserIterations) == (0, 0)
            else:
                raise RuntimeError("The PCM callback failed to cancel a legacy queue")
            for left, right in (
                ("ABC mama mama ", "mama W maju i Z domu."),
                ("ABC mama mama ", "- W maju i Z domu."),
                ("ABC mama. ", "mama W maju i Z domu."),
            ):
                state = module.SpeechState()
                spoken = []
                voice.render(left, spoken.append, (0, 0, 0, 0, 1536), state=state, lookahead=right)
                assert b"".join(spoken) + render(right, nvda_text, state=state) == render(left + right, nvda_text)
            assert render("(1.) Kat", nvda_text) == render("(1) Kat", nvda_text)
            assert len(render("1., 2., 3.", nvda_text)) == 2 * 41016
            assert render("5 \u2103") == render("5 \u00b0C")
            assert render("2\u00d74") == render("2 \u00d7 4")
            assert render("2\u00d74") != render("2\u00d74", (0, 0, 0, 0, 131072))
            long_tail = "2,098765432101234567890001"
            for options in (None, digits):
                tail = render(long_tail, options)
                assert tail != render(long_tail[:-1], options)
                assert render(f"{long_tail}. Ala.", options).endswith(render("Ala.", options))
            separated = len(render(text, (0, 0, 0, 0, 16)))
            if separated != 2 * 25764:
                raise RuntimeError("Incorrect separated word rhythm")
            if len(render(text, (90, 0, 0, 0, 16))) - separated != 4 * (22050 * 90 // 1000):
                raise RuntimeError("The additional word pause did not combine with the selected rhythm")
            for command in ("\\Rst\\", "\\RmW=0\\"):
                utterance = "Ala i Ola"
                if render(command + " " + utterance, (0, 0, 0, 0, 16)) != render(utterance):
                    raise RuntimeError(f"The historical {command} control did not restore fluent speech")
            for text, flags, expected in (
                ("17.10.2026", 32, 120847), ("17.10.2026", 64, 114101),
                ("23:58", 32, 63836), ("23:58", 64, 80201),
                ("Ala, Ola", 128, 41262), ("Ala, Ola", 384, 64802),
                ("Ala  ma kota", 256, 93310), ("Ala\u00a0ma kota", 256, 46096),
                (" ", 256, 23404),
                ("kąt", 4096, 8822), ("idę", 4096, 8850), ("17.10.2026", 4096, 113704),
                ("ABC DEF.", 8192, 14254), ("np.", 8192, 17950), ("USB", 8192, 7300),
                ("www.example.pl", 16384, 87414), ("10.0.0.1", 16384, 90112),
                (":-)", 0, 20871), (":-|", 32768, 34031),
            ):
                if len(render(text, (0, 0, 0, 0, flags))) != 2 * expected:
                    raise RuntimeError(f"Incorrect audio for {text!r} with flags {flags}")
            nasal = "idę"
            if render("\\Pro=0\\" + nasal) != render(nasal, (0, 0, 0, 0, 4096)):
                raise RuntimeError("The historical Pro control did not preserve the nasal vowel")
            if render("\\Rst\\" + nasal, (0, 0, 0, 0, 4096)) != render(nasal):
                raise RuntimeError("The historical Rst control did not restore the default nasal pronunciation")
            for text, options, pause_ms in (
                ("Ala ma kota", (90, 0, 0, 0, 0), 180),
                ("Ala ma kota.", (0, 200, 0, 0, 0), 200),
                ("Ala ma kota\fBartek ma psa", (0, 0, 300, 0, 0), 300),
            ):
                if abs(len(render(text, options)) - len(render(text)) - 44100 * pause_ms // 1000) > 4:
                    raise RuntimeError(f"Incorrect custom pause for {text!r}")
            literal = (0, 0, 0, 0, 2)
            if render("123", digits) == render("123") or render("11111111", digits) == render("11111111"):
                raise RuntimeError("Digit mode did not read each digit")
            for text in ("uuuuuu", "uououououo", "........"):
                if render(text, literal) == render(text):
                    raise RuntimeError(f"Literal repetitions were counted for {text!r}")
            contour = (0, 0, 0, 100, 0)
            neutral = render("Czy to działa.")
            if neutral != render("Czy to działa?") or render("Czy to działa.", contour) == render("Czy to działa?", contour):
                raise RuntimeError("Sentence punctuation did not select the intonation contour")
            if render("Czy to działa", contour) == neutral:
                raise RuntimeError("A plain utterance did not use the inflection setting")
            question_lead = ctypes.c_uint()
            render("A gdzie naprawdę", (0, 0, 0, 100, 1024), question_lead)
            if not question_lead.value:
                raise RuntimeError("The unfinished question lost its opening")
            tail = "zostanie nasza mama?"
            if render(tail, contour, question_lead) == render(tail, contour) or question_lead.value:
                raise RuntimeError("The question contour lost or retained its context outside the phrase")
            processed = (0, 0, 0, 0, 512)
            for text in ("nie-ma", "nie'ma"):
                if render(text, processed) == render(text):
                    raise RuntimeError(f"Native punctuation handling ignored NVDA's symbols-processed mode for {text!r}")
            if render("nie\u2019ma") != render("nie ma"):
                raise RuntimeError("The historic curly apostrophe must keep the accent without adding its name")
            if render("Ala? Ola", processed) != render("Ala. Ola", processed):
                raise RuntimeError("A preserved question mark was spoken as a word")
            if render(":-)", processed) == render(":-)") or render("Ala :-) Ola", processed) != render(
                "Ala :-) Ola", (0, 0, 0, 0, 512 | 32768),
            ):
                raise RuntimeError("The engine overrode NVDA's pronunciation of an emoticon")
            if render("iyiyiyiyiyiyiyiyiy", processed) != render("iyiyiyiyiyiyiyiyiy"):
                raise RuntimeError("The historic iy repetition changed in the NVDA path")
            if render(r"\RmS=1\Ala? ola", processed) != render(r"\RmS=1\Alaola", processed):
                raise RuntimeError("Historical character reading overrode NVDA's symbol level")
            special_symbols = "\u201e\u2122\u00a9\u00ae\u00b1\u00b5"
            for options in (None, processed):
                if render(r"\RmS=1\Ala" + special_symbols + "ma", options) != render(r"\RmS=1\Alama", options):
                    raise RuntimeError("Historical character reading pronounced unsupported symbols")
            if render("Ala" + special_symbols + "ma") == render("Alama"):
                raise RuntimeError("Historical character reading changed the prose dictionary")
            if len(render(r"\RmS=1\Ala ma kota")) != 2 * 76530 or len(render(r"\RmW=1\Ala ma kota")) != 2 * 25764:
                raise RuntimeError("Historical character or word reading is missing")
            if len(render("Ala W ma", processed)) != 2 * 27830 or render("Ala W ma", (0, 0, 0, 0, 512 | 8192)) != render(
                "Ala w ma", processed,
            ):
                raise RuntimeError("Contextual abbreviation did not respect the abbreviation setting")
            windows_date = (0, 0, 0, 0, 2048)
            if render("12:34", windows_date) != render("12:34"):
                raise RuntimeError("The Windows date mode changed the time format")
            picture = ctypes.create_unicode_buffer(64)
            if ctypes.windll.kernel32.GetLocaleInfoEx(None, 0x1F, picture, len(picture)) and picture.value == "d.MM.yyyy":
                if len(render("2024.01.02", windows_date)) != 2 * 122674:
                    raise RuntimeError("The engine did not use the Windows day-first format")
                if len(render("1.2.2024", windows_date)) != 2 * 100692:
                    raise RuntimeError("A day-first date was not recognized")
            dictionary = archive.read("engine/runtime/client.exp").decode("cp1250")
            entries = dict(line.split(None, 1) for line in dictionary.splitlines() if line.strip())
            if any(name.lower() in {key.lower() for key in entries} for name in ("Microsoft", "Windows", "JAWS", "PowerPoint")):
                raise RuntimeError("The packaged dictionary contains English pronunciation overrides")
            if entries.get("/") != "ukośnik" or render("usb") != render("USB"):
                raise RuntimeError("Polish punctuation or abbreviation reading is missing")
            with ThreadPoolExecutor(max_workers=4) as pool:
                if list(pool.map(render, texts * 4)) != reference * 4:
                    raise RuntimeError("Concurrent rendering changed the samples")
            def cancel(_):
                raise InterruptedError()

            try:
                voice.render(texts[1], cancel)
            except InterruptedError:
                pass
            else:
                raise RuntimeError("The engine ignored cancellation")
            if render(texts[1]) != reference[1]:
                raise RuntimeError("The engine did not recover from cancellation")
            try:
                voice.render("1234567890" * 409 + "123456", cancel)
            except InterruptedError:
                pass
            else:
                raise RuntimeError("The engine ignored cancellation of expanded numeric text")
            try:
                module.NativeVoice(library, engine / "missing")
            except RuntimeError:
                pass
            else:
                raise RuntimeError("The packaged engine did not report missing voice data")
            voice.close()
            verify_swapped_banks(module, library, engine / "runtime")
        finally:
            voice.close()
            kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
            kernel32.FreeLibrary.argtypes = (ctypes.c_void_p,)
            kernel32.FreeLibrary.restype = ctypes.c_int
            if not kernel32.FreeLibrary(library._handle):
                raise ctypes.WinError(ctypes.get_last_error())
        print(f"Standalone add-on, {arch} synthesis, concurrency, cancellation and bank slots verified")


def verify_swapped_banks(module, library, runtime):
    # This runtime belongs to the temporary extraction. Use the original SAPI 4 PCM references.
    neutral = runtime / "pln_22.als"
    upper = runtime / "pln_11.als"
    neutral_data = neutral.read_bytes()
    neutral.write_bytes(upper.read_bytes())
    upper.write_bytes(neutral_data)
    swapped = module.NativeVoice(library, runtime)
    try:
        for pitch, count, signature in ((160, 11343, "aada42dedcc40ab6"), (300, 24197, "0d0a009d4a08f070")):
            blocks = []
            swapped.render(f"\\Pit={pitch}\\Ola ma kota.", blocks.append)
            pcm = b"".join(blocks)
            assert len(pcm) == count * 2 and hashlib.sha256(pcm).hexdigest().startswith(signature), pitch
    finally:
        swapped.close()


def verify_sonic(package, path):
    spec = importlib.util.spec_from_file_location("_syntalkSonic", package / "synthDrivers/_syntalkSonic.py")
    sonic = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(sonic)
    library = sonic.loadLibrary(path)
    stream = None
    try:
        rate = 22050
        count = rate * 2
        frequency_checks = (
            (1, 2.5, 3600, 9000, (12000, 16000)),
            (1, 2.5, 6000, 7050, (0, 40)),
            (0.5, 0.5, 10400, 5200, (4500, 7000)),
            (0.5, 0.5, 10400, 5825, (0, 25)),
            (0.7, 0.7, 10400, 8155, (0, 100)),
            (0.7, 0.7, 8000, 5600, (13000, 15000)),
        )
        for speed, pitch, source, target, limits in frequency_checks:
            stream = sonic.SonicStream(path, rate, speed=speed, pitch=pitch, volume=1)
            samples = (ctypes.c_short * count)(*(
                round(14000 * math.sin(math.tau * index * source / rate)) for index in range(count)
            ))
            stream.writeShort(samples, count)
            stream.flush()
            pcm = stream.readShort()
            stream = None
            center_start = (len(pcm) // 2 - rate) // 2
            samples = struct.unpack_from(f"<{rate}h", pcm, center_start * 2)
            phase = math.tau * target / rate
            cosine = sum(sample * math.cos(index * phase) for index, sample in enumerate(samples))
            sine = sum(sample * math.sin(index * phase) for index, sample in enumerate(samples))
            amplitude = 2 * math.hypot(cosine, sine) / rate
            if not limits[0] <= amplitude <= limits[1]:
                raise RuntimeError(f"Sonic response {source} -> {target} Hz measured {amplitude:.1f}")
            if speed == pitch == 0.7 and source == 8000:
                # This known ratio maps 8000 to 5600 Hz exactly. The middle second spans whole
                # cycles, so the two projections separate pitch from interpolation artifacts.
                mean_square = sum(sample * sample for sample in samples) / rate
                residual = math.sqrt(max(0.0, mean_square - amplitude * amplitude / 2))
                if residual > 2:
                    raise RuntimeError(f"Sonic fractional-phase artifacts measured {residual:.2f} RMS")
        count = 4096
        impulses = (256, 1024, 4087)
        input_samples = (ctypes.c_short * count)()
        for index in impulses:
            input_samples[index] = 18000
        for pitch in (0.5, 0.85, 1, 1.01, 1.2, 1.5, 2, 2.5):
            # Equal speed and pitch bypass time stretching and isolate the FIR.
            stream = sonic.SonicStream(path, rate, speed=pitch, pitch=pitch, volume=1)
            for _ in range(2):
                stream.writeShort(input_samples, count)
                stream.flush()
                pcm = stream.readShort()
                samples = struct.unpack(f"<{len(pcm) // 2}h", pcm)
                if abs(len(samples) - round(count / pitch)) > 2:
                    raise RuntimeError(f"Sonic changed the duration of a resampled impulse at {pitch}×")
                for index in impulses:
                    predicted = round(index / pitch)
                    peak = max(range(predicted - 2, min(len(samples), predicted + 3)),
                               key=lambda offset: abs(samples[offset]))
                    if abs(peak - predicted) > 1 or abs(samples[peak]) < 4500:
                        raise RuntimeError(f"Sonic shifted or lost impulse {index} at {pitch}×")
            stream = None
    finally:
        stream = None
        sonic.loadLibrary.cache_clear()
        kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        kernel.FreeLibrary.argtypes = (ctypes.c_void_p,)
        kernel.FreeLibrary.restype = ctypes.c_int
        if not kernel.FreeLibrary(library._handle):
            raise ctypes.WinError(ctypes.get_last_error())


if __name__ == "__main__":
    verify(*sys.argv[1:])
