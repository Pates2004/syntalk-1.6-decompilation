using System.ComponentModel;
using System.Diagnostics;
using System.Globalization;
using System.Runtime.InteropServices;
using System.Text.RegularExpressions;
using System.Text.Json;

namespace Syntalk.Sapi5Engine;

[ComVisible(true)]
[Guid(ClassId)]
[ClassInterface(ClassInterfaceType.None)]
[ComDefaultInterface(typeof(ISpTtsEngine))]
public sealed class SyntalkSapi5Engine : ISpTtsEngine, ISpObjectWithToken
{
    public const string ClassId = "D5A5A8B1-3B18-46E7-8BF3-59FE39F7C5CB";
    private const ushort WordBoundaryEvent = 5;
    private const ushort PhonemeEvent = 6;
    private const ushort SentenceBoundaryEvent = 7;
    private readonly record struct Sentence(uint Start, uint End, NativeVoice.SpeechState InitialState);
    private static readonly Regex VoiceControl = new(@"\\(?:(?:rst|dlg)\\|(?:pau|pit|spd|vol|mrk)=[^\\]{1,5}\\|(?:rms|rmw|pro)=[^\\]?\\|alf=\([^\\]{0,1024}\)\\|wav=""[^""]+""\\)",
        RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);
    private static readonly Regex CharacterReadingControl = new(@"\\rms=[^\\]?\\",
        RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);
    private static readonly Regex LongRepetition = new(
        @"(?<![\w/@])(?:([\p{L}\p{Nd}])\1{7,}|(([\p{L}\p{Nd}])[\p{L}\p{Nd}])\2{3,}\3?)(?![\w@])",
        RegexOptions.CultureInvariant);
    private static readonly Regex MultiwordNumber = new(
        @"(?<![0-9])(?:[0-9]+[ \t]*(?:Jan|Feb|Mar|Apr|May|Jun|Jul|Aug|Sep|Oct|Nov|Dec)[ \t]*[0-9]+" +
        @"|[0-9]{1,2}:[0-9]*(?::[0-9]*)?[ \t]+[aApP][mM](?!\w)" +
        @"|-?[0-9]+(?:[ \u00a0\u202f][0-9]{3})*[ \u00a0\u202f]?[\u00bc-\u00be\u2150-\u215e]" +
        @"|-?(?:[0-9]+(?:[\u00a0\u202f][0-9]{3})+|[0-9]{1,3}(?: [0-9]{3})+))(?![0-9])",
        RegexOptions.CultureInvariant);
    private const string LineEnd = @"(?:\r\n|\r(?!\n)|(?<!\r)\n)";
    private static readonly Regex ParagraphBreak = new($@"(?:{LineEnd}(?:[ \t]*{LineEnd})+[ \t]*|\u2029+|\f+)",
        RegexOptions.CultureInvariant);
    private readonly object _tokenLock = new();
    private IntPtr _token;

    public SyntalkSapi5Engine()
    {
        var expectedStateSize = IntPtr.Size == 8 ? 72 : 52;
        var expectedFragmentSize = IntPtr.Size == 8 ? 96 : 68;
        if (IntPtr.Size is not (4 or 8))
            throw new PlatformNotSupportedException("The SAPI 5 adapter requires x86 or x64.");
        if (Marshal.SizeOf<SpvState>() != expectedStateSize ||
            Marshal.SizeOf<SpvTextFragment>() != expectedFragmentSize)
            throw new TypeLoadException($"Unexpected SAPI 5 structure layout for a {IntPtr.Size * 8}-bit process.");
    }

    ~SyntalkSapi5Engine()
    {
        lock (_tokenLock)
        {
            if (_token != IntPtr.Zero) Marshal.Release(_token);
            _token = IntPtr.Zero;
        }
    }

    public int SetObjectToken(IntPtr token)
    {
        lock (_tokenLock)
        {
            if (token != IntPtr.Zero) Marshal.AddRef(token);
            if (_token != IntPtr.Zero) Marshal.Release(_token);
            _token = token;
        }
        return Sapi5.Ok;
    }

    public int GetObjectToken(out IntPtr token)
    {
        lock (_tokenLock)
        {
            token = _token;
            if (token == IntPtr.Zero) return Sapi5.False;
            Marshal.AddRef(token);
            return Sapi5.Ok;
        }
    }

    public int GetOutputFormat(IntPtr targetFormatId, IntPtr targetWaveFormat, out Guid outputFormatId, out IntPtr outputWaveFormat)
    {
        outputFormatId = Sapi5.WaveFormatExId;
        outputWaveFormat = IntPtr.Zero;
        try
        {
            var format = WaveFormatEx.Pcm22050Mono16;
            outputWaveFormat = Marshal.AllocCoTaskMem(Marshal.SizeOf<WaveFormatEx>());
            Marshal.StructureToPtr(format, outputWaveFormat, false);
            return Sapi5.Ok;
        }
        catch (Exception exception)
        {
            if (outputWaveFormat != IntPtr.Zero) Marshal.FreeCoTaskMem(outputWaveFormat);
            outputWaveFormat = IntPtr.Zero;
            return Marshal.GetHRForException(exception);
        }
    }

