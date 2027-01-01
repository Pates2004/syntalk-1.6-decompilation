using System.Buffers.Binary;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;

namespace Syntalk.Sapi5Engine;

internal static class LinkedAudio
{
    internal const int MaximumAudioBytes = 4 * 1024 * 1024;
    private const int MaximumContainerBytes = MaximumAudioBytes + 65536;
    private const uint ReadAttributes = 0x80;
    private const uint ReadData = 0x80000000;
    private const uint OpenExisting = 3;
    private const uint OpenDirectory = 0x02000000;
    private const uint OpenReparsePoint = 0x00200000;

    internal static int AppendRecording(string installationDirectory, ReadOnlySpan<char> name, Stream output, int limit)
    {
        if (name.IsEmpty || name.Length > 240 || !name.SequenceEqual(name.Trim()) || name[^1] == '.' ||
            name.ContainsAny("/\\:") || name.ContainsAny(Path.GetInvalidFileNameChars())) return 0;
        var fileName = name.Contains('.') ? name.ToString() : string.Concat(name, ".wav");
        if (GetDriveTypeW(Path.GetPathRoot(installationDirectory)!) is not (2 or 3 or 6)) return 0;

        byte[]? pcm;
        try
        {
            var settingsPath = Path.Combine(installationDirectory, "Settings");
            var audioPath = Path.Combine(settingsPath, "Audio");
            using var settingsDirectory = Open(settingsPath, ReadAttributes, OpenDirectory);
            if (!HasExpectedAttributes(settingsDirectory, directory: true)) return 0;
            using var audioDirectory = Open(audioPath, ReadAttributes, OpenDirectory);
            if (!HasExpectedAttributes(audioDirectory, directory: true)) return 0;
            using var file = Open(Path.Combine(audioPath, fileName), ReadData, 0);
            if (!HasExpectedAttributes(file, directory: false)) return 0;
            using var recording = new FileStream(file, FileAccess.Read);
            pcm = ReadPcm(recording, limit);
        }
        catch (IOException) { return 0; }
        catch (UnauthorizedAccessException) { return 0; }
        if (pcm is null) return 0;
        output.Write(pcm);
        return pcm.Length;
    }

    private static byte[]? ReadPcm(FileStream recording, int limit)
    {
        if (recording.Length < 12 || recording.Length > MaximumContainerBytes) return null;
        Span<byte> header = stackalloc byte[12];
        recording.ReadExactly(header);
        if (header[..4].SequenceEqual(".snd"u8)) return ReadAu(recording, limit);
        if (!header[..4].SequenceEqual("RIFF"u8)) return null;
        var type = header[8..];
        var wave = type.SequenceEqual("WAVE"u8);
        var alof = type.SequenceEqual("ALOF"u8);
        if (!wave && !alof && !type.SequenceEqual("SWAV"u8) &&
            !type.SequenceEqual("SALS"u8) && !type.SequenceEqual("SALU"u8)) return null;
        var end = alof && header[4..8].SequenceEqual("    "u8) ? recording.Length :
            8L + BinaryPrimitives.ReadUInt32LittleEndian(header[4..]);
        if (end < 12 || end > recording.Length) return null;
        // Historical containers need not align chunks. Standard WAV files may include padding.
        return ReadRiffData(recording, end, limit, wordAligned: wave) ??
            ReadRiffData(recording, end, limit, wordAligned: !wave);
    }

    private static byte[]? ReadRiffData(FileStream recording, long end, int limit, bool wordAligned)
    {
        recording.Position = 12;
        var frameSize = 0;
        var bits = 0;
        long pcmOffset = 0;
        uint pcmSize = 0;
        Span<byte> chunk = stackalloc byte[8];
        Span<byte> format = stackalloc byte[16];
        while (end - recording.Position >= chunk.Length)
        {
            recording.ReadExactly(chunk);
            var size = BinaryPrimitives.ReadUInt32LittleEndian(chunk[4..]);
            var offset = recording.Position;
            var next = offset + size + (wordAligned ? size & 1 : 0);
            if (next > end) return null;
            if (chunk[..4].SequenceEqual("fmt "u8) && frameSize == 0)
            {
                if (size < format.Length) return null;
                recording.ReadExactly(format);
                var channels = BinaryPrimitives.ReadUInt16LittleEndian(format[2..]);
                var rate = BinaryPrimitives.ReadUInt32LittleEndian(format[4..]);
                bits = BinaryPrimitives.ReadUInt16LittleEndian(format[14..]);
                if (BinaryPrimitives.ReadUInt16LittleEndian(format) != 1 || channels == 0 || rate == 0 ||
                    bits is not (8 or 16)) return null;
                frameSize = channels * (bits / 8);
                if (BinaryPrimitives.ReadUInt16LittleEndian(format[12..]) != frameSize) return null;
            }
            else if (chunk[..4].SequenceEqual("data"u8) && pcmOffset == 0)
            {
                pcmOffset = offset;
                pcmSize = size;
            }
            if (frameSize != 0 && pcmOffset != 0) break;
            recording.Position = next;
        }

        if (frameSize == 0 || pcmSize == 0 || pcmSize > limit / (bits == 8 ? 2 : 1) ||
            pcmSize % frameSize != 0) return null;
        recording.Position = pcmOffset;
        var pcm = new byte[pcmSize];
        recording.ReadExactly(pcm);
        return bits == 8 ? ExpandSamples(pcm, muLaw: false) : pcm;
    }

