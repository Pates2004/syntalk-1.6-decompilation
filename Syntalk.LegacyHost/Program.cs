using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Runtime.Versioning;
using System.Text;

// This executable must stay x86. It is the only process that loads the original
// SAPI 4 binaries. The SAPI 5 facade calls it from either architecture.
internal static class Native
{
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    internal static extern IntPtr LoadLibraryW(string path);
    [DllImport("kernel32.dll", SetLastError = true)]
    internal static extern IntPtr GetProcAddress(IntPtr module, string name);
    [DllImport("ole32.dll")]
    internal static extern int CoInitializeEx(IntPtr reserved, uint coInit);
    [DllImport("ole32.dll")]
    internal static extern void CoUninitialize();
    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    internal static extern bool PeekMessage(out Message message, IntPtr window, uint min, uint max, uint remove);
    [DllImport("user32.dll")]
    internal static extern bool TranslateMessage(ref Message message);
    [DllImport("user32.dll")]
    internal static extern IntPtr DispatchMessage(ref Message message);
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    internal delegate int DllGetClassObjectDelegate(ref Guid rclsid, ref Guid riid, out IntPtr ppv);
}

[StructLayout(LayoutKind.Sequential)]
internal struct Message
{
    public IntPtr HWnd; public uint Msg; public UIntPtr WParam; public IntPtr LParam;
    public uint Time; public int X; public int Y;
}

[ComImport, Guid("00000001-0000-0000-C000-000000000046"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
internal interface IClassFactory
{
    [PreserveSig] int CreateInstance(IntPtr outer, ref Guid riid, out IntPtr ppv);
    [PreserveSig] int LockServer(bool lockServer);
}

[StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode, Pack = 4)]
internal struct LanguageW
{
    public ushort LanguageId;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 64)] public string Dialect;
}

[StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode, Pack = 4)]
internal struct TtsModeInfoW
{
    public Guid EngineId;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 262)] public string Manufacturer;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 262)] public string Product;
    public Guid ModeId;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 262)] public string ModeName;
    public LanguageW Language;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 262)] public string Speaker;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 262)] public string Style;
    public ushort Gender; public ushort Age; public uint Features; public uint Interfaces; public uint EngineFeatures;
}

