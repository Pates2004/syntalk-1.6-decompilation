using System.Runtime.InteropServices;
using System.Text.Json;
using Syntalk.Sapi5Engine;

namespace Syntalk.ControlPanel;

internal sealed class SettingsForm : Form
{
    private readonly string _installationDirectory;
    private readonly NumericUpDown _rate = Number("Tempo", -10, 10, 1);
    private readonly NumericUpDown _pitch = Number("Wysokość (półtony)", -12, SpeechSettings.MaximumPitchOffset, 1);
    private readonly NumericUpDown _volume = Number("Głośność (%)", 0, 100, 1);
    private readonly NumericUpDown _inflection = Number("Intonacja (%)", 0, 100, 1);
    private readonly NumericUpDown _wordPause = Number("Przerwa między słowami (ms)", 0, 1000, 10);
    private readonly NumericUpDown _sentencePause = Number("Przerwa między zdaniami (ms)", 0, 1000, 10);
    private readonly NumericUpDown _paragraphPause = Number("Przerwa między akapitami (ms)", 0, 1000, 10);
    private readonly ComboBox _numbers = Choice("Liczby", "Pełne liczby", "Cyfra po cyfrze");
    private readonly ComboBox _dates = Choice("Daty", "Odczyt kalendarzowy", "Krótki format Windows", "Liczby i separatory");
    private readonly ComboBox _times = Choice("Godziny", "24-godzinny", "12-godzinny", "Potoczny 24-godzinny",
        "Potoczny 12-godzinny", "Liczby i separatory");
    private readonly ComboBox _repetitions = Choice("Powtórzenia znaków", "Podawaj liczbę powtórzeń", "Czytaj każdy znak",
        "Czytaj jako zwykły tekst (SynTalk 1.6)");
    private readonly CheckBox _classicRinging = Toggle("Kultowe dzwonienie");
    private readonly CheckBox _boost = Toggle("Z&większenie tempa (1,7×)");
    private readonly CheckBox _separateWords = Toggle("Oddzielaj &wyrazy krótkimi pauzami");
    private readonly CheckBox _readPunctuation = Toggle("Czytaj &znaki interpunkcyjne");
    private readonly CheckBox _speakSpaces = Toggle("Czytaj &spacje");
    private readonly CheckBox _nasal = Toggle("Zachowuj &nosowe „ą” i „ę”");
    private readonly CheckBox _abbreviations = Toggle("&Literuj skróty");
    private readonly CheckBox _contextualAbbreviations = Toggle("Literuj &W i Z zależnie od kontekstu");
    private readonly CheckBox _addresses = Toggle("Rozpoznawaj &adresy internetowe");
    private readonly CheckBox _emoticons = Toggle("Czytaj klasyczne &emotikony");
    private readonly CheckBox _dictionary = Toggle("Używaj słowni&ka wymowy");
    private readonly CheckBox _linkedAudio = Toggle("Odtwarzaj &nagrania Wav");
    private readonly CheckBox _settingsCommand = Toggle("&Otwieraj ustawienia poleceniem Dlg");
    private object? _previewVoice;