    private static byte[]? ReadAu(FileStream recording, int limit)
    {
        if (recording.Length < 28) return null;
        recording.Position = 0;
        Span<byte> header = stackalloc byte[24];
        recording.ReadExactly(header);
        var offset = BinaryPrimitives.ReadUInt32BigEndian(header[4..]);
        var size = BinaryPrimitives.ReadUInt32BigEndian(header[8..]);
        var encoding = BinaryPrimitives.ReadUInt32BigEndian(header[12..]);
        var channels = BinaryPrimitives.ReadUInt32BigEndian(header[20..]);
        if (encoding != 1 || channels != 1 || offset < header.Length || offset > recording.Length ||
            size == 0 || size > limit / 2 || size > recording.Length - offset) return null;
        recording.Position = offset;
        var input = new byte[size];
        recording.ReadExactly(input);
        return ExpandSamples(input, muLaw: true);
    }

    private static byte[] ExpandSamples(byte[] input, bool muLaw)
    {
        var pcm = new byte[2 * input.Length];
        for (var index = 0; index < input.Length; index++)
        {
            var sample = muLaw ? DecodeMuLaw(input[index]) : (short)((input[index] - 128) << 8);
            BinaryPrimitives.WriteInt16LittleEndian(pcm.AsSpan(2 * index, 2), sample);
        }
        return pcm;
    }

    private static short DecodeMuLaw(byte code)
    {
        var inverted = code ^ 255;
        var exponent = (inverted >> 4) & 7;
        var magnitude = (((inverted & 15) * 8 + 132) << exponent) - 132;
        return (short)((inverted & 128) != 0 ? -magnitude : magnitude);
    }

    private static SafeFileHandle Open(string path, uint access, uint flags) =>
        CreateFileW(path, access, FileShare.Read | FileShare.Write, IntPtr.Zero, OpenExisting,
            flags | OpenReparsePoint, IntPtr.Zero);

    private static bool HasExpectedAttributes(SafeFileHandle file, bool directory)
    {
        if (file.IsInvalid || GetFileType(file) != 1 || !GetFileInformationByHandle(file, out var information)) return false;
        return information.Attributes.HasFlag(FileAttributes.Directory) == directory &&
            (information.Attributes & (FileAttributes.ReparsePoint | FileAttributes.Offline)) == 0 &&
            (directory || information.LinkCount == 1);
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct FileInformation
    {
        internal FileAttributes Attributes;
        internal System.Runtime.InteropServices.ComTypes.FILETIME Created;
        internal System.Runtime.InteropServices.ComTypes.FILETIME Accessed;
        internal System.Runtime.InteropServices.ComTypes.FILETIME Written;
        internal uint VolumeSerialNumber;
        internal uint SizeHigh;
        internal uint SizeLow;
        internal uint LinkCount;
        internal uint IndexHigh;
        internal uint IndexLow;
    }

    [DllImport("kernel32.dll", ExactSpelling = true, CharSet = CharSet.Unicode)]
    private static extern uint GetDriveTypeW(string root);

    [DllImport("kernel32.dll", ExactSpelling = true, CharSet = CharSet.Unicode)]
    private static extern SafeFileHandle CreateFileW(string path, uint access, FileShare share, IntPtr security,
        uint creation, uint flags, IntPtr template);

    [DllImport("kernel32.dll", ExactSpelling = true)]
    private static extern uint GetFileType(SafeFileHandle handle);

    [DllImport("kernel32.dll", ExactSpelling = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool GetFileInformationByHandle(SafeFileHandle handle, out FileInformation information);
}