    public int Speak(uint speakFlags, ref Guid formatId, IntPtr waveFormat, IntPtr textFragmentList, ISpTtsEngineSite outputSite)
    {
        if (outputSite is null) return Sapi5.Pointer;
        try
        {
            SpeechSettings settings;
            try { settings = SpeechSettings.Read(NativeVoice.InstallationDirectory); }
            catch (Exception exception) when (exception is IOException or UnauthorizedAccessException or
                JsonException or InvalidDataException)
            {
                settings = new();
            }
            var current = textFragmentList;
            ulong audioOffset = 0;
            uint questionLead = 0;
            var cadence = new NativeVoice.CadenceState();
            var speechState = new NativeVoice.SpeechState();
            using var legacyQueue = new NativeVoice.QueueState();
            var useLegacyQueue = HasEmptyPause(current, settings);
            var lineBreakAtFragmentEnd = false;
            var settingsRequested = false;
            Action? requestSettings = settings.AllowSettingsCommand ? () => settingsRequested = true : null;
            Sapi5.ThrowIfFailed(outputSite.GetEventInterest(out var interest), "ISpTTSEngineSite.GetEventInterest");
            var reportWords = (interest & (1UL << WordBoundaryEvent)) != 0;
            var reportPhonemes = (interest & (1UL << PhonemeEvent)) != 0;
            var reportSentences = (interest & (1UL << SentenceBoundaryEvent)) != 0;
            var sentenceRanges = reportSentences ? FindSentences(current, outputSite, settings) : null;
            var sentences = sentenceRanges is null ? null : new Queue<Sentence>(sentenceRanges);
            uint? lastSource = null;
            uint? resumeAt = null;
            while (current != IntPtr.Zero || (outputSite.GetActions() & Sapi5.ActionSkip) != 0)
            {
                var actions = outputSite.GetActions();
                if ((actions & Sapi5.ActionAbort) != 0) break;
                if ((actions & Sapi5.ActionSkip) != 0)
                {
                    Sapi5.ThrowIfFailed(outputSite.GetSkipInfo(out var kind, out var count), "ISpTTSEngineSite.GetSkipInfo");
                    sentenceRanges ??= FindSentences(textFragmentList, outputSite, settings);
                    if ((outputSite.GetActions() & Sapi5.ActionAbort) != 0) break;
                    if (kind != Sapi5.SkipSentence || sentenceRanges.Count == 0)
                    {
                        Sapi5.ThrowIfFailed(outputSite.CompleteSkip(0), "ISpTTSEngineSite.CompleteSkip");
                        break;
                    }
                    var from = FindSentenceIndex(sentenceRanges, lastSource ?? sentenceRanges[0].Start);
                    var target = (int)Math.Clamp((long)from + count, 0, sentenceRanges.Count);
                    Sapi5.ThrowIfFailed(outputSite.CompleteSkip(target - from), "ISpTTSEngineSite.CompleteSkip");
                    if (target >= sentenceRanges.Count) break;
                    var destination = sentenceRanges[target];
                    resumeAt = destination.Start;
                    lastSource = resumeAt;
                    current = textFragmentList;
                    questionLead = 0;
                    cadence = default;
                    lineBreakAtFragmentEnd = false;
                    speechState = destination.InitialState;
                    legacyQueue.Reset();
                    settingsRequested = false;
                    if (reportSentences) sentences = new Queue<Sentence>(sentenceRanges.Skip(target));
                    continue;
                }
                if (current == IntPtr.Zero) break;
                var fragment = Marshal.PtrToStructure<SpvTextFragment>(current);
                var next = fragment.Next;
                if (resumeAt is uint position)
                {
                    if (!SeekFragment(ref fragment, position))
                    {
                        current = next;
                        continue;
                    }
                    resumeAt = null;
                }
                if (fragment.State.Action == SpvAction.Bookmark)
                    EmitBookmark(fragment, outputSite, audioOffset);
                else if (fragment.State.Action == SpvAction.Section)
                {
                    questionLead = 0;
                    cadence = default;
                    speechState.StartPhrase();
                    legacyQueue.Reset();
                    lineBreakAtFragmentEnd = false;
                }
                else
                    audioOffset += ProcessFragment(fragment, outputSite, audioOffset, settings, ref questionLead,
                        requestSettings, reportWords, reportPhonemes, sentences, ref lastSource, ref speechState,
                        ref cadence, ref lineBreakAtFragmentEnd, useLegacyQueue, legacyQueue, ref next);
                current = next;
            }
            if (settingsRequested && !WaveAudio.IsInterrupted(outputSite)) OpenPronunciationSettings();
            return Sapi5.Ok;
        }
        catch (Exception exception)
        {
            return Marshal.GetHRForException(exception);
        }
    }

    private static int FindSentenceIndex(List<Sentence> sentences, uint position)
    {
        var index = sentences.FindLastIndex(sentence => sentence.Start <= position);
        return Math.Max(0, index);
    }

    private static bool SeekFragment(ref SpvTextFragment fragment, uint position)
    {
        if (fragment.State.Action is not (SpvAction.Speak or SpvAction.Pronounce or SpvAction.SpellOut) ||
            fragment.TextStart == IntPtr.Zero || fragment.TextLength == 0) return false;
        if (position <= fragment.TextSourceOffset) return true;
        var skip = position - fragment.TextSourceOffset;
        if (skip >= fragment.TextLength) return false;
        if (fragment.State.Action == SpvAction.Pronounce) return true;
        fragment.TextStart = IntPtr.Add(fragment.TextStart, checked((int)skip * sizeof(char)));
        fragment.TextLength -= skip;
        fragment.TextSourceOffset = position;
        return true;
    }

