using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;

namespace Syntalk.Sapi5Engine;

internal static class NativeVoice
{
    private const string Library = "SynTalkNative.dll";
    private const uint SpellCharacters = 65536;
    private const uint LegacyAudioQueue = 1u << 22;
    private const uint AbsoluteWordOffsets = 1u << 25;
    private static readonly Lazy<VoiceHandle> Voice = new(Open);
    internal static string InstallationDirectory { get; } =
        Path.GetFullPath(Path.Combine(Path.GetDirectoryName(typeof(NativeVoice).Assembly.Location)!, ".."));

    [StructLayout(LayoutKind.Sequential)]
    internal struct SpeechState
    {
        private readonly uint _pitch;
        private readonly uint _gain = 65536;
        private readonly uint _fluent;
        private readonly uint _colloquial;
        private readonly uint _readCharacters;
        private uint _abbreviationContext;

        public SpeechState() { }

        internal bool ReadsCharacters => _readCharacters != 0;
        internal bool HasPendingPunctuation => _abbreviationContext is >= 3 and <= 6;
        internal void StartPhrase() => _abbreviationContext = 0;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct CadenceState
    {
        private long _onset;
        private ulong _remaining;
        private uint _length;
        private uint _accent;
        private int _cents;
        private int _accentCents;
        private uint _mark;
    }

    internal sealed class QueueState : SafeHandleZeroOrMinusOneIsInvalid
    {
        internal QueueState() : base(ownsHandle: true)
        {
            SetHandle(SynTalkCreateQueue());
            if (IsInvalid) throw new OutOfMemoryException();
        }

        protected override bool ReleaseHandle()
        {
            SynTalkCloseQueue(handle);
            return true;
        }