    internal SettingsForm(string installationDirectory, bool openPronunciation)
    {
        _installationDirectory = installationDirectory;
        Text = $"Ustawienia SynTalk SAPI 5 ({(Environment.Is64BitProcess ? "x64" : "x86")})";
        AutoScaleMode = AutoScaleMode.Font;
        StartPosition = FormStartPosition.CenterScreen;
        ClientSize = new Size(550, 385);
        MinimumSize = new Size(460, 425);

        var tabs = new TabControl { Dock = DockStyle.Fill };
        var voice = Page(tabs, "Głos");
        Add(voice, "&Tempo (−10 do +10)", _rate);
        Add(voice, "&Wysokość (półtony)", _pitch);
        Add(voice, "&Głośność (%)", _volume);
        Add(voice, "&Intonacja (%)", _inflection);
        Add(voice, null, _boost);
        Add(voice, null, _linkedAudio);
        Add(voice, null, _settingsCommand);
        var pauses = Page(tabs, "Przerwy");
        Add(pauses, "Między &słowami (ms)", _wordPause);
        Add(pauses, "Między &zdaniami (ms)", _sentencePause);
        Add(pauses, "Między &akapitami (ms)", _paragraphPause);
        Add(pauses, null, _separateWords);
        var pronunciation = Page(tabs, "Wymowa");
        Add(pronunciation, "L&iczby", _numbers);
        Add(pronunciation, "&Daty", _dates);
        Add(pronunciation, "&Godziny", _times);
        Add(pronunciation, "&Powtórzenia znaków", _repetitions);
        Add(pronunciation, null, _classicRinging);
        Add(pronunciation, null, _readPunctuation);
        Add(pronunciation, null, _speakSpaces);
        Add(pronunciation, null, _nasal);
        Add(pronunciation, null, _abbreviations);
        Add(pronunciation, null, _contextualAbbreviations);
        Add(pronunciation, null, _addresses);
        Add(pronunciation, null, _emoticons);
        Add(pronunciation, null, _dictionary);
        _abbreviations.CheckedChanged += (_, _) => _contextualAbbreviations.Enabled = _abbreviations.Checked;

        var buttons = new FlowLayoutPanel
        {
            AutoSize = true, Dock = DockStyle.Fill, FlowDirection = FlowDirection.RightToLeft,
            Padding = new Padding(3), WrapContents = false, Margin = new Padding(0), TabIndex = 1,
        };
        var save = new Button { Text = "&Zapisz", AutoSize = true, TabIndex = 0 };
        var preview = new Button { Text = "Zapisz i &odsłuchaj", AutoSize = true, TabIndex = 1 };
        var reset = new Button { Text = "Przywróć &domyślne", AutoSize = true, TabIndex = 2 };
        var close = new Button { Text = "Za&mknij", AutoSize = true, DialogResult = DialogResult.Cancel, TabIndex = 3 };
        save.Click += (_, _) =>
        {
            if (Save()) MessageBox.Show(this, "Ustawienia zapisano.", Text, MessageBoxButtons.OK, MessageBoxIcon.Information);
        };
        preview.Click += (_, _) => { if (Save()) Preview(); };
        reset.Click += (_, _) => Fill(new SpeechSettings());
        close.Click += (_, _) => Close();
        buttons.Controls.AddRange([close, reset, preview, save]);
        var layout = new TableLayoutPanel { Dock = DockStyle.Fill, ColumnCount = 1, RowCount = 2 };
        layout.RowStyles.Add(new RowStyle(SizeType.Percent, 100));
        layout.RowStyles.Add(new RowStyle(SizeType.AutoSize));
        layout.Controls.Add(tabs, 0, 0);
        layout.Controls.Add(buttons, 0, 1);
        Controls.Add(layout);
        CancelButton = close;
        if (openPronunciation) tabs.SelectedIndex = 2;

        try { Fill(SpeechSettings.Read(_installationDirectory)); }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException or JsonException or InvalidDataException)
        {
            Fill(new SpeechSettings());
            Shown += (_, _) => MessageBox.Show(this,
                "Nie udało się odczytać ustawień. Wczytano wartości domyślne.", Text,
                MessageBoxButtons.OK, MessageBoxIcon.Warning);
        }
    }

    protected override void OnFormClosed(FormClosedEventArgs e)
    {
        if (_previewVoice is not null)
        {
            try { ((dynamic)_previewVoice).Speak("", 3); }
            catch (COMException) { }
            Marshal.FinalReleaseComObject(_previewVoice);
        }
        base.OnFormClosed(e);
    }

    private void Fill(SpeechSettings settings)
    {
        _boost.Checked = settings.RateBoost;
        _rate.Value = settings.RateOffset;
        _pitch.Value = settings.PitchOffset;
        _volume.Value = settings.Volume;
        _inflection.Value = settings.Inflection;
        _wordPause.Value = settings.WordPause;
        _sentencePause.Value = settings.SentencePause;
        _paragraphPause.Value = settings.ParagraphPause;
        _numbers.SelectedIndex = settings.ReadDigits ? 1 : 0;
        _dates.SelectedIndex = (int)settings.Dates;
        _times.SelectedIndex = (int)settings.Times;
        _repetitions.SelectedIndex = (int)settings.RepetitionMode;
        _classicRinging.Checked = settings.ClassicRinging;
        _separateWords.Checked = settings.SeparateWords;
        _readPunctuation.Checked = settings.ReadPunctuation;
        _speakSpaces.Checked = settings.SpeakSpaces;
        _nasal.Checked = settings.FullNasalVowels;
        _abbreviations.Checked = settings.SpellAbbreviations;
        _contextualAbbreviations.Checked = settings.ContextualAbbreviations;
        _contextualAbbreviations.Enabled = settings.SpellAbbreviations;
        _addresses.Checked = settings.RecognizeAddresses;
        _emoticons.Checked = settings.ReadEmoticons;
        _dictionary.Checked = settings.UseExternalDictionary;
        _linkedAudio.Checked = settings.PlayLinkedAudio;
        _settingsCommand.Checked = settings.AllowSettingsCommand;
    }

    private bool Save()
    {
        try
        {
            var repetitions = (RepetitionReading)_repetitions.SelectedIndex;
            SpeechSettings.Save(_installationDirectory, new SpeechSettings
            {
                RateBoost = _boost.Checked,
                RateOffset = (int)_rate.Value,
                PitchOffset = (int)_pitch.Value,
                Volume = (uint)_volume.Value,
                Inflection = (uint)_inflection.Value,
                WordPause = (uint)_wordPause.Value,
                SentencePause = (uint)_sentencePause.Value,
                ParagraphPause = (uint)_paragraphPause.Value,
                ReadDigits = _numbers.SelectedIndex == 1,
                Dates = (DateReading)_dates.SelectedIndex,
                Times = (TimeReading)_times.SelectedIndex,
                CountRepetitions = repetitions == RepetitionReading.Count,
                Repetitions = repetitions == RepetitionReading.Ordinary ? repetitions : null,
                ClassicRinging = _classicRinging.Checked,
                SeparateWords = _separateWords.Checked,
                ReadPunctuation = _readPunctuation.Checked,
                SpeakSpaces = _speakSpaces.Checked,
                FullNasalVowels = _nasal.Checked,
                SpellAbbreviations = _abbreviations.Checked,
                ContextualAbbreviations = _contextualAbbreviations.Checked,
                RecognizeAddresses = _addresses.Checked,
                ReadEmoticons = _emoticons.Checked,
                UseExternalDictionary = _dictionary.Checked,
                PlayLinkedAudio = _linkedAudio.Checked,
                AllowSettingsCommand = _settingsCommand.Checked,
            });
            return true;
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            MessageBox.Show(this, "Nie udało się zapisać ustawień SynTalk.", Text,
                MessageBoxButtons.OK, MessageBoxIcon.Error);
            return false;
        }
    }

    private void Preview()
    {
        object? voices = null;
        object? token = null;
        try
        {
            var architecture = Environment.Is64BitProcess ? "x64" : "x86";
            var voiceType = Type.GetTypeFromProgID("SAPI.SpVoice", throwOnError: true)!;
            _previewVoice ??= Activator.CreateInstance(voiceType)!;
            dynamic voice = _previewVoice;
            voices = voice.GetVoices($"Name=Neurosoft SynTalk SAPI 5 {architecture}", "");
            if (((dynamic)voices).Count == 0)
            {
                MessageBox.Show(this, "Głos SynTalk dla tej architektury nie jest zarejestrowany.", Text,
                    MessageBoxButtons.OK, MessageBoxIcon.Warning);
                return;
            }
            token = ((dynamic)voices).Item(0);
            voice.Voice = token;
            voice.Speak("Dzień dobry. Czy dobrze mnie słychać? Mam trzy pytania i cztery odpowiedzi.", 3);
        }
        catch (COMException)
        {
            MessageBox.Show(this, "Nie udało się odtworzyć próbki głosu.", Text,
                MessageBoxButtons.OK, MessageBoxIcon.Error);
        }
        finally
        {
            if (token is not null) Marshal.FinalReleaseComObject(token);
            if (voices is not null) Marshal.FinalReleaseComObject(voices);
        }
    }

    private static NumericUpDown Number(string name, int min, int max, int increment) =>
        new() { AccessibleName = name, Minimum = min, Maximum = max, Increment = increment, Width = 112 };

    private static ComboBox Choice(string name, params string[] choices)
    {
        var result = new ComboBox { AccessibleName = name, DropDownStyle = ComboBoxStyle.DropDownList, Dock = DockStyle.Fill };
        result.Items.AddRange(choices);
        return result;
    }

    private static CheckBox Toggle(string label) => new() { Text = label, AutoSize = true };

    private static TableLayoutPanel Page(TabControl tabs, string name)
    {
        var page = new TabPage(name);
        var scroll = new Panel { Dock = DockStyle.Fill, AutoScroll = true };
        var table = new TableLayoutPanel
        {
            AutoSize = true, AutoSizeMode = AutoSizeMode.GrowAndShrink, Dock = DockStyle.Top,
            Padding = new Padding(12), ColumnCount = 2,
        };
        table.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
        table.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
        scroll.Controls.Add(table);
        page.Controls.Add(scroll);
        tabs.TabPages.Add(page);
        return table;
    }

    private static void Add(TableLayoutPanel page, string? caption, Control control)
    {
        var row = page.RowCount++;
        page.RowStyles.Add(new RowStyle(SizeType.AutoSize));
        control.Margin = new Padding(4, 5, 4, 5);
        control.TabIndex = 2 * row + 1;
        if (caption is null)
        {
            page.Controls.Add(control, 0, row);
            page.SetColumnSpan(control, 2);
            return;
        }
        var label = new Label
        {
            Text = caption, AutoSize = true, Anchor = AnchorStyles.Left, TabStop = false,
            TabIndex = 2 * row, Margin = new Padding(4, 5, 12, 5),
        };
        page.Controls.Add(label, 0, row);
        page.Controls.Add(control, 1, row);
    }
}