    private static List<Sentence> FindSentences(IntPtr current, ISpTtsEngineSite site, SpeechSettings settings)
    {
        var sentences = new List<Sentence>();
        uint? sentenceStart = null;
        uint sentenceEnd = 0;
        var speechState = new NativeVoice.SpeechState();
        var sentenceState = speechState;
        bool IsCancelled() => (site.GetActions() & Sapi5.ActionAbort) != 0;
        void CompleteSentence()
        {
            if (sentenceStart is uint start && sentenceEnd > start)
                sentences.Add(new Sentence(start, sentenceEnd, sentenceState));
            sentenceStart = null;
            sentenceEnd = 0;
        }

        while (current != IntPtr.Zero && !IsCancelled())
        {
            var fragment = Marshal.PtrToStructure<SpvTextFragment>(current);
            current = fragment.Next;
            if (fragment.State.Action == SpvAction.Section)
            {
                CompleteSentence();
                speechState.StartPhrase();
                continue;
            }
            if (fragment.State.Action == SpvAction.Silence && fragment.State.SilenceMilliseconds > 0)
                speechState.StartPhrase();
            if (fragment.State.Action is not (SpvAction.Speak or SpvAction.Pronounce or SpvAction.SpellOut) ||
                fragment.TextStart == IntPtr.Zero || fragment.TextLength == 0) continue;

            var text = Marshal.PtrToStringUni(fragment.TextStart, checked((int)fragment.TextLength)) ?? string.Empty;
            if (fragment.State.Action is SpvAction.Pronounce or SpvAction.SpellOut)
            {
                var leading = text.Length - text.TrimStart().Length;
                var trailing = text.TrimEnd().Length;
                if (trailing > leading)
                {
                    if (sentenceStart is null) sentenceState = speechState;
                    sentenceStart ??= fragment.TextSourceOffset + (uint)leading;
                    sentenceEnd = fragment.TextSourceOffset + (uint)trailing;
                }
                continue;
            }
            text = NormalizeParagraphs(text, true, out var sourcePositions);
            foreach (var (chunk, offset, _) in SplitText(text, settings.SpeakSpaces || speechState.ReadsCharacters,
                false, settings.DetectCountedRepetitions))
            {
                var source = fragment.TextSourceOffset + (uint)offset;
                if (!NativeVoice.ScanSentences(chunk, settings, IsCancelled, (start, end, terminated, initial) =>
                    {
                        if (end > start && sentenceStart is null)
                        {
                            sentenceStart = sourcePositions is null
                                ? source + (uint)start
                                : fragment.TextSourceOffset + (uint)sourcePositions[offset + (int)start];
                            sentenceState = initial;
                        }
                        if (sentenceStart is not null && end > 0)
                        {
                            var sourceEnd = sourcePositions is null
                                ? source + (uint)end
                                : fragment.TextSourceOffset + (uint)sourcePositions[offset + (int)end - 1] + 1;
                            sentenceEnd = Math.Max(sentenceEnd, sourceEnd);
                        }
                        if (terminated) CompleteSentence();
                    }, ref speechState)) return sentences;
            }
        }
        CompleteSentence();
        return sentences;
    }

    private static void OpenPronunciationSettings()
    {
        if (!Environment.UserInteractive) return;
        var directory = Path.Combine(NativeVoice.InstallationDirectory, "Panel");
        var startInfo = new ProcessStartInfo(Path.Combine(directory, "Syntalk.ControlPanel.exe"))
        {
            UseShellExecute = false,
            WorkingDirectory = directory,
        };
        startInfo.ArgumentList.Add("--pronunciation");
        try { using var process = Process.Start(startInfo); }
        catch (Win32Exception error) { Trace.TraceWarning("SynTalk could not open the pronunciation panel. {0}", error.Message); }
    }

    private static void EmitBookmark(SpvTextFragment fragment, ISpTtsEngineSite site, ulong audioOffset)
    {
        if (fragment.TextStart == IntPtr.Zero) return;
        var bookmark = Marshal.PtrToStringUni(fragment.TextStart, checked((int)fragment.TextLength))
            ?? string.Empty;
        EmitBookmark(bookmark, site, audioOffset);
    }

    private static void EmitBookmark(string bookmark, ISpTtsEngineSite site, ulong audioOffset)
    {
        const ushort bookmarkEvent = 4;
        const ushort stringParameter = 4;
        Sapi5.ThrowIfFailed(site.GetEventInterest(out var interest), "ISpTTSEngineSite.GetEventInterest");
        if ((interest & (1UL << bookmarkEvent)) == 0) return;
        var data = new SpEvent
        {
            EventId = bookmarkEvent,
            ParameterType = stringParameter,
            AudioOffset = audioOffset,
            WParam = uint.TryParse(bookmark, out var number) ? new UIntPtr(number) : UIntPtr.Zero,
            LParam = Marshal.StringToCoTaskMemUni(bookmark),
        };
        try { Sapi5.ThrowIfFailed(site.AddEvents(ref data, 1), "ISpTTSEngineSite.AddEvents"); }
        finally { Marshal.FreeCoTaskMem(data.LParam); }
    }

    private static bool SameVoice(SpvState first, SpvState next) =>
        next.Action == SpvAction.Speak && first.LanguageId == next.LanguageId &&
        first.RateAdjust == next.RateAdjust && first.Volume == next.Volume &&
        first.PitchAdjust.MiddleAdjust == next.PitchAdjust.MiddleAdjust &&
        first.PitchAdjust.RangeAdjust == next.PitchAdjust.RangeAdjust &&
        first.EmphasisAdjust == next.EmphasisAdjust;

    private static string JoinSplitRepetitions(string text, ref SpvTextFragment fragment, ref IntPtr next,
        out List<(int Start, uint Source)>? sourceRanges)
    {
        sourceRanges = null;
        // A neutral XML tag may interrupt a single token. Preserve the source
        // offsets on either side of the tag for SAPI's word events.
        while (next != IntPtr.Zero && char.IsLetterOrDigit(text[^1]))
        {
            var following = Marshal.PtrToStructure<SpvTextFragment>(next);
            if (!SameVoice(fragment.State, following.State) || following.TextStart == IntPtr.Zero ||
                following.TextLength == 0 || !char.IsLetterOrDigit((char)Marshal.ReadInt16(following.TextStart)))
                break;
            var tail = Marshal.PtrToStringUni(following.TextStart, checked((int)following.TextLength))!;
            var combined = text + tail;
            var match = LongRepetition.Match(combined);
            while (match.Success && match.Index + match.Length <= text.Length) match = match.NextMatch();
            if (!match.Success || match.Index >= text.Length) break;
            sourceRanges ??= [(0, fragment.TextSourceOffset)];
            sourceRanges.Add((text.Length, following.TextSourceOffset));
            text = combined;
            next = fragment.Next = following.Next;
            fragment.TextLength = (uint)text.Length;
        }
        return text;
    }