[ComImport, Guid("6B837B20-4A47-101B-931A-00AA0047BA4F"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
internal interface ITtsEnumW
{
    [PreserveSig] int Next(uint count, out TtsModeInfoW mode, out uint fetched);
    [PreserveSig] int Skip(uint count); [PreserveSig] int Reset(); [PreserveSig] int Clone(out IntPtr clone);
    [PreserveSig] int Select(Guid modeId, out IntPtr central, IntPtr audioDestination);
}

[ComImport, Guid("1287A280-4A47-101B-931A-00AA0047BA4F"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
internal interface ITtsAttributesW
{
    [PreserveSig] int PitchGet(out ushort value); [PreserveSig] int PitchSet(ushort value);
    [PreserveSig] int RealTimeGet(out uint value); [PreserveSig] int RealTimeSet(uint value);
    [PreserveSig] int SpeedGet(out uint value); [PreserveSig] int SpeedSet(uint value);
    [PreserveSig] int VolumeGet(out uint value); [PreserveSig] int VolumeSet(uint value);
}

[StructLayout(LayoutKind.Sequential)] internal struct SData { public IntPtr Data; public uint Size; }

[ComImport, Guid("28016060-4A47-101B-931A-00AA0047BA4F"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
internal interface ITtsCentralW
{
    [PreserveSig] int Inject([MarshalAs(UnmanagedType.LPWStr)] string text); [PreserveSig] int ModeGet(IntPtr mode);
    [PreserveSig] int Phoneme(uint characterSet, uint flags, SData input, IntPtr output); [PreserveSig] int PosnGet(out ulong position);
    [PreserveSig] int TextData(uint characterSet, uint flags, SData text, IntPtr notify, Guid notifyId);
    [PreserveSig] int ToFileTime(ref ulong position, IntPtr fileTime); [PreserveSig] int AudioPause(); [PreserveSig] int AudioResume();
    [PreserveSig] int AudioReset(); [PreserveSig] int Register(IntPtr notify, Guid notifyId, out uint key); [PreserveSig] int UnRegister(uint key);
}

[ComImport, Guid("F546B340-C743-11CD-80E5-00AA003E4B50"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
internal interface IAudio
{
    [PreserveSig] int Flush(); [PreserveSig] int LevelGet(out uint level); [PreserveSig] int LevelSet(uint level);
    [PreserveSig] int PassNotify(IntPtr notify, Guid notifyId); [PreserveSig] int PosnGet(out ulong position);
    [PreserveSig] int Claim(); [PreserveSig] int UnClaim(); [PreserveSig] int Start(); [PreserveSig] int Stop();
    [PreserveSig] int TotalGet(out ulong total); [PreserveSig] int ToFileTime(out ulong position, IntPtr fileTime);
    [PreserveSig] int WaveFormatGet(out SData data); [PreserveSig] int WaveFormatSet(SData data);
}

[ComImport, Guid("FD7C2320-3D6D-11B9-C000-FED6CBA3B1A9"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
internal interface IAudioFile
{
    [PreserveSig] int Register(IntPtr notify); [PreserveSig] int Set([MarshalAs(UnmanagedType.LPWStr)] string file, uint id);
    [PreserveSig] int Add([MarshalAs(UnmanagedType.LPWStr)] string file, uint id); [PreserveSig] int Flush();
    [PreserveSig] int RealTimeSet(ushort time); [PreserveSig] int RealTimeGet(out ushort time);
}

[ComVisible(true), Guid("E4963D40-C743-11CD-80E5-00AA003E4B50"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
public interface ITtsBufferNotifySink
{
    [PreserveSig] int TextDataDone(ulong timeStamp, uint flags);
    [PreserveSig] int TextDataStarted(ulong timeStamp);
    [PreserveSig] int BookMark(ulong timeStamp, uint markNumber);
    [PreserveSig] int WordPosition(ulong timeStamp, uint byteOffset);
}

[ComVisible(true), ClassInterface(ClassInterfaceType.None)]
public sealed class TtsBufferNotifySink : ITtsBufferNotifySink
{
    internal ManualResetEventSlim Completed { get; } = new(false);
    public int TextDataDone(ulong timeStamp, uint flags) { Completed.Set(); return 0; }
    public int TextDataStarted(ulong timeStamp) => 0;
    public int BookMark(ulong timeStamp, uint markNumber) => 0;
    public int WordPosition(ulong timeStamp, uint byteOffset) => 0;
}

internal sealed record Options(string RuntimeDir, string Text, string Output, ushort Pitch, uint Speed, uint Volume, int TimeoutMs);

[SupportedOSPlatform("windows")]
internal static class Program
{
    private static readonly Guid ClassFactoryId = new("00000001-0000-0000-C000-000000000046");
    private static readonly Guid UnknownId = new("00000000-0000-0000-C000-000000000046");
    private static readonly Guid EngineClassId = new("B6273BF3-DE08-11D1-992D-1A19B9000000");
    private static readonly Guid EnumId = new("6B837B20-4A47-101B-931A-00AA0047BA4F");
    private static readonly Guid AttrId = new("1287A280-4A47-101B-931A-00AA0047BA4F");
    private static readonly Guid CentralId = new("28016060-4A47-101B-931A-00AA0047BA4F");
    private static readonly Guid AudioId = new("F546B340-C743-11CD-80E5-00AA003E4B50");
    private static readonly Guid AudioFileId = new("FD7C2320-3D6D-11B9-C000-FED6CBA3B1A9");
    private static readonly Guid AudioFileClassId = new("D4623720-E4B9-11CF-8D56-00A0C9034A7E");
    private static readonly Guid NotifySinkId = new("E4963D40-C743-11CD-80E5-00AA003E4B50");

    public static int Main(string[] args)
    {
        try { var o = Parse(args); Directory.CreateDirectory(Path.GetDirectoryName(Path.GetFullPath(o.Output))!); SynthesizeExclusively(o); return 0; }
        catch (Exception ex) { Console.Error.WriteLine(ex.Message); return 1; }
    }

    private static Options Parse(string[] args)
    {
        var runtime = Path.Combine(AppContext.BaseDirectory, "runtime"); string? text = null, textFile = null, output = null;
        ushort pitch = 160; uint speed = 80, volume = uint.MaxValue; var timeout = 60000;
        for (var i = 0; i < args.Length; i++)
        {
            string Next() => ++i < args.Length ? args[i] : throw new ArgumentException($"Brak wartości po {args[i - 1]}");
            switch (args[i].ToLowerInvariant())
            {
                case "--runtime-dir": runtime = Next(); break; case "--text": text = Next(); break; case "--text-file": textFile = Next(); break;
                case "--stdin": Console.InputEncoding = Encoding.UTF8; text = Console.In.ReadToEnd(); break;
                case "--output": output = Next(); break; case "--pitch": pitch = ushort.Parse(Next()); break;
                case "--speed": speed = uint.Parse(Next()); break; case "--volume": volume = uint.Parse(Next()); break;
                case "--timeout-ms": timeout = int.Parse(Next()); break;
                case "--help": throw new ArgumentException("legacy host: --text/--text-file, --output, --pitch 80..400, --speed 40..200");
                default: throw new ArgumentException($"Nieznana opcja: {args[i]}");
            }
        }
        if (text is null && textFile is not null) text = File.ReadAllText(textFile, Encoding.UTF8);
        if (string.IsNullOrWhiteSpace(text)) throw new ArgumentException("Brak tekstu (--text albo --text-file)");
        if (output is null) throw new ArgumentException("Brak pliku wyjściowego (--output)");
        return new Options(Path.GetFullPath(runtime), text, Path.GetFullPath(output), (ushort)Math.Clamp((int)pitch, 80, 400),
            (uint)Math.Clamp(speed, 40, 200), volume, Math.Max(timeout, 1000));
    }

    private static void SynthesizeExclusively(Options options)
    {
        // The NVDA host shares this lock because both hosts load the same original engine.
        using var mutex = new Mutex(false, @"Local\SynTalkNativeHost-v1");
        try
        {
            if (!mutex.WaitOne(TimeSpan.FromSeconds(4)))
                throw new TimeoutException("Inny proces SynTalk nadal używa silnika.");
        }
        catch (AbandonedMutexException)
        {
            // WaitOne grants ownership when the previous host was terminated.
        }

        try { Synthesize(options); }
        finally { mutex.ReleaseMutex(); }
    }

    private static void Synthesize(Options o)
    {
        if (IntPtr.Size != 4) throw new PlatformNotSupportedException("LegacyHost musi działać jako x86.");
        var enginePath = Path.Combine(o.RuntimeDir, "SynTalk.dll"); var speechPath = Path.Combine(o.RuntimeDir, "SPEECH.DLL");
        if (!File.Exists(enginePath) || !File.Exists(speechPath)) throw new FileNotFoundException("Brak SynTalk.dll lub SPEECH.DLL w runtime", o.RuntimeDir);
        Environment.CurrentDirectory = o.RuntimeDir;
        var hr = Native.CoInitializeEx(IntPtr.Zero, 0); if (hr < 0 && hr != unchecked((int)0x80010106)) Marshal.ThrowExceptionForHR(hr);
        try
        {
            var enumObject = CreateFromDll(enginePath, EngineClassId); var enumPtr = Query(enumObject, EnumId);
            var enumerator = (ITtsEnumW)Marshal.GetTypedObjectForIUnknown(enumPtr, typeof(ITtsEnumW));
            Check(enumerator.Next(1, out var mode, out var fetched), "ITTSEnumW.Next"); if (fetched != 1) throw new InvalidOperationException("SynTalk nie zwrócił trybu głosu.");
            var audioObject = CreateFromDll(speechPath, AudioFileClassId); var filePtr = Query(audioObject, AudioFileId);
            var audioFile = (IAudioFile)Marshal.GetTypedObjectForIUnknown(filePtr, typeof(IAudioFile));
            Check(audioFile.Set(o.Output, 1), "IAudioFile.Set");
            Check(audioFile.RealTimeSet(0x800), "IAudioFile.RealTimeSet");
            Marshal.Release(filePtr);
            var audioPtr = Query(audioObject, AudioId); var audio = (IAudio)Marshal.GetTypedObjectForIUnknown(audioPtr, typeof(IAudio));
            Check(audio.Claim(), "IAudio.Claim"); Check(audio.Start(), "IAudio.Start"); var centralPtr = IntPtr.Zero;
            try
            {
                Check(enumerator.Select(mode.ModeId, out centralPtr, audioObject), "ITTSEnumW.Select"); var attrPtr = Query(centralPtr, AttrId);
                var attrs = (ITtsAttributesW)Marshal.GetTypedObjectForIUnknown(attrPtr, typeof(ITtsAttributesW));
                Check(attrs.PitchSet(o.Pitch), "ITTSAttributesW.PitchSet"); Check(attrs.SpeedSet(o.Speed), "ITTSAttributesW.SpeedSet"); Check(attrs.VolumeSet(o.Volume), "ITTSAttributesW.VolumeSet"); Marshal.Release(attrPtr);
                var central = (ITtsCentralW)Marshal.GetTypedObjectForIUnknown(centralPtr, typeof(ITtsCentralW)); Check(central.AudioReset(), "ITTSCentralW.AudioReset");
                var textPtr = Marshal.StringToCoTaskMemUni(o.Text);
                var sink = new TtsBufferNotifySink();
                var notifyPtr = Marshal.GetComInterfaceForObject<TtsBufferNotifySink, ITtsBufferNotifySink>(sink);
                try
                {
                    var data = new SData { Data = textPtr, Size = checked((uint)(o.Text.Length + 1) * 2) };
                    Check(central.TextData(0, 0, data, notifyPtr, NotifySinkId), "ITTSCentralW.TextData");
                    WaitForCompletion(sink, o.TimeoutMs);
                }
                finally
                {
                    if (!sink.Completed.IsSet) central.AudioReset();
                    Marshal.Release(notifyPtr);
                    Marshal.FreeCoTaskMem(textPtr);
                    sink.Completed.Dispose();
                    GC.KeepAlive(sink);
                }
                Check(audio.Stop(), "IAudio.Stop"); Check(audio.UnClaim(), "IAudio.UnClaim"); Check(audioFile.Flush(), "IAudioFile.Flush");
            }
            finally { if (centralPtr != IntPtr.Zero) Marshal.Release(centralPtr); Marshal.Release(audioPtr); Marshal.Release(audioObject); }
            Marshal.Release(enumPtr); Marshal.Release(enumObject);
        }
        finally { if (hr >= 0) Native.CoUninitialize(); }
    }

    private static void WaitForCompletion(TtsBufferNotifySink sink, int timeoutMs)
    {
        var deadline = Environment.TickCount64 + timeoutMs;
        while (Environment.TickCount64 < deadline)
        {
            while (Native.PeekMessage(out var message, IntPtr.Zero, 0, 0, 1)) { Native.TranslateMessage(ref message); Native.DispatchMessage(ref message); }
            if (sink.Completed.Wait(10)) return;
        }
        throw new TimeoutException("SynTalk nie zakończył generowania dźwięku w limicie czasu.");
    }

    private static IntPtr CreateFromDll(string path, Guid classId)
    {
        var module = Native.LoadLibraryW(path); if (module == IntPtr.Zero) throw new Win32Exception(Marshal.GetLastWin32Error(), path);
        var proc = Native.GetProcAddress(module, "DllGetClassObject"); if (proc == IntPtr.Zero) throw new Win32Exception(Marshal.GetLastWin32Error(), "DllGetClassObject");
        var getFactory = Marshal.GetDelegateForFunctionPointer<Native.DllGetClassObjectDelegate>(proc); var iid = ClassFactoryId; Check(getFactory(ref classId, ref iid, out var factoryPtr), "DllGetClassObject");
        var factory = (IClassFactory)Marshal.GetObjectForIUnknown(factoryPtr); var unknown = UnknownId; Check(factory.CreateInstance(IntPtr.Zero, ref unknown, out var objectPtr), "IClassFactory.CreateInstance"); Marshal.Release(factoryPtr); return objectPtr;
    }

    private static IntPtr Query(IntPtr unknown, Guid iid) { Check(Marshal.QueryInterface(unknown, in iid, out var ptr), $"QI {iid}"); return ptr; }
    private static void Check(int hr, string operation)
    {
        if (hr < 0) throw new COMException($"{operation} failed (0x{hr:X8}).", hr);
    }
}