        internal void Reset() => SynTalkResetQueue(this);
    }

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int AudioSink(IntPtr samples, uint count, IntPtr context);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int BookmarkSink(uint id, IntPtr context);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int WordSink(uint start, uint length, IntPtr context);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int DialogSink(IntPtr context);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int SentenceSink(uint start, uint end, int terminated, in SpeechState initial, IntPtr context);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int UnitSink(uint id, uint samples, int stressed, IntPtr context);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int PitchTransform(IntPtr samples, uint count, IntPtr context);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Unicode, ExactSpelling = true)]
    private static extern int SynTalkOpen(string directory, out VoiceHandle handle);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern void SynTalkClose(IntPtr handle);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Unicode, ExactSpelling = true)]
    private static extern uint SynTalkCountedRepetitionEnd(string text, uint length);

    internal static int CountedRepetitionEnd(string text) => (int)SynTalkCountedRepetitionEnd(text, (uint)text.Length);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Unicode, ExactSpelling = true)]
    private static extern int SynTalkContainsZeroPause(IntPtr text, uint length, int linkedAudio, int settingsDialog);

    internal static bool ContainsZeroPause(IntPtr text, uint length, SpeechSettings settings) =>
        SynTalkContainsZeroPause(text, length, settings.PlayLinkedAudio ? 1 : 0,
            settings.AllowSettingsCommand ? 1 : 0) != 0;

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Unicode, ExactSpelling = true)]
    private static extern uint SynTalkTaggedRepetitionCut(string text, uint length, uint cut, int hasMoreText);

    internal static int TaggedRepetitionCut(string text, int cut, bool hasMoreText) =>
        (int)SynTalkTaggedRepetitionCut(text, (uint)text.Length, (uint)cut, hasMoreText ? 1 : 0);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Unicode, ExactSpelling = true)]
    private static extern int SynTalkScanSentenceStatesV2(VoiceHandle handle, string text, uint length, uint flags,
        int linkedAudio, int settingsDialog, SentenceSink receive, IntPtr context, ref SpeechState state);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern IntPtr SynTalkCreateQueue();

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern void SynTalkCloseQueue(IntPtr queue);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern void SynTalkResetQueue(QueueState queue);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Unicode, ExactSpelling = true)]
    private static extern int SynTalkRenderWithLookaheadV7(VoiceHandle handle, string text, uint length, uint spokenLength,
        AudioSink sink, BookmarkSink bookmark, IntPtr context, uint wordPause, uint sentencePause, uint paragraphPause,
        uint inflection, uint flags, ref uint questionLead, WordSink? wordBoundary, WordSink? linkedAudio,
        DialogSink? settingsDialog, UnitSink? unitBoundary, ref SpeechState state, ref CadenceState cadence,
        PitchTransform? pitch, float independentPitchFactor, QueueState legacyQueue);

    private sealed class VoiceHandle : SafeHandleZeroOrMinusOneIsInvalid
    {
        public VoiceHandle() : base(ownsHandle: true) { }

        protected override bool ReleaseHandle()
        {
            SynTalkClose(handle);
            return true;
        }
    }

    private static VoiceHandle Open()
    {
        var dataDirectory = Path.Combine(InstallationDirectory, "Common", "runtime");
        var status = SynTalkOpen(dataDirectory, out var handle);
        if (status == 0) return handle;
        handle.Dispose();
        throw new InvalidDataException($"SynTalk could not open the voice files in {dataDirectory} (status {status}).");
    }

    internal static bool ScanSentences(string text, SpeechSettings settings, Func<bool> isCancelled,
        Action<int, int, bool, SpeechState> record, ref SpeechState state)
    {
        Exception? callbackError = null;
        int Receive(uint start, uint end, int terminated, in SpeechState initial, IntPtr context)
        {
            try
            {
                if (isCancelled()) return 0;
                record(checked((int)start), checked((int)end), terminated != 0, initial);
                return 1;
            }
            catch (Exception error)
            {
                callbackError = error;
                return 0;
            }
        }

        var status = SynTalkScanSentenceStatesV2(Voice.Value, text, checked((uint)text.Length), settings.NativeFlags,
            settings.PlayLinkedAudio ? 1 : 0, settings.AllowSettingsCommand ? 1 : 0, Receive, IntPtr.Zero, ref state);
        if (callbackError is not null) throw new InvalidOperationException("SynTalk sentence analysis failed.", callbackError);
        if (status == 3 || isCancelled()) return false;
        if (status != 0) throw new InvalidOperationException($"SynTalk sentence analysis failed (status {status}).");
        return true;
    }

    internal static byte[]? Render(string text, SpeechSettings settings, bool continuesSpeech, bool spellOut,
        Func<bool> isCancelled, Action<uint, long> recordBookmark, ref uint questionLead,
        Action<uint, uint, long>? recordWord, Action? requestSettings, Action<uint, long, uint, bool>? recordUnit,
        ref SpeechState state, string lookahead, ref CadenceState cadence, float pitchFactor,
        bool useLegacyQueue, QueueState legacyQueue, bool absoluteWords)
    {
        using var pcm = new MemoryStream();
        using var voicedPitch = pitchFactor != 1f ? new SonicStream(1f, pitchFactor) : null;
        var buffer = new byte[2048];
        Exception? callbackError = null;
        var audioBytesRemaining = LinkedAudio.MaximumAudioBytes;
        int Receive(IntPtr samples, uint count, IntPtr context)
        {
            try
            {
                if (isCancelled()) return 0;
                var bytes = checked((int)count * sizeof(short));
                Marshal.Copy(samples, buffer, 0, bytes);
                pcm.Write(buffer, 0, bytes);
                return 1;
            }
            catch (Exception error)
            {
                callbackError = error;
                return 0;
            }
        }

        int Bookmark(uint id, IntPtr context)
        {
            try
            {
                if (isCancelled()) return 0;
                recordBookmark(id, pcm.Length / sizeof(short));
                return 1;
            }
            catch (Exception error)
            {
                callbackError = error;
                return 0;
            }
        }

        int WordBoundary(uint start, uint length, IntPtr context)
        {
            try
            {
                if (isCancelled()) return 0;
                recordWord?.Invoke(start, length, pcm.Length / sizeof(short));
                return 1;
            }
            catch (Exception error)
            {
                callbackError = error;
                return 0;
            }
        }

        int PlayRecording(uint start, uint length, IntPtr context)
        {
            try
            {
                if (isCancelled()) return 0;
                if (audioBytesRemaining > 0)
                {
                    var name = text.AsSpan(checked((int)start), checked((int)length));
                    var startOffset = pcm.Length;
                    audioBytesRemaining -= LinkedAudio.AppendRecording(InstallationDirectory, name, pcm, audioBytesRemaining);
                    if (voicedPitch is not null && pcm.Length > startOffset)
                    {
                        var pinned = GCHandle.Alloc(pcm.GetBuffer(), GCHandleType.Pinned);
                        try
                        {
                            var address = IntPtr.Add(pinned.AddrOfPinnedObject(), checked((int)startOffset));
                            if (!voicedPitch.ShiftVoicedRegion(address, checked((int)(pcm.Length - startOffset) / sizeof(short))))
                                throw new InvalidOperationException("SynTalk could not change the recorded pitch.");
                        }
                        finally { pinned.Free(); }
                    }
                }
                return isCancelled() ? 0 : 1;
            }
            catch (Exception error)
            {
                callbackError = error;
                return 0;
            }
        }

        int ShiftPitch(IntPtr samples, uint count, IntPtr context)
        {
            try { return !isCancelled() && voicedPitch!.ShiftVoicedRegion(samples, checked((int)count)) ? 1 : 0; }
            catch (Exception error) { callbackError = error; return 0; }
        }

        int RequestSettings(IntPtr context)
        {
            try
            {
                if (isCancelled()) return 0;
                requestSettings!.Invoke();
                return 1;
            }
            catch (Exception error)
            {
                callbackError = error;
                return 0;
            }
        }

        int UnitBoundary(uint id, uint samples, int stressed, IntPtr context)
        {
            try
            {
                if (isCancelled()) return 0;
                recordUnit!.Invoke(id, pcm.Length / sizeof(short), samples, stressed != 0);
                return 1;
            }
            catch (Exception error)
            {
                callbackError = error;
                return 0;
            }
        }

        var flags = settings.NativeFlags | (continuesSpeech ? SpeechSettings.ContinuesSpeech : 0u) |
            (spellOut ? SpellCharacters : 0u) | (useLegacyQueue ? LegacyAudioQueue : 0u) |
            (absoluteWords ? AbsoluteWordOffsets : 0u);
        var spokenLength = text.Length;
        var combined = text + lookahead;
        var status = SynTalkRenderWithLookaheadV7(Voice.Value, combined, checked((uint)combined.Length), (uint)spokenLength,
            Receive, Bookmark, IntPtr.Zero, settings.WordPause, settings.SentencePause, settings.ParagraphPause,
            settings.Inflection, flags, ref questionLead, recordWord is null ? null : WordBoundary,
            settings.PlayLinkedAudio ? PlayRecording : null, requestSettings is null ? null : RequestSettings,
            recordUnit is null ? null : UnitBoundary, ref state, ref cadence, voicedPitch is null ? null : ShiftPitch,
            pitchFactor, legacyQueue);
        if (callbackError is not null) throw new InvalidOperationException("SynTalk audio output failed.", callbackError);
        if (status == 3 || isCancelled()) return null;
        if (status != 0) throw new InvalidOperationException($"SynTalk synthesis failed (status {status}).");
        return pcm.ToArray();
    }
}