    private static ulong ProcessFragment(SpvTextFragment fragment, ISpTtsEngineSite site, ulong audioOffset,
        SpeechSettings settings, ref uint questionLead, Action? requestSettings, bool reportWords, bool reportPhonemes,
        Queue<Sentence>? sentences, ref uint? lastSource, ref NativeVoice.SpeechState speechState,
        ref NativeVoice.CadenceState cadence, ref bool lineBreakAtFragmentEnd, bool useLegacyQueue,
        NativeVoice.QueueState legacyQueue, ref IntPtr nextFragment)
    {
        if (fragment.State.Action == SpvAction.Silence)
        {
            if (fragment.State.SilenceMilliseconds > 0)
            {
                questionLead = 0;
                cadence = default;
                speechState.StartPhrase();
                legacyQueue.Reset();
                lineBreakAtFragmentEnd = false;
            }
            return WaveAudio.WriteSilence(fragment.State.SilenceMilliseconds, site);
        }
        if (fragment.State.Action is not (SpvAction.Speak or SpvAction.Pronounce or SpvAction.SpellOut)) return 0;
        var pronunciation = fragment.State.Action == SpvAction.Pronounce
            ? PolishPronunciation.Read(fragment.State.PhoneIds, fragment.State.LanguageId)
            : null;
        var text = pronunciation ?? (fragment.TextStart != IntPtr.Zero && fragment.TextLength > 0
            ? Marshal.PtrToStringUni(fragment.TextStart, checked((int)fragment.TextLength)) ?? string.Empty
            : string.Empty);
        var spellOut = fragment.State.Action == SpvAction.SpellOut;
        if (fragment.State.Action != SpvAction.Speak) cadence = default;
        if (settings.Inflection > 0 && fragment.State.Action == SpvAction.Speak && !speechState.ReadsCharacters)
        {
            // A rate change can leave the line ending in the preceding SAPI fragment.
            var content = text.AsSpan().TrimStart(" \t\r\n\u00a0");
            if (lineBreakAtFragmentEnd && StartsDialogueDash(content))
            {
                questionLead = 0;
                cadence = default;
                speechState.StartPhrase();
            }
            var trimmedEnd = text.AsSpan().TrimEnd(" \t\u00a0");
            if (!trimmedEnd.IsEmpty) lineBreakAtFragmentEnd = trimmedEnd[^1] is '\r' or '\n';
        }
        else lineBreakAtFragmentEnd = false;
        if (text.Length == 0) return 0;
        List<(int Start, uint Source)>? sourceRanges = null;
        if (fragment.State.Action == SpvAction.Speak && !speechState.ReadsCharacters)
            text = JoinSplitRepetitions(text, ref fragment, ref nextFragment, out sourceRanges);
        if (!useLegacyQueue && !spellOut && text.Length > MaxNativeText &&
            LongRepetition.Matches(text).Any(match => match.Length >= StandardNativeText))
        {
            useLegacyQueue = true;
            legacyQueue.Reset();
        }
        var trackWords = fragment.TextLength > 0;
        List<int>? paragraphSourcePositions = null;
        if (!spellOut && (settings.ParagraphPause > 0 || settings.Inflection > 0))
            text = NormalizeParagraphs(text, trackWords && pronunciation is null, out paragraphSourcePositions);

        var siteRate = 0;
        var siteVolume = (ushort)100;
        Sapi5.ThrowIfFailed(site.GetRate(out siteRate), "ISpTTSEngineSite.GetRate");
        Sapi5.ThrowIfFailed(site.GetVolume(out siteVolume), "ISpTTSEngineSite.GetVolume");
        var speed = MapSpeed(siteRate + fragment.State.RateAdjust) * MapSpeed(settings.RateOffset);
        if (settings.RateBoost) speed *= SpeechSettings.BoostFactor;
        var pitchFactor = MapPitchFactor(fragment.State.PitchAdjust.MiddleAdjust) *
            Math.Min(2.5f, MathF.Pow(2f, settings.PitchOffset / 12f));
        var requestedVolume = fragment.State.Volume <= 100 ? fragment.State.Volume : 100;
        var volume = Math.Min(siteVolume, requestedVolume) / 100f * (settings.Volume / 100f);
        ulong bytes = 0;
        var continuesFragment = (settings.Inflection > 0 || useLegacyQueue) && HasFollowingSpeech(fragment.Next);
        // The queue can emit a word from a previous chunk. Its position is
        // relative to the start of this fragment, before SAPI source mapping.
        var absoluteWords = trackWords && useLegacyQueue && text.Length > MaxNativeText;
        var canUseContext = fragment.State.Action == SpvAction.Speak && !settings.SpeakSpaces &&
            !VoiceControl.IsMatch(text);
        foreach (var (chunk, sourceStart, continuesSpeech) in
            SplitText(text, settings.SpeakSpaces || speechState.ReadsCharacters, spellOut,
                settings.DetectCountedRepetitions, useLegacyQueue))
        {
            if (WaveAudio.IsInterrupted(site)) break;
            var spokenEnd = sourceStart + chunk.Length;
            var rawContext = string.Empty;
            var reachesRawEnd = false;
            if (!useLegacyQueue && settings.Inflection == 0 && !continuesSpeech && canUseContext && !speechState.ReadsCharacters &&
                chunk.Length < MaxNativeText && fragment.Next != IntPtr.Zero)
            {
                rawContext = FollowingRawContext(fragment, text.AsSpan(spokenEnd),
                    settings.ParagraphPause > 0 || settings.Inflection > 0, text[^1], out reachesRawEnd);
                if (rawContext.Length <= text.Length - spokenEnd || rawContext.Contains('\\') ||
                    (!IsLayoutOrMark(chunk[^1]) && !HasLeadingLayoutOrMark(rawContext)))
                    rawContext = string.Empty;
            }
            if (!useLegacyQueue && !spellOut && !speechState.HasPendingPunctuation && !speechState.ReadsCharacters &&
                !settings.SpeakSpaces && rawContext.Length == 0 &&
                !settings.ReadPunctuation && !chunk.Contains('\f') &&
                chunk.All(character => char.IsWhiteSpace(character) || ".,-–—…·".Contains(character)) &&
                (settings.Inflection == 0 || !chunk.Contains(',')) &&
                !chunk.Contains("...", StringComparison.Ordinal) &&
                !chunk.Contains("----", StringComparison.Ordinal))
            {
                if (chunk.IndexOfAny(['.', '…']) >= 0)
                {
                    questionLead = 0;
                    cadence = default;
                    speechState.StartPhrase();
                    bytes += WaveAudio.WriteSilence(80, site);
                }
                continue;
            }
            var events = new List<(uint Id, long Position, uint SourceLength)>();
            List<(uint Id, long Start, long End, bool Stressed)>? units = reportPhonemes ? [] : null;
            void RecordWord(uint start, uint length, long position)
            {
                if (pronunciation is not null)
                {
                    events.Add((fragment.TextSourceOffset, position, fragment.TextLength));
                    return;
                }
                var first = checked((int)start) + (absoluteWords ? 0 : sourceStart);
                var last = first + checked((int)length) - 1;
                if (paragraphSourcePositions is not null)
                {
                    first = paragraphSourcePositions[first];
                    last = paragraphSourcePositions[last];
                }
                if (sourceRanges is not null)
                {
                    for (var index = 0; index < sourceRanges.Count; index++)
                    {
                        var range = sourceRanges[index];
                        var end = index + 1 < sourceRanges.Count ? sourceRanges[index + 1].Start : (int)fragment.TextLength;
                        var startInRange = Math.Max(first, range.Start);
                        var endInRange = Math.Min(last + 1, end);
                        if (startInRange < endInRange)
                            events.Add((range.Source + (uint)(startInRange - range.Start), position,
                                (uint)(endInRange - startInRange)));
                    }
                }
                else if (last < fragment.TextLength)
                    events.Add((fragment.TextSourceOffset + (uint)first, position, (uint)(last - first + 1)));
            }
            void RecordUnit(uint id, long position, uint count, bool stressed)
            {
                if (count == 0 || PolishPronunciation.UnitPhones(id).IsEmpty) return;
                if (units!.Count > 0 && units[^1] is var previous && previous.End == position &&
                    (id == 0 && previous.Id == 0 ||
                     (stressed && previous.Stressed && PolishPronunciation.UnitPhones(id)
                         .SequenceEqual(PolishPronunciation.UnitPhones(previous.Id)))))
                {
                    units[^1] = (previous.Id, previous.Start, position + count, stressed);
                }
                else units.Add((id, position, position + count, stressed));
            }
            var spokenText = chunk;
            var lookahead = string.Empty;
            var continuesBeyondContext = continuesSpeech || continuesFragment;
            if (useLegacyQueue && fragment.State.Action == SpvAction.Speak)
            {
                lookahead = FollowingRawContext(fragment, text.AsSpan(sourceStart + chunk.Length),
                    settings.ParagraphPause > 0 || settings.Inflection > 0, '\0', out var reachesEnd);
                continuesBeyondContext = !reachesEnd;
            }
            else if (continuesSpeech && !spellOut && !speechState.ReadsCharacters && !settings.SpeakSpaces)
            {
                var separator = sourceStart + chunk.Length;
                var next = separator;
                while (next < text.Length && text[next] == ' ') next++;
                if ((next > separator || char.IsWhiteSpace(chunk[^1])) &&
                    next - separator <= 32 && chunk.Length + next - separator <= MaxNativeText)
                {
                    var end = Math.Min(next + 192, text.Length);
                    while (end < text.Length && end > next && text[end] != ' ') end--;
                    if (end > next)
                    {
                        lookahead = text[next..end];
                        spokenText += text[separator..next];
                        continuesBeyondContext = end < text.Length || continuesFragment;
                    }
                }
            }
            else if (!continuesSpeech && canUseContext && !speechState.ReadsCharacters && chunk.Length < MaxNativeText)
            {
                if (rawContext.Length > 0)
                {
                    // Keep the original separator and let the native parser decide which fragment owns it.
                    spokenText = text[sourceStart..];
                    lookahead = rawContext[(text.Length - spokenEnd)..];
                    continuesBeyondContext = !reachesRawEnd;
                }
                else if (!text.Contains('\f'))
                {
                    lookahead = FollowingWordContext(fragment, text, spokenEnd, settings.Inflection > 0,
                        out var reachesEnd);
                    if (lookahead.Length > 0 && !char.IsWhiteSpace(spokenText[^1])) spokenText += ' ';
                    if (lookahead.Length > 0) continuesBeyondContext = !reachesEnd;
                }
            }
            var pcm = NativeVoice.Render(spokenText, settings, continuesBeyondContext, spellOut,
                () => WaveAudio.IsInterrupted(site),
                (id, position) => events.Add((id, position, 0)), ref questionLead, trackWords ? RecordWord : null,
                requestSettings, reportPhonemes ? RecordUnit : null, ref speechState, lookahead, ref cadence, pitchFactor,
                useLegacyQueue, legacyQueue, absoluteWords);
            if (pcm is null) break;
            var startToReport = sentences;
            var unitIndex = 0;
            var textIndex = 0;
            var pendingEvents = new List<(ulong Offset, Action Send)>();
            var chunkOffset = audioOffset + bytes;
            while (textIndex < events.Count || (units is not null && unitIndex < units.Count))
            {
                if (units is not null && unitIndex < units.Count &&
                    (textIndex == events.Count || units[unitIndex].Start < events[textIndex].Position))
                {
                    var index = unitIndex++;
                    var unitOffset = (ulong)Math.Round(units[index].Start / (double)speed) * sizeof(short);
                    pendingEvents.Add((unitOffset, () =>
                        EmitPhoneme(units, index, fragment.State.EmphasisAdjust > 0, speed, chunkOffset, site)));
                    continue;
                }

                var (id, position, sourceLength) = events[textIndex++];
                var offset = (ulong)Math.Round(position / (double)speed) * sizeof(short);
                var eventOffset = chunkOffset + offset;
                if (sourceLength == 0)
                    pendingEvents.Add((offset, () => EmitBookmark(id.ToString(CultureInfo.InvariantCulture), site,
                        eventOffset)));
                else
                {
                    while (startToReport is not null && startToReport.TryPeek(out var sentence) && sentence.Start <= id)
                    {
                        startToReport.Dequeue();
                        if (id < sentence.End)
                        {
                            var (start, end, _) = sentence;
                            pendingEvents.Add((offset, () =>
                                EmitBoundary(site, SentenceBoundaryEvent, eventOffset, start, end - start)));
                        }
                    }
                    if (reportWords) pendingEvents.Add((offset, () =>
                        EmitBoundary(site, WordBoundaryEvent, eventOffset, id, sourceLength)));
                }
            }

            var eventIndex = 0;
            void SendEvents(ulong offset)
            {
                while (eventIndex < pendingEvents.Count && pendingEvents[eventIndex].Offset <= offset &&
                    !WaveAudio.IsInterrupted(site)) pendingEvents[eventIndex++].Send();
            }
            var written = WaveAudio.WritePcm(pcm, site, speed, volume,
                pendingEvents.Count == 0 ? null : SendEvents,
                pendingEvents.Count == 0 ? null : () =>
                    eventIndex < pendingEvents.Count ? pendingEvents[eventIndex].Offset : ulong.MaxValue);
            bytes += written;
            foreach (var (id, position, sourceLength) in events)
            {
                if (sourceLength > 0 && (ulong)Math.Round(position / (double)speed) * sizeof(short) < written)
                    lastSource = id;
            }
        }
        return bytes;
    }

