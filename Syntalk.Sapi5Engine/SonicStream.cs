using System.Runtime.InteropServices;

namespace Syntalk.Sapi5Engine;

internal sealed class SonicStream : IDisposable
{
    private const string Library = "SynTalkSonic.dll";
    private IntPtr _stream;

    internal SonicStream(float speed, float pitch)
    {
        _stream = sonicCreateStream(22050, 1);
        if (_stream == IntPtr.Zero) throw new OutOfMemoryException("Could not allocate a Sonic stream.");
        sonicSetSpeed(_stream, speed);
        sonicSetPitch(_stream, pitch);
    }

    internal void Write(short[] samples, int count)
    {
        if (sonicWriteShortToStream(_stream, samples, count) == 0)
            throw new OutOfMemoryException("Could not buffer Sonic input.");
    }

    internal int Read(short[] samples) => sonicReadShortFromStream(_stream, samples, samples.Length);

    internal bool ShiftVoicedRegion(IntPtr samples, int count) => sonicShiftVoicedRegion(_stream, samples, count) != 0;

    internal void Flush()
    {
        if (sonicFlushStream(_stream) == 0)
            throw new OutOfMemoryException("Could not flush Sonic output.");
    }

    public void Dispose()
    {
        if (_stream == IntPtr.Zero) return;
        sonicDestroyStream(_stream);
        _stream = IntPtr.Zero;
    }

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl)]
    [DefaultDllImportSearchPaths(DllImportSearchPath.AssemblyDirectory)]
    private static extern IntPtr sonicCreateStream(int sampleRate, int channels);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl)]
    private static extern void sonicDestroyStream(IntPtr stream);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl)]
    private static extern void sonicSetSpeed(IntPtr stream, float speed);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl)]
    private static extern void sonicSetPitch(IntPtr stream, float pitch);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl)]
    private static extern int sonicWriteShortToStream(IntPtr stream, [In] short[] samples, int count);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl)]
    private static extern int sonicReadShortFromStream(IntPtr stream, [Out] short[] samples, int count);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl)]
    private static extern int sonicFlushStream(IntPtr stream);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl)]
    private static extern int sonicShiftVoicedRegion(IntPtr stream, IntPtr samples, int count);
}
