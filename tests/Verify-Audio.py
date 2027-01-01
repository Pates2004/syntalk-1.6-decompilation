"""Verify duration, pitch direction and volume from the SAPI smoke-test WAVs."""

import math
import struct
import sys
import wave
from pathlib import Path


def samples(path):
    with wave.open(str(path)) as wav:
        assert (wav.getframerate(), wav.getnchannels(), wav.getsampwidth()) == (22050, 1, 2), path
        data = wav.readframes(wav.getnframes())
    return [sample for (sample,) in struct.iter_unpack("<h", data)]


def rms(values):
    return math.sqrt(sum(x * x for x in values) / len(values))


def median_period(values, *, final_vowel=False):
    stride = 256 if final_vowel else 512
    windows = [values[i : i + 1024] for i in range(0, len(values) - 1024, stride)]
    if final_vowel:
        windows = [window for window in reversed(windows) if rms(window) > 400]
    else:
        windows = sorted(windows, key=rms, reverse=True)[:12]
    periods = []
    for window in windows:
        window = window[::2]
        mean = sum(window) / len(window)
        window = [x - mean for x in window]
        scores = []
        for lag in range(25, 160):
            left = window[:-lag]
            right = window[lag:]
            energy = math.sqrt(sum(x * x for x in left) * sum(y * y for y in right))
            scores.append(sum(x * y for x, y in zip(left, right)) / energy if energy else 0)
        peaks = [
            (index, value)
            for index, value in enumerate(scores[1:-1], 1)
            if value > 0.62 and value >= scores[index - 1] and value > scores[index + 1]
        ]
        if peaks:
            best = max(value for _, value in peaks)
            periods.append(next(index + 25 for index, value in peaks if value >= best * 0.91))
            if final_vowel and len(periods) == 3:
                break
    assert len(periods) >= 3, "Too few voiced windows"
    return sorted(periods)[len(periods) // 2]


def verify(folder, independent_rate=False):
    slow, fast, low, high, normal, quiet, mute = (
        samples(folder / f"{name}.wav")
        for name in ("slow", "fast", "low", "high", "polish", "quiet", "mute")
    )
    assert len(slow) > len(fast) * 2
    assert len(low) == len(high)
    low_hz = 11025 / median_period(low)
    high_hz = 11025 / median_period(high)
    assert high_hz > low_hz * 1.15, (low_hz, high_hz)
    if independent_rate:
        rate_pitches = [11025 / median_period(audio) for audio in (slow, normal, fast)]
        assert max(rate_pitches) / min(rate_pitches) <= 1.06, rate_pitches
        print("Pitch across slow, neutral and fast: " + ", ".join(f"{hz:.1f} Hz" for hz in rate_pitches))
    assert len(normal) == len(quiet) == len(mute)
    assert rms(normal) > 10
    gain = rms(quiet) / rms(normal)
    assert 0.17 < gain < 0.23, gain
    assert max(map(abs, mute)) == 0
    print(f"{folder.name}: rate {len(slow) / len(fast):.2f}x, pitch {low_hz:.0f} -> {high_hz:.0f} Hz, volume {gain:.1%}")


def verify_dialogue_xml(folder, baseline):
    def read(name, directory=folder):
        return samples(directory / f"dialogue-xml-{name}.wav")

    def ending_pitch(pcm):
        return 11025 / median_period(pcm[-11025:], final_vowel=True)

    reference = ending_pitch(read("reference"))
    inline = ending_pitch(read("inline"))
    assert reference > inline * 1.15, (reference, inline)
    for case in ("full-line", "before-rate", "before-rate-indented", "before-rate-en-dash", "bookmark"):
        pitch = ending_pitch(read(case))
        assert abs(pitch - reference) < 4, (case, pitch, reference)
    for case in ("reference", "inline", "before-rate-neutral", "inline-neutral"):
        assert read(case) == read(case, baseline), case
    assert read("after-rate") == read("after-rate-spaces")
    print(f"XML dialogue endings {reference:.1f} Hz and inline ending {inline:.1f} Hz. Neutral PCM unchanged.")


def verify_inflection(folder):
    flat, rise, fall = (samples(folder / f"live-intonation-{name}.wav") for name in ("flat", "rise", "fall"))
    terminal = 11025
    contour = [11025 / median_period(utterance[-terminal:], final_vowel=True) for utterance in (flat, rise, fall)]
    base, rising, falling = contour
    assert 1.035 < rising / base < 1.18, contour
    assert 0.875 < falling / base < 0.982, contour
    for utterance in (rise, fall):
        body = 11025 / median_period(utterance[:len(utterance) // 2])
        assert 0.97 < body / base < 1.03, (body, contour)
    print(f"NVDA final cadence: neutral {base:.1f} Hz, question {rising:.1f} Hz, statement {falling:.1f} Hz")

    open_flat, open_fall, open_short, strong, long_question = (
        samples(folder / f"live-intonation-{name}.wav")
        for name in ("open-flat", "open-fall", "open-short", "strong", "long-question")
    )
    open_base, open_end, strong_end, long_end = (
        11025 / median_period(utterance[-terminal:], final_vowel=True)
        for utterance in (open_flat, open_fall, strong, long_question)
    )
    assert 0.88 < open_end / open_base < 0.995, (open_base, open_end)
    short_end = 11025 / median_period(open_short)
    assert 0.88 < short_end / base < 0.995 and len(open_short) > 6000, (len(open_short), short_end)
    assert 0.84 < strong_end / base < 0.99, (base, strong_end)
    assert 1.03 < long_end / base < 1.20, (base, long_end)
    print(f"NVDA open question {open_base:.1f} -> {open_end:.1f} Hz, exclamation {strong_end:.1f} Hz, long question {long_end:.1f} Hz")
    if (folder / "live-intonation-long-open.wav").is_file():
        across_chunks, after_question = (
            11025 / median_period(samples(folder / f"live-intonation-{name}.wav")[-terminal:], final_vowel=True)
            for name in ("long-open", "after-long-open")
        )
        assert 0.88 < across_chunks / base < 0.995, (base, across_chunks)
        assert 1.03 < after_question / base < 1.20, (base, after_question)
        print(f"NVDA questions across buffer boundaries: open {across_chunks:.1f} Hz, next yes-no {after_question:.1f} Hz")
    if (folder / "live-intonation-open-rate-command.wav").is_file():
        with_rate, with_bookmark = (
            11025 / median_period(samples(folder / f"live-intonation-open-{name}.wav")[-terminal:], final_vowel=True)
            for name in ("rate-command", "bookmark")
        )
        assert 0.88 < with_rate / base < 0.995, (base, with_rate)
        assert 0.88 < with_bookmark / base < 0.995, (base, with_bookmark)
        print(f"NVDA open question across rate change {with_rate:.1f} Hz and index {with_bookmark:.1f} Hz")
    if (folder / "live-intonation-preposition-open.wav").is_file():
        verify_prepositional_questions(folder, "live-intonation", base)
    if (folder / "interrogative-case.wav").is_file():
        verify_interrogatives(folder, base)
    if (folder / "question-symbol-level-all.wav").is_file():
        plain, some, most, named = (
            samples(folder / f"question-symbol-level-{name}.wav") for name in ("none", "some", "most", "all")
        )
        assert plain == some == most
        assert len(named) > len(plain)
        first_change = next((index for index, (a, b) in enumerate(zip(plain, named)) if a != b), len(plain))
        assert first_change >= len(plain) - 3300, (len(plain), first_change)
        print(f"NVDA preserved the question contour before its spoken symbol ({first_change} matching samples)")


def verify_pitch_range(folder):
    floor, center, ceiling = (samples(folder / f"pitch-{name}.wav") for name in ("floor", "center", "ceiling"))
    assert len(floor) == len(center) == len(ceiling), (len(floor), len(center), len(ceiling))
    low, neutral, high = (11025 / median_period(utterance) for utterance in (floor, center, ceiling))
    assert 0.47 < low / neutral < 0.54 and 2.32 < high / neutral < 2.65, (low, neutral, high)
    print(f"Original pitch range at constant duration: {low:.1f}, {neutral:.1f}, {high:.1f} Hz")
    for path in folder.glob("pitch-step-*.wav"):
        setting = int(path.stem.removeprefix("pitch-step-"))
        utterance = samples(path)
        ratio = (11025 / median_period(utterance)) / neutral
        expected = 2 ** (setting / 12) if (folder / "panel-pitch.wav").is_file() else (
            1 + (setting - 50) * (0.01 if setting < 50 else 0.03)
        )
        assert len(utterance) == len(center) and abs(ratio / expected - 1) < 0.03, (path, ratio, expected)
        print(f"Pitch step {setting}: {ratio * neutral:.1f} Hz in {len(utterance)} samples")


def verify_voiced_pitch(folder):
    independent_sibilants = (folder / "palatal-s-neutral.wav").is_file()
    for label in ("s", "sz", "mixed"):
        neutral, raised = (samples(folder / f"voiced-pitch-{label}-{mode}.wav") for mode in ("neutral", "raised"))
        assert len(neutral) == len(raised) and max(abs(sample) for sample in raised) < 32767, label
        if independent_sibilants or label == "mixed":
            assert raised != neutral and neutral[0] == raised[0], label
            if not independent_sibilants:
                assert neutral[:2400] == raised[:2400], label
        else:
            assert raised == neutral, label
    if independent_sibilants:
        print("Independent pitch adjusts s and sz with the same total duration")
    else:
        print("Pitch preserves isolated s and sz and the leading sz in mixed speech")


def verify_palatal_pitch(folder):
    def read(label, mode):
        return samples(folder / f"palatal-{label}-{mode}.wav")

    def centroid(pcm):
        mean = sum(pcm) / len(pcm)
        window = [(value - mean) * (1 - math.cos(math.tau * index / (len(pcm) - 1)))
                  for index, value in enumerate(pcm)]
        powers = []
        for frequency in range(20, 11025, 20):
            coefficient = 2 * math.cos(math.tau * frequency / 22050)
            a = b = 0.0
            for value in window:
                a, b = value + coefficient * a - b, a
            powers.append((frequency, a * a + b * b - coefficient * a * b))
        return sum(frequency * power for frequency, power in powers) / sum(power for _, power in powers)

    consonants = ("si", "ci") + tuple(label for label in ("c", "s", "sz", "cz")
                                      if (folder / f"palatal-{label}-neutral.wav").is_file())
    labels = consonants + ("phrase", "vowels")
    for label in labels:
        neutral, high, fast_neutral, fast_high = (
            read(label, mode) for mode in ("neutral", "highest", "fast-neutral", "fast-highest")
        )
        assert len(neutral) == len(high) > len(fast_neutral) == len(fast_high), label
        assert 0 < max(map(abs, high)) < 32767 and max(map(abs, fast_high)) < 32767, label
        assert neutral != high and fast_neutral != fast_high, label
        if label in consonants:
            low, middle = (read(label, mode) for mode in ("lowest", "raised"))
            assert len(low) == len(middle) == len(neutral), label
            floor, base, raised, ceiling = (centroid(pcm) for pcm in (low, neutral, middle, high))
            minimum_change = 1000 if label == "c" else 100
            # A moderately raised sz can have a small centroid dip as energy moves between bands.
            middle_floor = base - 100 if label == "sz" else base
            assert floor < base - 300 and middle_floor < raised < ceiling and ceiling > base + minimum_change, (
                label, floor, base, raised, ceiling
            )
            print(f"{label} spectral center at fixed duration: {floor:.0f}, {base:.0f}, {raised:.0f}, {ceiling:.0f} Hz")
    frequencies = [11025 / median_period(read("vowels", mode))
                   for mode in ("neutral", "highest", "fast-neutral", "fast-highest")]
    base, raised, fast_base, fast_raised = frequencies
    assert 2.3 < raised / base < 2.65 and 2.3 < fast_raised / fast_base < 2.65, frequencies
    assert abs(base - fast_base) < 5 and abs(raised - fast_raised) < 15, frequencies
    print(f"Palatal timbre changes with pitch at both speeds. Vowels {base:.1f} -> {raised:.1f} Hz.")


def verify_preface_question(folder):
    def ending(kind, level):
        pcm = samples(folder / f"preface-{kind}-{level}.wav")
        return 11025 / median_period(pcm[-11025:], final_vowel=True)

    base = ending("open", 0)
    open_pitch, split, polar, choice, embedded = (
        ending(kind, 100) for kind in ("open", "open-split", "polar", "choice", "embedded")
    )
    assert 0.9 * base < open_pitch < 0.98 * base and abs(split - open_pitch) < 3, (base, open_pitch, split)
    assert polar > 1.08 * base and embedded > 1.08 * base and choice < 0.98 * base, (polar, choice, embedded)
    print(f"Open question after the preface {open_pitch:.1f} Hz, yes-no {polar:.1f} Hz, choice {choice:.1f} Hz")
    if (folder / "preface-participle-open-100.wav").is_file():
        participle, joined, participle_polar, dependent = (
            ending(f"participle-{kind}", 100) for kind in ("open", "split", "polar", "dependent")
        )
        assert abs(participle - open_pitch) < 3 and abs(joined - participle) < 3, (participle, joined)
        assert abs(participle_polar - polar) < 3 and abs(dependent - embedded) < 3, (participle_polar, dependent)
        print(f"Participial preface {participle:.1f} Hz, split {joined:.1f} Hz, yes-no {participle_polar:.1f} Hz")
    if (folder / "preface-sitting-open-100.wav").is_file():
        sitting, sitting_polar, closed = (ending(kind, 100) for kind in ("sitting-open", "sitting-polar", "closed-open"))
        assert abs(sitting - open_pitch) < 3 and abs(closed - open_pitch) < 3, (sitting, closed)
        assert abs(sitting_polar - polar) < 3, sitting_polar
        print(f"Participial questions with motion or posture: open {sitting:.1f}, split {closed:.1f}, yes-no {sitting_polar:.1f} Hz")


def verify_historical_sentence_marks(folder):
    for label, count, checksum in (
        ("number-ellipsis", 19545, 0xE4A227D3),
        ("number-parens", 74939, 0x4500D969),
        ("silent-quotes", 14222, 0x9535C089),
    ):
        actual = pcm_fingerprint(samples(folder / f"historic-mark-{label}.wav"))
        assert actual == (count, checksum), (label, actual)
    print("Sentence marks after a number and silent quotes match the original voice")


def verify_cadence_noise(folder):
    for label in ("h", "hi", "ch"):
        reference = samples(folder / f"cadence-noise-{label}.wav")
        noise = struct.pack("<1600h", *reference[400:2000])
        assert any(noise), label
        contours = []
        for strength in (0, 50, 100):
            utterance = samples(folder / f"cadence-noise-{label}-{strength}.wav")
            offset = struct.pack(f"<{len(utterance)}h", *utterance).find(noise)
            assert offset >= 0 and offset % 2 == 0, (label, strength)
            contours.append(11025 / median_period(utterance[offset // 2 + 1600:], final_vowel=True))
        assert contours[0] < contours[1] < contours[2], (label, contours)
    print("Intonation preserves h, hi and ch noise while increasing the final vowel frequency")


def verify_separate_terminal(folder):
    for kind in ("question", "open", "exclamation", "statement"):
        reference = samples(folder / f"separate-terminal-{kind}-reference.wav")
        for variant in ("bookmark", "rate"):
            split = samples(folder / f"separate-terminal-{kind}-{variant}.wav")
            # A separate fragment can append a punctuation pause after the voiced ending.
            last_voiced = next(index for index in range(len(reference) - 1, -1, -1) if reference[index])
            assert split[:last_voiced + 1] == reference[:last_voiced + 1], (kind, variant)
    print("SAPI retained all four contours before a separate punctuation fragment")


def verify_clauses(folder):
    flat, raised = (samples(folder / f"clause-{kind}.wav") for kind in ("flat", "rise"))
    # Locate the first long pause after speech, then measure the vowel that led into it.
    def before_boundary(pcm):
        cursor = 0
        while cursor < len(pcm):
            if pcm[cursor] != 0:
                cursor += 1
                continue
            start = cursor
            while cursor < len(pcm) and pcm[cursor] == 0:
                cursor += 1
            if start > 10000 and cursor - start > 2800 and cursor < len(pcm):
                return 11025 / median_period(pcm[max(0, start - 6500):start], final_vowel=True)
        raise AssertionError("Could not locate the first clause pause")

    before_flat, before_rise = before_boundary(flat), before_boundary(raised)
    assert 1.025 < before_rise / before_flat < 1.09, (before_flat, before_rise)
    def ending(kind):
        pcm = samples(folder / f"clause-{kind}.wav")
        return 11025 / median_period(pcm[-11025:], final_vowel=True)

    base, falling, rising = map(ending, ("open-flat", "open-fall", "polar-rise"))
    assert 0.875 < falling / base < 0.995 and 1.03 < rising / base < 1.18, (base, falling, rising)
    print(f"Clause continuation: {before_flat:.1f} → {before_rise:.1f} Hz; question endings: {falling:.1f} / {rising:.1f} Hz")
    if (folder / "clause-named.wav").is_file():
        named = samples(folder / "clause-named.wav")
        unnamed = samples(folder / "clause-semicolon.wav")
        assert len(named) > len(unnamed)
        assert abs(before_boundary(named) - before_boundary(unnamed)) < 3, (
            before_boundary(named), before_boundary(unnamed),
        )
    if (folder / "clause-quoted-flat.wav").is_file():
        def quoted_ending(kind):
            pcm = samples(folder / f"clause-{kind}.wav")
            end = len(pcm) - next(index for index, value in enumerate(reversed(pcm)) if value)
            return 11025 / median_period(pcm[max(0, end - 11025):end], final_vowel=True)

        base, quoted_open, quoted_polar, alternatives = map(
            quoted_ending, ("quoted-flat", "quoted-open", "quoted-polar", "colon-alternatives"),
        )
        assert 0.875 < quoted_open / base < 0.995 and 1.03 < quoted_polar / base < 1.18
        assert 0.875 < alternatives / base < 0.995
        print(f"Quoted questions: {base:.1f}, {quoted_open:.1f}, {quoted_polar:.1f} Hz; alternatives {alternatives:.1f} Hz")
    if (folder / "clause-break-joined.wav").is_file():
        before, after, joined = (samples(folder / f"clause-break-{kind}.wav")
                                 for kind in ("first", "second", "joined"))
        pause = [0] * 6615
        assert joined == before + pause + after, (len(before), len(after), len(joined))
        assert samples(folder / "clause-break-final.wav") == before + pause
        zero_break = samples(folder / "clause-break-zero.wav")
        # A platform may still split the text into two native buffers at zero milliseconds.
        pitch = 11025 / median_period(zero_break[-11025:], final_vowel=True)
        reference = 11025 / median_period(after[-11025:], final_vowel=True)
        assert abs(pitch - reference) < 3 and abs(len(zero_break) - len(after)) < 1000
        print("An explicit 300 ms break separates two independently intonated phrases")
        if (folder / "clause-inline-break.wav").is_file():
            for kind in ("break", "sample-break"):
                assert samples(folder / f"clause-inline-{kind}.wav") == joined, kind
            assert samples(folder / "clause-inline-zero-break.wav") == after
            print("Historical pauses in milliseconds and samples preserve both contours")


def verify_sapi_paragraphs(folder):
    reference = samples(folder / "sapi-paragraph-form-feed.wav")
    for kind in ("unicode", "crlf", "cr", "mixed"):
        assert samples(folder / f"sapi-paragraph-{kind}.wav") == reference, kind
    assert samples(folder / "sapi-paragraph-single.wav") != reference
    print("SAPI normalizes four paragraph separators consistently and preserves a single CRLF")


def verify_short_cadence(folder):
    phrase = [samples(folder / f"cadence-monosyllable-{kind}.wav")
              for kind in ("period", "question", "exclaim-question", "question-exclaim")]
    # The legacy SAPI pronunciation may append spoken punctuation after the syllable.
    reference_length = len(phrase[1])
    period, question, exclaim_question, question_exclaim = (
        11025 / median_period(pcm[2300:reference_length], final_vowel=True) for pcm in phrase
    )
    assert question > period * 1.12, (period, question)
    assert question == exclaim_question == question_exclaim, (question, exclaim_question, question_exclaim)
    # Measure the first part of the only vowel as well as the ending.
    early_statement, early_question = (
        11025 / median_period(pcm[1900:4000], final_vowel=True) for pcm in phrase[:2]
    )
    assert 155 < early_statement < 164 < early_question < 173, (early_statement, early_question)
    print(f"Short cadence: period {period:.1f} Hz, question / !? / ?! {question:.1f} Hz")
    print(f"Early in the same vowel: statement {early_statement:.1f} Hz, question {early_question:.1f} Hz")


def verify_ellipsis_questions(folder):
    base, polar, open_question, ascii_marks, statement, mixed, plain_question = (
        11025 / median_period(samples(folder / f"ellipsis-{name}.wav"), final_vowel=True)
        for name in ("flat", "polar", "open", "ascii", "statement", "mixed", "plain-question")
    )
    assert 1.035 < polar / base < 1.18, (base, polar)
    assert 0.88 < open_question / base < 0.995, (base, open_question)
    assert statement < base and polar == ascii_marks == mixed == plain_question, (
        statement, polar, ascii_marks, mixed, plain_question
    )
    next_sentence = samples(folder / "ellipsis-next-sentence.wav")
    first_clause = samples(folder / "ellipsis-polar.wav")
    voiced_end = next(index for index in range(len(first_clause) - 1, 0, -1) if abs(first_clause[index]) > 400) + 1
    assert next_sentence[:voiced_end] == first_clause[:voiced_end]
    assert 11025 / median_period(next_sentence, final_vowel=True) < base
    if (folder / "ellipsis-named.wav").is_file():
        named = samples(folder / "ellipsis-named.wav")
        # NVDA can place the spoken symbol name directly next to the last word.
        phrase_length = len(samples(folder / "ellipsis-plain-question.wav"))
        named_question = 11025 / median_period(named[:phrase_length], final_vowel=True)
        assert named_question == polar, (named_question, polar)
        assert len(named) > len(first_clause)
    print(f"Ellipsis cadence: neutral {base:.1f} Hz, yes-no {polar:.1f} Hz, open {open_question:.1f} Hz")


def verify_sapi_questions(folder):
    flat, fall, rise = (
        samples(folder / f"panel-long-{name}.wav") for name in ("open-flat", "open-fall", "yes-no-rise")
    )
    base, falling, rising = (
        11025 / median_period(utterance[-11025:], final_vowel=True) for utterance in (flat, fall, rise)
    )
    assert 0.88 < falling / base < 0.995, (base, falling)
    assert 1.035 < rising / base < 1.18, (base, rising)
    print(f"SAPI long questions: neutral {base:.1f} Hz, open {falling:.1f} Hz, yes-no {rising:.1f} Hz")
    if (folder / "panel-xml-open-flat.wav").is_file():
        plain, open_question, with_bookmark, next_question = (
            11025 / median_period(samples(folder / f"panel-xml-{name}.wav")[-11025:], final_vowel=True)
            for name in ("open-flat", "open-fall", "with-bookmark", "next-question")
        )
        assert 0.88 < open_question / plain < 0.995, (plain, open_question)
        assert 0.88 < with_bookmark / plain < 0.995, (plain, with_bookmark)
        assert 1.035 < next_question / plain < 1.18, (plain, next_question)
        print(f"SAPI XML questions: open {open_question:.1f} Hz, bookmark {with_bookmark:.1f} Hz, next yes-no {next_question:.1f} Hz")
        if (folder / "panel-xml-preposition-open.wav").is_file():
            verify_prepositional_questions(folder, "panel-xml", plain)
    if (folder / "interrogative-case.wav").is_file():
        verify_interrogatives(folder, base)


def verify_cadence_continuity(folder):
    full = []
    for strength in (0, 50, 100):
        prefix = f"cadence-continuity-{strength}-"
        joined, bookmark, multiple, pause = (
            samples(folder / f"{prefix}{kind}.wav") for kind in ("full", "bookmark", "multiple", "pause")
        )
        assert joined == bookmark == multiple, (strength, len(joined), len(bookmark), len(multiple))
        assert len(pause) >= len(joined) + 6000, (strength, len(joined), len(pause))
        full.append(joined)
        unmarked = folder / f"cadence-unmarked-{strength}-full.wav"
        if unmarked.is_file():
            reference = samples(unmarked)
            for kind in ("bookmark", "multiple"):
                split = samples(folder / f"cadence-unmarked-{strength}-{kind}.wav")
                assert reference == split, (strength, kind, len(reference), len(split))
    pitch = [11025 / median_period(pcm[-5600:], final_vowel=True) for pcm in full]
    assert pitch[0] < pitch[1] < pitch[2], pitch
    print("Final cadence preserved across bookmarks and a neutral rate fragment at strengths 0, 50 and 100")


def verify_choice_questions(folder):
    def ending(kind):
        pcm = samples(folder / f"choice-{kind}.wav")
        return 11025 / median_period(pcm[-5600:], final_vowel=True)

    neutral, middle, high, split, comma, embedded, polar = map(
        ending, ("direct-0", "direct-50", "direct-100", "split", "comma", "embedded", "polar"),
    )
    assert 0.88 * neutral < high < middle < neutral, (neutral, middle, high)
    assert abs(split - high) < 3 and abs(comma - high) < 3, (high, split, comma)
    assert all(1.035 * neutral < pitch < 1.18 * neutral for pitch in (embedded, polar)), (embedded, polar)
    print(f"Alternative question: {neutral:.1f}, {middle:.1f}, {high:.1f} Hz; "
          f"split {split:.1f}, after comma {comma:.1f}; embedded {embedded:.1f}, polar {polar:.1f} Hz")
    if (folder / "choice-prompt.wav").is_file():
        prompt, prompt_split, stated_options = map(ending, ("prompt", "prompt-split", "prompt-with-options"))
        assert abs(prompt - embedded) < 3 and abs(prompt_split - embedded) < 3, (prompt, prompt_split, embedded)
        assert abs(stated_options - high) < 3, (stated_options, high)
        print(f"Question after an attention prompt: {prompt:.1f} Hz, split {prompt_split:.1f} Hz, "
              f"with stated options {stated_options:.1f} Hz")
    if (folder / "choice-new-after-colon.wav").is_file():
        after_colon, after_semicolon, stated_options = map(
            ending, ("new-after-colon", "new-after-semicolon-split", "options-after-colon"),
        )
        assert abs(after_colon - embedded) < 3 and abs(after_semicolon - embedded) < 3, (after_colon, after_semicolon)
        assert abs(stated_options - high) < 3, (stated_options, high)
        print(f"Independent questions after colon and semicolon: {after_colon:.1f}, {after_semicolon:.1f} Hz, "
              f"with stated options {stated_options:.1f} Hz")
    if (folder / "question-clause-polar-0.wav").is_file():
        polar, open_question = (
            [11025 / median_period(samples(folder / f"question-clause-{kind}-{strength}.wav")[-5600:], final_vowel=True)
             for strength in (0, 50, 100)]
            for kind in ("polar", "open")
        )
        assert polar[0] < polar[1] < polar[2] < 1.18 * polar[0], polar
        assert 0.88 * open_question[0] < open_question[2] < open_question[1] < open_question[0], open_question
        print(f"Question after a different clause: yes-no {polar[0]:.1f}/{polar[1]:.1f}/{polar[2]:.1f} Hz, "
              f"open {open_question[0]:.1f}/{open_question[1]:.1f}/{open_question[2]:.1f} Hz")


def verify_dash_questions(folder):
    endings = {
        kind: [11025 / median_period(samples(folder / f"clause-dash-{kind}-{strength}.wav")[-11025:],
                                      final_vowel=True) for strength in (0, 100)]
        for kind in ("polar", "open", "aside")
    }
    flat, polar = endings["polar"]
    assert 1.035 < polar / flat < 1.18, endings
    for kind in ("open", "aside"):
        flat, fall = endings[kind]
        assert 0.88 < fall / flat < 0.995, endings
    print("Question contours after a dash and around an aside: " +
          ", ".join(f"{kind} {tones[0]:.1f} to {tones[1]:.1f} Hz" for kind, tones in endings.items()))
    if (folder / "dialogue-dash-polar-100.wav").is_file():
        for kind in ("polar", "aside"):
            for strength in (0, 100):
                assert samples(folder / f"dialogue-dash-{kind}-{strength}.wav") == samples(
                    folder / f"clause-dash-{kind}-{strength}.wav"
                ), (kind, strength)
        print("An opening dialogue dash preserves both question contours and neutral PCM")
    if (folder / "line-dialogue-polar-100.wav").is_file():
        for kind in ("polar", "aside"):
            for strength in (0, 100):
                reference = samples(folder / f"dialogue-dash-{kind}-{strength}.wav")
                after_line = samples(folder / f"line-dialogue-{kind}-{strength}.wav")
                assert after_line[-len(reference):] == reference, (kind, strength)
        print("Dialogue after a line ending retains the standalone question contour")


def verify_interrogatives(folder, base):
    case, possession, route, polar = (
        11025 / median_period(samples(folder / f"interrogative-{name}.wav")[-11025:], final_vowel=True)
        for name in ("case", "possession", "route", "polar")
    )
    assert all(0.88 < pitch / base < 0.995 for pitch in (case, possession, route)), (base, case, possession, route)
    assert 1.035 < polar / base < 1.18, (base, polar)
    print(f"Inflected interrogatives: {case:.1f}, {possession:.1f}, {route:.1f} Hz; yes-no: {polar:.1f} Hz")
    if (folder / "interrogative-clause-open.wav").is_file():
        open_clause, polar_clause, indirect, trailing = (
            11025 / median_period(samples(folder / f"interrogative-clause-{name}.wav")[-3300:], final_vowel=True)
            for name in ("open", "polar", "indirect", "trailing")
        )
        assert all(0.88 < pitch / base < 0.995 for pitch in (open_clause, trailing)), (base, open_clause, trailing)
        assert all(1.035 < pitch / base < 1.18 for pitch in (polar_clause, indirect)), (base, polar_clause, indirect)
        print(f"Main question after a clause: open {open_clause:.1f} Hz, yes-no {polar_clause:.1f} Hz; "
              f"embedded {indirect:.1f} Hz, trailing condition {trailing:.1f} Hz")
    if (folder / "interrogative-preface-apology.wav").is_file():
        preface = {
            name: 11025 / median_period(samples(folder / f"interrogative-preface-{name}.wav")[-3300:],
                                         final_vowel=True)
            for name in ("apology", "address", "split", "closed", "embedded")
        }
        assert all(0.88 < preface[name] / base < 0.995 for name in ("apology", "address", "split")), preface
        assert all(1.035 < preface[name] / base < 1.18 for name in ("closed", "embedded")), preface
        print("Question contours after a preface: " +
              ", ".join(f"{name} {pitch:.1f} Hz" for name, pitch in preface.items()))


def verify_prepositional_questions(folder, prefix, base):
    open_question, yes_no_question = (
        11025 / median_period(samples(folder / f"{prefix}-preposition-{name}.wav")[-11025:], final_vowel=True)
        for name in ("open", "yes-no")
    )
    assert 0.88 < open_question / base < 0.995, (base, open_question)
    assert 1.035 < yes_no_question / base < 1.18, (base, yes_no_question)
    print(f"Questions starting with a preposition: open {open_question:.1f} Hz, yes-no {yes_no_question:.1f} Hz")


def pcm_fingerprint(audio):
    hash_value = 2166136261
    for byte in struct.pack(f"<{len(audio)}h", *audio):
        hash_value = ((hash_value ^ byte) * 16777619) & 0xFFFFFFFF
    return len(audio), hash_value


def verify_read_punctuation(folder):
    original = {
        "dot": (22834, 0x1940670B),
        "comma": (25592, 0x9AB32286),
        "middle": (42606, 0xE3891415),
        "final": (7338, 0x858EAC74),
        "number": (65666, 0x0DDB620C),
        "enabled": (48690, 0x5C748749),
    }
    for name, reference in original.items():
        actual = pcm_fingerprint(samples(folder / f"panel-punctuation-{name}.wav"))
        assert actual == reference, (name, actual, reference)
    assert pcm_fingerprint(samples(folder / "panel-punctuation-default.wav")) == (27498, 0xA89CA67E)
    print("SAPI punctuation setting reproduced the original PCM in six cases and preserved the default")
    if (folder / "panel-accent-hyphen.wav").is_file():
        accent_references = {
            "hyphen": (27067, 0x8B81FBEB),
            "spaced-hyphen": (25844, 0x554599CA),
            "apostrophe": (29117, 0xE5EC6441),
            "typographic": (11523, 0xD083D593),
            "spaced-semicolon": (25376, 0x1AB0653C),
            "unspoken-slashes": (14094, 0x34AF5EC1),
        }
        for case, expected in accent_references.items():
            observed = pcm_fingerprint(samples(folder / f"panel-accent-{case}.wav"))
            assert observed == expected, (case, observed, expected)
        print("SAPI reproduced six original accent groups around punctuation")


def verify_decimals(folder):
    def decimal(name):
        return samples(folder / f"decimal-{name}.wav")

    assert decimal("group") == decimal("narrow-group") == decimal("ungrouped")
    assert decimal("group-digits") == decimal("ungrouped-digits") != decimal("ungrouped")
    tail = decimal("group-tail")
    assert decimal("group-after-buffer")[-len(tail):] == tail
    assert pcm_fingerprint(decimal("leading")) == (38477, 0x184C978D)
    assert pcm_fingerprint(decimal("signed-leading")) == (51505, 0xCC272179)
    assert pcm_fingerprint(decimal("group")) == (109419, 0xD4A237AE)
    following = decimal("following-sentence")
    assert decimal("long")[-len(following):] == following
    assert decimal("long-last-zero")[-len(following):] == following
    assert decimal("long") != decimal("long-last-zero")
    print("SAPI grouped decimals, leading zeroes, precision and the following sentence verified")


def verify_numeric_symbols(folder):
    reference = {"dot-list": (41016, 0xD445EE04), "dot-list-symbols": (83400, 0x798A263C),
                 "dot-brackets": (75186, 0x1B5A34B8), "dot-date": (106759, 0x699317AE)}
    for name, expected in reference.items():
        actual = pcm_fingerprint(samples(folder / f"numeric-{name}.wav"))
        assert actual == expected, (name, actual, expected)
    assert samples(folder / "numeric-temperature.wav") == samples(folder / "numeric-temperature-expanded.wav")
    assert samples(folder / "numeric-times.wav") == samples(folder / "numeric-times-spaced.wav")
    # The packaged Polish dictionary explicitly names multiplication and division signs.
    for kind, expected in (("times", (32076, 0x9D9427BA)), ("divide", (49369, 0x67DD56E1)),
                           ("asterisk", (41222, 0x5F2645BB))):
        actual = pcm_fingerprint(samples(folder / f"arithmetic-{kind}.wav"))
        assert actual == expected, (kind, actual, expected)
    print("SAPI numeric dots, abbreviated dates, temperatures and multiplication verified")


def verify_word_context(folder):
    for key in ("po", "brat", "mama"):
        split = samples(folder / f"context-{key}.wav")
        whole = samples(folder / f"context-{key}-reference.wav")
        assert split == whole, (key, pcm_fingerprint(split), pcm_fingerprint(whole))
    print("SAPI retained stress, voicing and sentence pause across buffer boundaries")
    if (folder / "context-xml-reference.wav").is_file():
        plain = samples(folder / "context-xml-reference.wav")
        for kind in ("rate", "pitch", "bookmark"):
            assert samples(folder / f"context-xml-{kind}.wav") == plain, kind
        raised = samples(folder / "context-xml-pitch-raised.wav")
        first_change = next(index for index, (a, b) in enumerate(zip(plain, raised)) if a != b)
        assert len(raised) == len(plain) and first_change >= 3000, (len(plain), len(raised), first_change)
        assert len(samples(folder / "context-xml-pause.wav")) >= len(plain) + 6000
        print("SAPI XML retains pronunciation across prosody and bookmarks, and preserves an explicit pause")


def verify_emoticons(folder):
    original = {
        "emoticon": (20871, 0x7D5ACB24),
        "panel-emoticons-off": (68307, 0x1713779D),
        "panel-emoticons-on": (38213, 0x76BBA373),
    }
    for name, reference in original.items():
        actual = pcm_fingerprint(samples(folder / f"{name}.wav"))
        assert actual == reference, (name, actual, reference)
    print("SAPI emoticon settings reproduced the original PCM in both modes")


def verify_linked_audio(folder):
    reference = {
        "mono-22050": [(2205, 0xe4a8e890), (25303, 0x1ad82f37), (17965, 0xf41ed2fa), (9543, 0xf7dcc37d)],
        "mono-11025": [(2205, 0xe0882fb4), (25303, 0x2643a033), (17965, 0x03af16be), (9543, 0x7a29f6e9)],
        "stereo-22050": [(4410, 0x6785d3f5), (27508, 0x1258f90e), (20170, 0x1df4fbaf), (11748, 0x5615cf04)],
    }

    for name, expected in reference.items():
        clip = samples(folder / f"wav-{name}-only.wav")
        for position, baseline in zip(("only", "middle", "start", "end"), expected):
            audio = samples(folder / f"wav-{name}-{position}.wav")
            if position in ("middle", "end"):
                # The original puts the clip first in its buffer when speech precedes Wav.
                insertion = 7338
                assert audio[insertion:insertion + len(clip)] == clip, (name, position)
                audio = clip + audio[:insertion] + audio[insertion + len(clip):]
            actual = pcm_fingerprint(audio)
            assert actual == baseline, (name, position, actual, baseline)
    for name in ("missing-middle", "rejected-path", "malformed-middle"):
        actual = pcm_fingerprint(samples(folder / f"wav-{name}.wav"))
        assert actual == (23098, 0x9592287e), (name, actual)
    assert pcm_fingerprint(samples(folder / "wav-no-extension.wav")) == reference["mono-22050"][0]
    assert pcm_fingerprint(samples(folder / "wav-disabled.wav")) != reference["mono-22050"][0]
    assert len(samples(folder / "wav-at-speed.wav")) == round(2205 / 1.7)
    shifted = pcm_fingerprint(samples(folder / "wav-at-pitch.wav"))
    assert shifted[0] == 2205 and shifted[1] != reference["mono-22050"][0][1]
    print("Linked WAV uses the original PCM and plays at the command's position")
    if (folder / "linked-wave8-only.wav").is_file():
        pcm16 = ((4, 0x7311772D), (23102, 0x02F0DED6))
        formats = {
            "wave8": ((2048, 0xC1E27DC5), (25146, 0xBDDE087E)),
            "legacy-mulaw": ((2048, 0x373515C5), (25146, 0x773C207E)),
            **dict.fromkeys(("swav", "alof", "sals", "salu"), pcm16),
        }
        for name, (original_clip, original_sentence) in formats.items():
            clip = samples(folder / f"linked-{name}-only.wav")
            sentence = samples(folder / f"linked-{name}-middle.wav")
            assert pcm_fingerprint(clip) == original_clip, (name, pcm_fingerprint(clip))
            insertion = 7338
            assert sentence[insertion:insertion + len(clip)] == clip, name
            reordered = clip + sentence[:insertion] + sentence[insertion + len(clip):]
            assert pcm_fingerprint(reordered) == original_sentence, (name, pcm_fingerprint(reordered))
        for name in ("legacy-stereo", "legacy-linear"):
            assert pcm_fingerprint(samples(folder / f"linked-{name}.wav")) == (23098, 0x9592287E), name
        print("Linked PCM8, AU, SWAV, ALOF, SALS and SALU match the historical clip samples")


if __name__ == "__main__":
    arguments = [value for value in sys.argv[1:] if not value.startswith("--")]
    if "--dialogue-xml" in sys.argv:
        if len(arguments) != 2:
            sys.exit("Usage: Verify-Audio.py --dialogue-xml OUTPUT_DIRECTORY BASELINE_DIRECTORY")
        verify_dialogue_xml(*map(Path, arguments))
        sys.exit()
    for argument in arguments:
        verify(Path(argument), "--independent-rate" in sys.argv)
        if "--inflection" in sys.argv:
            verify_inflection(Path(argument))
        if (Path(argument) / "pitch-ceiling.wav").is_file():
            verify_pitch_range(Path(argument))
        if (Path(argument) / "legacy-pause-bank-128.wav").is_file():
            for pitch, length in ((128, 22016), (256, 5486)):
                pcm = samples(Path(argument) / f"legacy-pause-bank-{pitch}.wav")
                assert len(pcm) == length and not any(pcm), (pitch, len(pcm))
            print("Historical pause marks match the original sample counts in both voice banks")
        if (Path(argument) / "legacy-pause-25000.wav").is_file():
            folder = Path(argument)
            for name, reference in (("25000", (558588, 0x15fc0964)), ("60000", (1330338, 0x39eb58b4)),
                                    ("99999", (1330338, 0x39eb58b4))):
                pcm = samples(folder / f"legacy-pause-{name}.wav")
                assert pcm_fingerprint(pcm) == reference, (name, pcm_fingerprint(pcm))
            print("Historical pauses retain the following speech and stop at 60000 ms")
        if (Path(argument) / "cadence-noise-h.wav").is_file():
            verify_cadence_noise(Path(argument))
        if (Path(argument) / "voiced-pitch-s-neutral.wav").is_file():
            verify_voiced_pitch(Path(argument))
        if (Path(argument) / "palatal-si-neutral.wav").is_file():
            verify_palatal_pitch(Path(argument))
        if (Path(argument) / "historic-mark-number-ellipsis.wav").is_file():
            verify_historical_sentence_marks(Path(argument))
        if (Path(argument) / "preface-open-100.wav").is_file():
            verify_preface_question(Path(argument))
        if (Path(argument) / "clause-flat.wav").is_file():
            verify_clauses(Path(argument))
        if (Path(argument) / "cadence-monosyllable-period.wav").is_file():
            verify_short_cadence(Path(argument))
        if (Path(argument) / "ellipsis-flat.wav").is_file():
            verify_ellipsis_questions(Path(argument))
        if (Path(argument) / "separate-terminal-question-reference.wav").is_file():
            verify_separate_terminal(Path(argument))
        if (Path(argument) / "cadence-continuity-0-full.wav").is_file():
            verify_cadence_continuity(Path(argument))
        if (Path(argument) / "address-dotted-suffix.wav").is_file():
            for name, reference in {
                "dotted-suffix": (113491, 0x33da823f),
                "dotted-port": (113491, 0x33da823f),
                "dotted-domain": (135242, 0xcee15e49),
                "vowel-digit": (82228, 0xa4bb01cc),
            }.items():
                actual = pcm_fingerprint(samples(Path(argument) / f"address-{name}.wav"))
                assert actual == reference, (name, actual, reference)
            print("Dotted address boundaries and email spelling match the historical voice")
        if (Path(argument) / "address-bare-path.wav").is_file():
            for name in ("bare", "mail"):
                path = samples(Path(argument) / f"address-{name}-path.wav")
                host = samples(Path(argument) / f"address-{name}-host.wav")
                assert path[: len(host)] == host and len(path) > len(host) + 6000, name
            print("A bare host and a mail address leave their path for normal pronunciation")
        if (Path(argument) / "host-label-number.wav").is_file():
            folder = Path(argument)
            assert pcm_fingerprint(samples(folder / "host-label-number.wav")) == (79058, 0x0038a0f4)
            assert pcm_fingerprint(samples(folder / "host-label-after-suffix.wav")) == (81193, 0x4d746249)
            assert samples(folder / "host-label-foreign.wav") == samples(folder / "host-label-known.wav")
            print("Spoken numeric domain labels and silent trailing é match the historical voice")
        if (Path(argument) / "address-short-local.wav").is_file():
            folder = Path(argument)
            for name, reference in {
                "address-short-local": (66326, 0xaf1a8b9c),
                "address-consonant-local": (95330, 0x5a03b22f),
                "host-label-vowel-pair": (70735, 0xd9e9bbcc),
            }.items():
                actual = pcm_fingerprint(samples(folder / f"{name}.wav"))
                assert actual == reference, (name, actual, reference)
            print("Local-part spelling and adjacent domain vowels match the historical voice")
        if (Path(argument) / "long-context-abbr.wav").is_file():
            lengths = [767876, 783420, 779306, 767876]
            for suffix, length in zip(("", "-hyphen", "-stop", "-disabled"), lengths):
                assert len(samples(Path(argument) / f"long-context-abbr{suffix}.wav")) == length, suffix
            print("Long SAPI phrases preserve contextual W and Z around whitespace, a hyphen and a period")
        if (Path(argument) / "panel-long-open-flat.wav").is_file():
            verify_sapi_questions(Path(argument))
        if (Path(argument) / "choice-direct-0.wav").is_file():
            verify_choice_questions(Path(argument))
        if (Path(argument) / "clause-dash-polar-0.wav").is_file():
            verify_dash_questions(Path(argument))
        if (Path(argument) / "sapi-paragraph-form-feed.wav").is_file():
            verify_sapi_paragraphs(Path(argument))
        if (Path(argument) / "historical-cr.wav").is_file():
            assert pcm_fingerprint(samples(Path(argument) / "historical-cr.wav")) == (27562, 0xa60bf7e5)
            assert pcm_fingerprint(samples(Path(argument) / "historical-vt.wav")) == (11735, 0x5acd2d27)
            if (Path(argument) / "historical-cr-repeat.wav").is_file():
                for case, expected in (("cr-repeat", (52943, 0x70A905A1)), ("lf-repeat", (73083, 0xBD5859D4)),
                                       ("cr-numbers", (87223, 0x9785610D))):
                    actual = pcm_fingerprint(samples(Path(argument) / f"historical-{case}.wav"))
                    assert actual == expected, (case, actual, expected)
            print("Historical carriage return and vertical tab match the original voice")
        if (Path(argument) / "historical-vt-number.wav").is_file():
            for name, reference in {
                "vt-number": (19736, 0x0BCE207F),
                "unit-separator": (50724, 0x3861D5FC),
                "soft-hyphen": (21198, 0x1B43D8FE),
                "number-underscore": (88143, 0xD1D31170),
                "vowel-number": (61197, 0x33B3EB78),
            }.items():
                actual = pcm_fingerprint(samples(Path(argument) / f"historical-{name}.wav"))
                assert actual == reference, (name, actual, reference)
            print("Historical numeric and silent word boundaries match the original voice")
        if (Path(argument) / "unicode-word-joined.wav").is_file():
            folder = Path(argument)
            joined = samples(folder / "unicode-word-joined.wav")
            separated = samples(folder / "unicode-word-separated.wav")
            for kind in ("word-joiner", "zero-width-joiner", "zero-width-nonjoiner"):
                assert samples(folder / f"unicode-{kind}.wav") == joined, kind
            assert samples(folder / "unicode-zero-width-space.wav") == separated
            assert joined != separated
            print("Unicode join controls and zero-width spaces preserve the intended word boundaries")
        if (Path(argument) / "canonical-decomposed.wav").is_file():
            assert samples(Path(argument) / "canonical-decomposed.wav") == samples(
                Path(argument) / "canonical-precomposed.wav"
            )
            print("Polish letters with combining marks match the precomposed text")
        if (Path(argument) / "wav-mono-22050-only.wav").is_file():
            verify_linked_audio(Path(argument))
        if (Path(argument) / "panel-punctuation-dot.wav").is_file():
            verify_read_punctuation(Path(argument))
        if (Path(argument) / "decimal-group.wav").is_file():
            verify_decimals(Path(argument))
        if (Path(argument) / "numeric-dot-list.wav").is_file():
            verify_numeric_symbols(Path(argument))
        if (Path(argument) / "context-po.wav").is_file():
            verify_word_context(Path(argument))
        if (Path(argument) / "panel-emoticons-off.wav").is_file():
            verify_emoticons(Path(argument))
        if (Path(argument) / "repeated-vertical-bar.wav").is_file():
            for name, reference in (
                ("vertical-bar", (65883, 0x22b02d8b)),
                ("hard-space", (65715, 0x8d600b2d)),
                ("dotted-digits", (77784, 0xfe7dc892)),
            ):
                assert pcm_fingerprint(samples(Path(argument) / f"repeated-{name}.wav")) == reference, name
            print("Repeated symbols and dotted digits match the original voice")
        if (Path(argument) / "long-ty-4000.wav").is_file():
            for count, reference in (
                (2047, (123895, 0xa929525a)),
                (2048, (122581, 0xf9000703)),
                (2049, (127637, 0x3615cbfe)),
                (2500, (106660, 0x78f0cf15)),
                (4000, (95352, 0x409c9de3)),
            ):
                assert pcm_fingerprint(samples(Path(argument) / f"long-ty-{count}.wav")) == reference, count
            print("Long repetitions and following text match the original voice")
        if (Path(argument) / "long-repetition-decomposed.wav").is_file():
            assert samples(Path(argument) / "long-repetition-decomposed.wav") == samples(
                Path(argument) / "long-repetition-precomposed.wav"
            )
            assert pcm_fingerprint(samples(Path(argument) / "long-repetition-emoji.wav")) == (119592, 0x1904f58f)
            print("Long repetitions preserve Polish combining marks and an adjacent emoji")
        if (Path(argument) / "tagged-repetition-volume.wav").is_file():
            for name, reference in (
                ("volume", (119592, 0xc4bda738)),
                ("reset", (119592, 0x3d19e0d0)),
                ("pause", (126207, 0x6bd6a5d7)),
                ("pitch", (92309, 0xc9c2145b)),
            ):
                assert pcm_fingerprint(samples(Path(argument) / f"tagged-repetition-{name}.wav")) == reference, name
            assert pcm_fingerprint(samples(Path(argument) / "tagged-repetition-double.wav")) == (191199, 0x601ccb43)
            print("Long repetitions preserve native volume, reset, pause and pitch tags")
        if (Path(argument) / "classic-ringing-iy.wav").is_file():
            for name, reference in (("iy", (26316, 0x12699838)), ("yi", (28018, 0x63135b04))):
                assert pcm_fingerprint(samples(Path(argument) / f"classic-ringing-{name}.wav")) == reference
                letters = (143699, 0x6b64e3ab) if name == "iy" else (143157, 0xffa4efde)
                assert pcm_fingerprint(samples(Path(argument) / f"classic-ringing-{name}-off.wav")) == letters
            assert pcm_fingerprint(samples(Path(argument) / "classic-ringing-long.wav")) == (7323267, 0x811126d9)
            print("Classic ringing in both orders matches the original units. The off setting reads the letters.")
        if (Path(argument) / "rms-ignored-symbols.wav").is_file():
            assert pcm_fingerprint(samples(Path(argument) / "rms-ignored-symbols.wav")) == (25507, 0xcdb1d242)
            assert pcm_fingerprint(samples(Path(argument) / "rms-polish-symbols.wav")) == (118217, 0xed8c4a07)
            print("Historical character reading skips unnamed symbols and retains Polish names")
        if (Path(argument) / "rms-hard-spaces.wav").is_file():
            for name, reference in (
                ("rms-hard-spaces", (48134, 0x8813ef5a)),
                ("rms-pound-toggle", (35600, 0x9c0baddc)),
                ("prose-pound", (13328, 0x603c7e61)),
                ("prose-hard-space", (21198, 0x1b43d8fe)),
            ):
                assert pcm_fingerprint(samples(Path(argument) / f"{name}.wav")) == reference, name
            print("Nonbreaking spaces and the pound glyph follow the original native pronunciation")
        if (Path(argument) / "diacritic-abbreviation.wav").is_file():
            assert pcm_fingerprint(samples(Path(argument) / "diacritic-abbreviation.wav")) == (56404, 0x1e8dd7d1)
            print("Polish abbreviation beginning with a diacritic matches the original PCM")
        if (Path(argument) / "address-path-close.wav").is_file():
            path, plain, host, mail = (
                samples(Path(argument) / f"address-{name}.wav")
                for name in ("path-close", "path-plain", "host-close", "mail-adjacent")
            )
            assert path == plain and len(host) > len(path)
            assert pcm_fingerprint(mail) == (110411, 0x11c830ed)
            numbered = samples(Path(argument) / "address-mail-numbered.wav")
            assert pcm_fingerprint(numbered) == (154031, 0x50419010)
            print("SAPI preserves the historical HTTP path and email punctuation boundaries")
        if (Path(argument) / "address-host-fragment.wav").is_file():
            spoken, within_path, plain = (
                samples(Path(argument) / f"address-{name}.wav")
                for name in ("host-fragment", "path-fragment", "path-before-fragment")
            )
            assert within_path == plain and len(spoken) > len(plain) + 6000
            print("A hash immediately after the HTTP host leaves its following text for speech")
        if (Path(argument) / "address-mail-empty-field.wav").is_file():
            folder = Path(argument)
            assert samples(folder / "address-mail-empty-field.wav") == samples(folder / "address-mail-no-field.wav")
            for name, reference in {"digit": (111175, 0x9b19159a), "mark": (107389, 0x2e79a16c)}.items():
                actual = pcm_fingerprint(samples(folder / f"address-mail-{name}-field.wav"))
                assert actual == reference, (name, actual, reference)
            print("Local address fields preserve historical spelling and punctuation pauses")
        if (Path(argument) / "address-mail-escape.wav").is_file():
            for name, reference in (
                ("escape", (125943, 0xcac3b982)),
                ("invalid-escape", (120181, 0xb49370f1)),
                ("local-parentheses", (88074, 0xabac812d)),
            ):
                actual = pcm_fingerprint(samples(Path(argument) / f"address-mail-{name}.wav"))
                assert actual == reference, (name, actual, reference)
            print("Local address escapes and parentheses match the original voice")
        if (Path(argument) / "layout-crlf.wav").is_file():
            for name in ("tab", "crlf", "crlf-space", "double-tab", "nonbreaking-words"):
                assert samples(Path(argument) / f"layout-{name}.wav") == samples(
                    Path(argument) / f"layout-{name}-reference.wav"
                ), name
            print("SAPI preserves layout and pronunciation at the buffer boundary")