    private static void EmitPhoneme(List<(uint Id, long Start, long End, bool Stressed)> units, int index,
        bool emphasis, float speed, ulong chunkOffset, ISpTtsEngineSite site)
    {
        var (id, start, end, stressed) = units[index];
        var phones = PolishPronunciation.UnitPhones(id);
        var sample = (ulong)Math.Round(start / (double)speed);
        var endSample = (ulong)Math.Round(end / (double)speed);
        var duration = (uint)Math.Clamp((long)Math.Round((endSample - sample) * 1000.0 / 22050), 0, ushort.MaxValue);
        var next = PolishPronunciation.Silence;
        if (index + 1 < units.Count && units[index + 1].Start == end)
            next = PolishPronunciation.UnitPhones(units[index + 1].Id)[0];
        var features = (stressed ? 1u : 0u) | (emphasis && id != 0 ? 2u : 0u);
        for (var element = 0; element < phones.Length; element++)
        {
            var last = element == phones.Length - 1;
            var data = new SpEvent
            {
                EventId = PhonemeEvent,
                AudioOffset = chunkOffset + sample * sizeof(short),
                WParam = new UIntPtr(((last ? duration : 0) << 16) | (last ? next : phones[element + 1])),
                LParam = new IntPtr((features << 16) | phones[element]),
            };
            Sapi5.ThrowIfFailed(site.AddEvents(ref data, 1), "ISpTTSEngineSite.AddEvents");
        }
    }

