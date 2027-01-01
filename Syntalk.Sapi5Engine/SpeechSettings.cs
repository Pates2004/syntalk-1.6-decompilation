using System.Text.Json;
using System.Text.Json.Serialization;

namespace Syntalk.Sapi5Engine;

internal enum DateReading { Calendar, System, Written }
internal enum TimeReading { TwentyFourHour, TwelveHour, ColloquialTwentyFourHour, ColloquialTwelveHour, Written }
internal enum RepetitionReading { Count, Individual, Ordinary }

internal sealed record SpeechSettings
{
    private const int MaximumFileSize = 4096;
    internal const float BoostFactor = 1.7f;
    internal const uint ContinuesSpeech = 1024;
    internal const int MaximumPitchOffset = 16;
    private static readonly JsonSerializerOptions JsonOptions = new()
    {
        Converters = { new JsonStringEnumConverter(allowIntegerValues: false) },
        WriteIndented = true,
    };

    public bool RateBoost { get; init; }
    public int RateOffset { get; init; }
    public int PitchOffset { get; init; }
    public uint Volume { get; init; } = 100;
    public uint Inflection { get; init; }
    public uint WordPause { get; init; }
    public uint SentencePause { get; init; }
    public uint ParagraphPause { get; init; }
    public bool ReadDigits { get; init; }
    // Older settings files store only CountRepetitions.
    public bool CountRepetitions { get; init; } = true;
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public RepetitionReading? Repetitions { get; init; }
    public bool ClassicRinging { get; init; } = true;
    public DateReading Dates { get; init; }
    public TimeReading Times { get; init; }
    public bool SeparateWords { get; init; }
    public bool ReadPunctuation { get; init; }
    public bool SpeakSpaces { get; init; }
    public bool FullNasalVowels { get; init; }
    public bool SpellAbbreviations { get; init; } = true;
    public bool RecognizeAddresses { get; init; } = true;
    public bool ReadEmoticons { get; init; } = true;
    public bool UseExternalDictionary { get; init; } = true;
    public bool ContextualAbbreviations { get; init; } = true;
    public bool PlayLinkedAudio { get; init; }
    public bool AllowSettingsCommand { get; init; }

    internal RepetitionReading RepetitionMode => Repetitions ??
        (CountRepetitions ? RepetitionReading.Count : RepetitionReading.Individual);
    internal bool DetectCountedRepetitions => RepetitionMode == RepetitionReading.Count && !ReadDigits;

    internal uint NativeFlags
    {
        get
        {
            uint flags = Times switch
            {
                TimeReading.TwelveHour => 8,
                TimeReading.ColloquialTwentyFourHour => 4,
                TimeReading.ColloquialTwelveHour => 12,
                TimeReading.Written => 64,
                _ => 0,
            };
            flags |= Dates switch { DateReading.Written => 32u, DateReading.System => 2048u, _ => 0u };
            if (ReadDigits) flags |= 1;
            flags |= RepetitionMode switch
            {
                RepetitionReading.Individual => 2u,
                RepetitionReading.Ordinary => 1u << 23,
                _ => 0u,
            };
            flags |= ClassicRinging ? 1u << 19 : 1u << 20;
            if (SeparateWords) flags |= 16;
            if (ReadPunctuation) flags |= 128;
            if (SpeakSpaces) flags |= 256;
            if (FullNasalVowels) flags |= 4096;
            if (!SpellAbbreviations) flags |= 8192;
            if (!RecognizeAddresses) flags |= 16384;
            if (!ReadEmoticons) flags |= 32768;
            if (!UseExternalDictionary) flags |= 131072;
            if (!ContextualAbbreviations) flags |= 262144;
            return flags;
        }
    }

    internal static string FilePath(string installationDirectory) =>
        Path.Combine(installationDirectory, "Settings", "speech.json");

    internal static SpeechSettings Read(string installationDirectory)
    {
        try
        {
            using var file = new FileStream(FilePath(installationDirectory), FileMode.Open, FileAccess.Read,
                FileShare.Read | FileShare.Delete);
            if (file.Length > MaximumFileSize) throw new InvalidDataException("SynTalk settings are too large.");
            var bytes = new byte[checked((int)file.Length)];
            file.ReadExactly(bytes);
            var settings = JsonSerializer.Deserialize<SpeechSettings>(bytes, JsonOptions);
            if (settings is null || settings.Inflection > 100 || settings.WordPause > 1000 ||
                settings.SentencePause > 1000 || settings.ParagraphPause > 1000 || settings.Volume > 100 ||
                settings.RateOffset is < -10 or > 10 || settings.PitchOffset is < -12 or > MaximumPitchOffset)
                throw new InvalidDataException("Invalid SynTalk settings.");
            return settings;
        }
        catch (FileNotFoundException) { return new(); }
        catch (DirectoryNotFoundException) { return new(); }
    }

    internal static void Save(string installationDirectory, SpeechSettings settings)
    {
        var target = FilePath(installationDirectory);
        var directory = Path.GetDirectoryName(target)!;
        var temp = Path.Combine(directory, $"{Guid.NewGuid():N}.tmp");
        using (var stream = new FileStream(temp, FileMode.CreateNew, FileAccess.Write, FileShare.None))
        {
            try
            {
                JsonSerializer.Serialize(stream, settings, JsonOptions);
                stream.Flush(flushToDisk: true);
            }
            catch
            {
                stream.Dispose();
                TryDelete(temp);
                throw;
            }
        }
        try
        {
            File.Move(temp, target, overwrite: true);
        }
        finally
        {
            TryDelete(temp);
        }
    }

    private static void TryDelete(string file)
    {
        try { File.Delete(file); }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
    }
}
