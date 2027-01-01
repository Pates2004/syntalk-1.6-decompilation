using System.Runtime.InteropServices;

namespace Syntalk.Sapi5Engine;

internal static class Sapi5
{
    internal const int Ok = 0;
    internal const int False = 1;
    internal const int Pointer = unchecked((int)0x80004003);
    internal const int InvalidArgument = unchecked((int)0x80070057);
    internal const uint ActionAbort = 1;
    internal const uint ActionSkip = 2;
    internal const int SkipSentence = 1;
    internal static readonly Guid WaveFormatExId = new("C31ADBAE-527F-4FF5-A230-F62BB61FF70C");

    internal static void ThrowIfFailed(int hr, string operation)
    {
        if (hr < 0) throw new COMException($"{operation} (HRESULT 0x{hr:X8})", hr);
    }
}

[ComVisible(true)]
[Guid("A74D7C8E-4CC5-4F2F-A6EB-804DEE18500E")]
[InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
public interface ISpTtsEngine
{
    [PreserveSig]
    int Speak(uint speakFlags, ref Guid formatId, IntPtr waveFormat, IntPtr textFragmentList, ISpTtsEngineSite outputSite);

    [PreserveSig]
    int GetOutputFormat(IntPtr targetFormatId, IntPtr targetWaveFormat, out Guid outputFormatId, out IntPtr outputWaveFormat);
}

[ComVisible(true)]
[Guid("5B559F40-E952-11D2-BB91-00C04F8EE6C0")]
[InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
public interface ISpObjectWithToken
{
    [PreserveSig] int SetObjectToken(IntPtr token);
    [PreserveSig] int GetObjectToken(out IntPtr token);
}

[ComVisible(true)]
[Guid("9880499B-CCE9-11D2-B503-00C04F797396")]
[InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
public interface ISpTtsEngineSite
{
    [PreserveSig] int AddEvents(ref SpEvent events, uint count);
    [PreserveSig] int GetEventInterest(out ulong eventInterest);
    [PreserveSig] uint GetActions();
    [PreserveSig] int Write(IntPtr buffer, uint count, out uint written);
    [PreserveSig] int GetRate(out int rateAdjust);
    [PreserveSig] int GetVolume(out ushort volume);
    [PreserveSig] int GetSkipInfo(out int type, out int numberOfItems);
    [PreserveSig] int CompleteSkip(int numberSkipped);
}

[StructLayout(LayoutKind.Sequential)]
public struct SpEvent
{
    internal ushort EventId;
    internal ushort ParameterType;
    internal uint StreamNumber;
    internal ulong AudioOffset;
    internal UIntPtr WParam;
    internal IntPtr LParam;
}

internal enum SpvAction : int
{
    Speak = 0,
    Silence = 1,
    Pronounce = 2,
    Bookmark = 3,
    SpellOut = 4,
    Section = 5,
    ParseUnknownTag = 6,
}

[StructLayout(LayoutKind.Sequential)]
internal struct SpvPitch
{
    internal int MiddleAdjust;
    internal int RangeAdjust;
}

[StructLayout(LayoutKind.Sequential)]
internal struct SpvContext
{
    internal IntPtr Category;
    internal IntPtr Before;
    internal IntPtr After;
}

[StructLayout(LayoutKind.Sequential)]
internal struct SpvState
{
    internal SpvAction Action;
    internal ushort LanguageId;
    internal ushort Reserved;
    internal int EmphasisAdjust;
    internal int RateAdjust;
    internal uint Volume;
    internal SpvPitch PitchAdjust;
    internal uint SilenceMilliseconds;
    internal IntPtr PhoneIds;
    internal int PartOfSpeech;
    internal SpvContext Context;
}

[StructLayout(LayoutKind.Sequential)]
internal struct SpvTextFragment
{
    internal IntPtr Next;
    internal SpvState State;
    internal IntPtr TextStart;
    internal uint TextLength;
    internal uint TextSourceOffset;
}

[StructLayout(LayoutKind.Sequential, Pack = 2)]
internal struct WaveFormatEx
{
    internal ushort FormatTag;
    internal ushort Channels;
    internal uint SamplesPerSecond;
    internal uint AverageBytesPerSecond;
    internal ushort BlockAlign;
    internal ushort BitsPerSample;
    internal ushort ExtraSize;

    internal static WaveFormatEx Pcm22050Mono16 => new()
    {
        FormatTag = 1,
        Channels = 1,
        SamplesPerSecond = 22050,
        AverageBytesPerSecond = 44100,
        BlockAlign = 2,
        BitsPerSample = 16,
        ExtraSize = 0,
    };
}