    private static void EmitBoundary(ISpTtsEngineSite site, ushort kind, ulong offset, uint start, uint length)
    {
        var data = new SpEvent
        {
            EventId = kind,
            AudioOffset = offset,
            WParam = new UIntPtr(length),
            LParam = new IntPtr(start),
        };
        Sapi5.ThrowIfFailed(site.AddEvents(ref data, 1), "ISpTTSEngineSite.AddEvents");
    }

    private static bool HasFollowingSpeech(IntPtr current)
    {
        while (current != IntPtr.Zero)
        {
            var fragment = Marshal.PtrToStructure<SpvTextFragment>(current);
            if (fragment.State.Action == SpvAction.Section ||
                fragment.State.Action == SpvAction.Silence && fragment.State.SilenceMilliseconds > 0) return false;
            if (fragment.State.Action == SpvAction.Pronounce && fragment.State.PhoneIds != IntPtr.Zero) return true;
            if (fragment.State.Action is SpvAction.Speak or SpvAction.SpellOut && fragment.TextStart != IntPtr.Zero &&
                fragment.TextLength > 0 && !string.IsNullOrWhiteSpace(
                    Marshal.PtrToStringUni(fragment.TextStart, checked((int)fragment.TextLength)))) return true;
            current = fragment.Next;
        }
        return false;
    }

    private static bool HasEmptyPause(IntPtr current, SpeechSettings settings)
    {
        while (current != IntPtr.Zero)
        {
            var fragment = Marshal.PtrToStructure<SpvTextFragment>(current);
            if (fragment.State.Action == SpvAction.Speak &&
                NativeVoice.ContainsZeroPause(fragment.TextStart, fragment.TextLength, settings)) return true;
            current = fragment.Next;
        }
        return false;
    }

    private static bool StartsDialogueDash(ReadOnlySpan<char> text) =>
        !text.IsEmpty && (text[0] is '\u2013' or '\u2014' ||
            text[0] == '-' && (text.Length == 1 || text[1] is ' ' or '\t'));

    private static bool IsTerminalMark(char value) => value is '.' or '?' or '!';

    private static bool IsLayoutOrMark(char value) =>
        IsTerminalMark(value) || value is '\t' or '\r' or '\n' or '\f' or '\u00a0';

    private static bool HasLeadingLayoutOrMark(string context)
    {
        var index = 0;
        while (index < context.Length && context[index] == ' ') index++;
        return index < context.Length && IsLayoutOrMark(context[index]);
    }

    private static string FollowingRawContext(SpvTextFragment fragment, ReadOnlySpan<char> remaining,
        bool normalizeParagraphs, char previousEnd, out bool reachesEnd)
    {
        const int limit = 192;
        var context = new System.Text.StringBuilder(limit);
        reachesEnd = false;

        bool Append(ReadOnlySpan<char> source)
        {
            var length = Math.Min(source.Length, limit - context.Length);
            if (length < source.Length && length > 0 && char.IsHighSurrogate(source[length - 1]) &&
                char.IsLowSurrogate(source[length])) length--;
            context.Append(source[..length]);
            return length == source.Length;
        }

        if (!Append(remaining)) return context.ToString();
        var joinAcrossXml = previousEnd != '\0';
        var previous = fragment;
        var next = fragment.Next;
        while (next != IntPtr.Zero)
        {
            var following = Marshal.PtrToStructure<SpvTextFragment>(next);
            next = following.Next;
            if (following.State.Action == SpvAction.Bookmark ||
                following.State.Action == SpvAction.Silence && following.State.SilenceMilliseconds == 0) continue;
            if (following.State.Action is SpvAction.Section or SpvAction.Silence)
            {
                reachesEnd = true;
                return context.ToString();
            }
            if (following.State.Action != SpvAction.Speak || following.State.LanguageId != fragment.State.LanguageId)
                return context.ToString();
            if (following.TextStart == IntPtr.Zero || following.TextLength == 0) continue;

            var count = (int)Math.Min(following.TextLength, (uint)(limit - context.Length + 1));
            var raw = Marshal.PtrToStringUni(following.TextStart, count)!;
            if (normalizeParagraphs) raw = NormalizeParagraphs(raw, false, out _);
            if (joinAcrossXml && raw.Length > 0 && char.IsLetterOrDigit(raw[0]) &&
                (IsTerminalMark(previousEnd) || char.IsLetterOrDigit(previousEnd)) &&
                following.TextSourceOffset > previous.TextSourceOffset + previous.TextLength && !Append(" "))
                return context.ToString();
            if (!Append(raw) || count < following.TextLength) return context.ToString();
            previous = following;
            if (raw.Length > 0) previousEnd = raw[^1];
        }
        reachesEnd = true;
        return context.ToString();
    }

    private static string FollowingWordContext(SpvTextFragment fragment, string text, int spokenEnd, bool withInflection,
        out bool reachesEnd)
    {
        reachesEnd = false;
        var afterLetter = char.IsLetter(text[spokenEnd - 1]);
        if (!afterLetter && !withInflection) return string.Empty;
        const int contextLimit = 192;
        const string boundaries = ".!?…,:;";
        var context = string.Empty;
        var next = fragment.Next;
        while (next != IntPtr.Zero)
        {
            var following = Marshal.PtrToStructure<SpvTextFragment>(next);
            if (following.State.Action == SpvAction.Bookmark ||
                following.State.Action == SpvAction.Silence && following.State.SilenceMilliseconds == 0)
            {
                next = following.Next;
                continue;
            }
            if (following.State.Action is SpvAction.Section or SpvAction.Silence)
            {
                reachesEnd = true;
                return context;
            }
            if (following.State.Action != SpvAction.Speak || following.State.LanguageId != fragment.State.LanguageId ||
                following.TextStart == IntPtr.Zero || following.TextLength == 0) break;

            var available = contextLimit - context.Length - (context.Length > 0 ? 1 : 0);
            if (available < 1) break;
            var length = (int)Math.Min(following.TextLength, (uint)available);
            var raw = Marshal.PtrToStringUni(following.TextStart, length) ?? string.Empty;
            if (raw.Length == 0 || raw.Contains('\f') || raw.Contains('\r') || raw.Contains('\n') || raw.Contains('\\'))
                break;
            var words = raw.TrimStart(' ', '\t');
            if (words.Length == 0)
            {
                next = following.Next;
                continue;
            }
            if (withInflection && boundaries.Contains(words[0]))
                return context.Length == 0 ? words : context + " " + words;
            if (context.Length == 0 && !afterLetter) break;
            if (context.Length == 0 && spokenEnd >= text.Length && !char.IsWhiteSpace(raw[0]) &&
                (following.TextSourceOffset <= fragment.TextSourceOffset + fragment.TextLength ||
                 !char.IsLetter(text[^1]) || !char.IsLetter(raw[0]))) break;
            if (length < following.TextLength)
            {
                var separator = words.LastIndexOf(' ');
                if (separator <= 0) break;
                words = words[..separator];
                return context.Length == 0 ? words : context.TrimEnd(' ', '\t') + " " + words;
            }
            context = context.Length == 0 ? words : context.TrimEnd(' ', '\t') + " " + words;
            if (!withInflection || words.IndexOfAny(['.', '!', '?', '…', ',', ':', ';']) >= 0) break;
            next = following.Next;
        }
        reachesEnd = next == IntPtr.Zero;
        return context;
    }

    private static string NormalizeParagraphs(string text, bool trackSource, out List<int>? sourcePositions)
    {
        sourcePositions = null;
        if (trackSource)
        {
            var breaks = ParagraphBreak.Matches(text);
            if (breaks.Count > 0)
            {
                sourcePositions = new List<int>(text.Length);
                var previous = 0;
                foreach (Match match in breaks)
                {
                    sourcePositions.AddRange(Enumerable.Range(previous, match.Index - previous));
                    sourcePositions.Add(match.Index);
                    previous = match.Index + match.Length;
                }
                sourcePositions.AddRange(Enumerable.Range(previous, text.Length - previous));
            }
        }
        return ParagraphBreak.Replace(text, "\f");
    }

    private const int StandardNativeText = 4096;
    private const int MaxNativeText = 8192;

    private static IEnumerable<(string Text, int SourceStart, bool ContinuesSpeech)> SplitText(
        string text, bool preserveSpaces, bool spellOut, bool countRepetitions, bool useLegacyQueue = false)
    {
        if (spellOut)
        {
            const int spellChunkLength = 350;
            for (var startIndex = 0; startIndex < text.Length;)
            {
                var endIndex = Math.Min(startIndex + spellChunkLength, text.Length);
                endIndex = KeepCharacterTogether(text, startIndex, endIndex);
                yield return (text[startIndex..endIndex], startIndex, endIndex < text.Length);
                startIndex = endIndex;
            }
            yield break;
        }
        var extendTaggedRepetitions = countRepetitions && !preserveSpaces;
        if (useLegacyQueue && text.Length <= MaxNativeText)
        {
            if (text.Length != 0) yield return (text, 0, false);
            yield break;
        }
        preserveSpaces |= useLegacyQueue || CharacterReadingControl.IsMatch(text);
        var control = VoiceControl.Match(text);
        var hasControls = control.Success;
        var limit = hasControls || useLegacyQueue ? StandardNativeText : 350;
        var start = 0;
        while (text.Length - start > limit)
        {
            var end = start + limit;
            var split = end;
            var groupEnd = 0;
            while (split > start && !char.IsWhiteSpace(text[split - 1])) split--;
            var maximum = start + Math.Min(StandardNativeText, text.Length - start);
            for (var number = MultiwordNumber.Match(text, start, maximum - start);
                 number.Success && number.Index < split; number = number.NextMatch())
            {
                if (split < number.Index + number.Length)
                {
                    groupEnd = number.Index + number.Length;
                    split = number.Index;
                    while (split > start && !char.IsWhiteSpace(text[split - 1])) split--;
                    break;
                }
            }
            var taggedCut = 0;
            if (hasControls && extendTaggedRepetitions && maximum < text.Length)
            {
                var extended = start + Math.Min(MaxNativeText, text.Length - start);
                extended = KeepCharacterTogether(text, start, extended);
                taggedCut = NativeVoice.TaggedRepetitionCut(text[start..extended], maximum - start,
                    extended < text.Length);
                if (taggedCut > 0) maximum = extended;
            }
            if (taggedCut > 0)
                end = start + taggedCut;
            else if (split > start)
                end = split;
            else
            {
                end = Math.Max(end, groupEnd);
                while (end < maximum && !char.IsWhiteSpace(text[end])) end++;
                if (end == maximum && countRepetitions && !preserveSpaces && !control.Success && end < text.Length)
                {
                    var extended = start + Math.Min(MaxNativeText, text.Length - start);
                    extended = KeepCharacterTogether(text, start, extended);
                    // Keep the separator and look-ahead when the cut falls just after a counted run.
                    if (NativeVoice.CountedRepetitionEnd(text[start..extended]) >= end - start - 2)
                    {
                        maximum = extended;
                        while (end < maximum && !char.IsWhiteSpace(text[end])) end++;
                    }
                }
            }
            end = KeepCharacterTogether(text, start, end);
            while (control.Success && control.Index + control.Length <= end)
                control = control.NextMatch();
            if (control.Success && control.Index > start && control.Index < end)
                end = control.Index;
            if (!preserveSpaces)
            {
                // Keep layout with the preceding text, including both halves of CRLF.
                // The native renderer interprets tabs, line breaks and nonbreaking spaces.
                while (end < maximum && char.IsWhiteSpace(text[end])) end++;
                if (end < text.Length && text[end - 1] == '\r' && text[end] == '\n' && end - start > 1)
                    end--;
            }
            if (preserveSpaces && end < text.Length && char.IsWhiteSpace(text[end - 1]))
            {
                // Keep a space run together so repetition counting is consistent across chunks.
                var separator = end;
                while (separator > start && text[separator - 1] == ' ') separator--;
                if (separator > start) end = separator;
            }
            if (end < maximum && text[end] == '\f') end++;
            var chunkStart = start;
            if (!preserveSpaces)
                while (chunkStart < end && text[chunkStart] == ' ') chunkStart++;
            var chunk = text[chunkStart..end];
            if (!preserveSpaces) chunk = chunk.TrimEnd(' ');
            if (chunk.Length > 0) yield return (chunk, chunkStart, end < text.Length);
            start = end;
        }
        if (!preserveSpaces)
            while (start < text.Length && text[start] == ' ') start++;
        var tail = preserveSpaces ? text[start..] : text[start..].TrimEnd(' ');
        if (tail.Length > 0) yield return (tail, start, false);
    }

    private static int KeepCharacterTogether(string text, int start, int end)
    {
        if (end >= text.Length || end - start <= 1) return end;
        if (char.IsLowSurrogate(text[end]) && char.IsHighSurrogate(text[end - 1])) return end - 1;
        if (text[end] is '\u0301' or '\u0307' or '\u0328' &&
            "AaCcEeNnOoSsZz".Contains(text[end - 1])) return end - 1;
        return end;
    }

    internal static float MapSpeed(int sapiRate)
    {
        var rate = Math.Clamp(sapiRate, -10, 10);
        return MathF.Pow(2, rate / 7.6f);
    }

    internal static float MapPitchFactor(int sapiPitch)
    {
        return (float)Math.Pow(2.0, Math.Clamp(sapiPitch, -12, 12) / 12.0);
    }

}
