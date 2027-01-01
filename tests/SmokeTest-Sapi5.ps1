[CmdletBinding()]
param(
    [ValidateSet('x86', 'x64')] [string]$Architecture = 'x64',
    [string]$PayloadPath,
    [string]$OutputDirectory,
    [string]$EventProbe,
    [switch]$VerifyControlPanelSettings,
    [switch]$VerifySettingsCommand,
    [switch]$VerifyLiveSkip,
    [switch]$VerifyDialogueBoundaries,
    [switch]$VerifySeparatorBoundaries,
    [switch]$VerifyLegacyQueue
)

. (Join-Path $PSScriptRoot '..\project_materials.ps1')

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

function Invoke-EventProbe([string]$Path, [string[]]$Arguments) {
    # Windows PowerShell can turn native stderr into a terminating error in a redirected run.
    $ErrorActionPreference = 'Continue'
    $diagnostics = @(& $Path @Arguments 2>&1 | ForEach-Object {
        Write-Host "$_"
        if ($_ -is [System.Management.Automation.ErrorRecord]) { $_.ToString() }
    })
    if ($LASTEXITCODE -ne 0) { throw "Native SAPI probe failed: $($Arguments[-1]) (exit $LASTEXITCODE)." }
    if ($diagnostics -match 'Fatal error\.|Internal CLR error') {
        throw "The SAPI probe reported a CLR failure: $($Arguments[-1])."
    }
}

$actualArchitecture = if ([IntPtr]::Size -eq 8) { 'x64' } else { 'x86' }
if ($actualArchitecture -ne $Architecture) {
    throw "Run the $Architecture test in $Architecture PowerShell (current: $actualArchitecture)."
}

$projectRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
if (-not $PayloadPath) {
    $PayloadPath = Join-ProjectMaterialPath $projectRoot 'Workspace\build\NativePayload'
}
if (-not $OutputDirectory) {
    $OutputDirectory = Join-ProjectMaterialPath $projectRoot "Workspace\sapi5-smoke-test\$Architecture"
}
$payload = (Resolve-Path -LiteralPath $PayloadPath).Path
$engineDirectory = Join-Path $payload $Architecture
$commonDirectory = Join-Path $payload 'Common'
$assemblyName = if ($Architecture -eq 'x64') { 'Syntalk.Sapi5Engine' } else { 'Syntalk.Sapi5Engine.x86' }
$comHost = Join-Path $engineDirectory "$assemblyName.comhost.dll"
$outputRoot = [IO.Path]::GetFullPath($OutputDirectory)
if (-not (Test-ProjectMaterialPath $outputRoot $projectRoot)) {
    throw "Invalid test output directory: $outputRoot"
}
New-Item -ItemType Directory -Path $outputRoot -Force | Out-Null

foreach ($required in @($comHost, (Join-Path $engineDirectory 'SynTalkNative.dll'),
        (Join-Path $commonDirectory 'runtime\pln_22.als'), (Join-Path $commonDirectory 'runtime\client.exp'))) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) { throw "Missing package file: $required" }
}

$classId = '{D5A5A8B1-3B18-46E7-8BF3-59FE39F7C5CB}'
$classKey = "Software\Classes\CLSID\$classId"
$tokenKey = "Software\Codex\SynTalkSapi5Token.$([guid]::NewGuid().ToString('N'))"
$tokenId = "HKEY_CURRENT_USER\$tokenKey"
$registryView = if ($Architecture -eq 'x64') { 'Registry64' } else { 'Registry32' }
$registry = [Microsoft.Win32.RegistryKey]::OpenBaseKey('CurrentUser', $registryView)
$existingClass = $registry.OpenSubKey($classKey)
if ($existingClass) {
    $existingClass.Dispose()
    $registry.Dispose()
    throw "The per-user test COM class already exists: $classKey"
}

$token = $voice = $stream = $null
$createdClass = $false
$createdToken = $false
try {
    $server = $registry.CreateSubKey("$classKey\InprocServer32")
    $createdClass = $true
    try {
        $server.SetValue('', $comHost)
        $server.SetValue('ThreadingModel', 'Both')
    }
    finally { $server.Dispose() }

    $token = New-Object -ComObject SAPI.SpObjectToken
    $token.SetId($tokenId, '', $true)
    $createdToken = $true
    $token.DataKey.SetStringValue('', "Neurosoft SynTalk SAPI 5 $Architecture")
    $token.DataKey.SetStringValue('CLSID', $classId)
    $attributes = $token.DataKey.CreateKey('Attributes')
    $attributes.SetStringValue('Language', '0415')
    $attributes.SetStringValue('Gender', 'Male')
    $attributes.SetStringValue('Age', 'Adult')
    $attributes.SetStringValue('Name', "Neurosoft SynTalk SAPI 5 $Architecture")

    if ($VerifyLegacyQueue) {
        $voice = New-Object -ComObject SAPI.SpVoice
        $voice.Voice = $token
        function Read-LegacyQueueAudio([string]$name, [string]$text) {
            $path = Join-Path $outputRoot "$name.wav"
            $file = New-Object -ComObject SAPI.SpFileStream
            try {
                $file.Format.Type = 22
                $file.Open($path, 3, $false)
                $voice.AudioOutputStream = $file
                [void]$voice.Speak($text, 8)
                $file.Close()
            }
            finally { [void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($file) }
            return $path
        }
        foreach ($case in @(
            @{ Name = 'leading'; Text = '\Pau=0\ Ala. Ola.'; Reference = 'Ola.' },
            @{ Name = 'numeric-prefix'; Text = '\pAu=00x\ Ala, Ania. Ola.'; Reference = 'Ola.' },
            @{ Name = 'xml-discard'; Text = '\Pau=0\ Ala <pitch middle="0">ma kota.</pitch> Ola.'; Reference = 'Ola.' },
            @{ Name = 'xml-buffer'; Text = 'Ala <pitch middle="0">\Pau=0\ ma kota.</pitch> Ola.';
                Reference = 'Ala \Pau=0\ ma kota. Ola.' },
            @{ Name = 'xml-boundary'; Text = '\Pau=0\ Ala.<pitch middle="0"> Ola.</pitch>'; Reference = 'Ola.' },
            @{ Name = 'xml-repetition'; Text = 'Ala. ' + ('iy' * 49) + '<pitch middle="0">' + ('iy' * 207) + 'i Ola.</pitch>';
               Reference = 'Ala. ' + ('iy' * 256) + 'i Ola.' },
            @{ Name = 'xml-counted-run'; Text = '\Pau=0\ Ala. ' + ('u' * 91) + '<pitch middle="0">' + ('u' * 529) + ' Ola.</pitch>';
               Reference = '\Pau=0\ Ala. ' + ('u' * 620) + ' Ola.' },
            @{ Name = 'xml-ignored-signs'; Text = '\Pau=0\ Ala.<pitch middle="0">?! </pitch>Ola.';
                Reference = 'Ola.' },
            @{ Name = 'xml-ignored-space'; Text = '\Pau=0\ Ala .<pitch middle="0"> </pitch>Ola.';
                Reference = 'Ola.' },
            @{ Name = 'xml-attached-final-period'; Text = '\Pau=0\ Ala. Ola<pitch middle="0">.</pitch>';
                Reference = '\Pau=0\ Ala. Ola.' },
            @{ Name = 'xml-attached-final-question'; Text = '\Pau=0\ Ala. Ola<pitch middle="0">?</pitch>';
                Reference = '\Pau=0\ Ala. Ola?' },
            @{ Name = 'xml-detached-final-period'; Text = '\Pau=0\ Ala. Ola <pitch middle="0">.</pitch>';
                Reference = '\Pau=0\ Ala. Ola .' },
            @{ Name = 'xml-empty-open-buffer'; Text = 'Ala ma kota \Pau=0\ <pitch middle="0">i czyta. Adam czeka.</pitch>';
                Reference = 'Ala ma kota \Pau=0\ i czyta. Adam czeka.' },
            @{ Name = 'xml-silence'; Text = '\Pau=0\ Ala <silence msec="30"/>Ola.';
                Reference = '<silence msec="30"/>Ola.' },
            @{ Name = 'comment-pause-and-tab'; Text = '\Com="tekst \Pau=0\ koniec"\ Ala.' + "`tOla.";
                Reference = 'Ala. Ola.' },
            @{ Name = 'context-pause-and-line'; Text = '\Ctx="tekst \Pau=0\ koniec"\ Ala.' + "`nOla.";
                Reference = 'Ala. Ola.' },
            @{ Name = 'nonzero'; Text = '\Pau= 1\ Ala.'; Reference = '\Pau=1\ Ala.' }
        )) {
            $actual = (Get-FileHash -LiteralPath (Read-LegacyQueueAudio ("zero-pause-" + $case.Name) $case.Text)).Hash
            $expected = (Get-FileHash -LiteralPath (Read-LegacyQueueAudio ("zero-pause-" + $case.Name + '-reference') $case.Reference)).Hash
            if ($actual -ne $expected) { throw "Legacy pause and reference audio differ for $($case.Name)." }
        }
        foreach ($case in @(
            @{ Name = 'phonetic-internal-parenthesis'; Text = '\Alf=(a ) b)\ Ola.'; Bytes = 36808; Hash = '403d94d4' },
            @{ Name = 'phonetic-invalid-delimiter'; Text = '\Alf=(a \ b)\ Ola.'; Bytes = 396708; Hash = '5a3b60f8' },
            @{ Name = 'phonetic-invalid-before-pause'; Text = '\Alf=(a \Pau=0\ a)\ Ala. Ola.';
                Bytes = 365122; Hash = 'ce30a750' }
        )) {
            # Compare PCM with SynTalk 1.6.0.8 using the package's Polish dictionary.
            $path = Read-LegacyQueueAudio $case.Name $case.Text
            $wave = [IO.File]::ReadAllBytes($path)
            for ($offset = 12; $offset + 8 -le $wave.Length;) {
                $size = [BitConverter]::ToUInt32($wave, $offset + 4)
                if ([Text.Encoding]::ASCII.GetString($wave, $offset, 4) -eq 'data') { break }
                $offset += 8 + $size + ($size % 2)
            }
            if ($offset + 8 -gt $wave.Length -or $size -ne $case.Bytes -or $offset + 8 + $size -gt $wave.Length) {
                throw "Unexpected reference PCM size for $($case.Name)."
            }
            $hash = [uint32]2166136261
            for ($index = $offset + 8; $index -lt $offset + 8 + $size; $index++) {
                $hash = [uint32]((([uint64]$hash -bxor $wave[$index]) * 16777619) -band 4294967295L)
            }
            if (('{0:x8}' -f $hash) -ne $case.Hash) { throw "Reference PCM differs for $($case.Name)." }
        }
        Write-Host "Legacy audio queue passed for $Architecture."
        return
    }

    if ($VerifyLiveSkip) {
        if (-not $EventProbe) { throw 'The live skip test requires the SAPI event probe.' }
        Invoke-EventProbe $EventProbe @($tokenId, 'live-skip')
        return
    }

    if ($VerifySeparatorBoundaries) {
        if (-not $EventProbe) { throw 'The separator-boundary test requires the SAPI event probe.' }
        Invoke-EventProbe $EventProbe @($tokenId, 'separator-boundaries')
        $settingsFile = Join-Path $payload 'Settings\speech.json'
        if (Test-Path -LiteralPath $settingsFile) { throw 'Expected a separate payload with no settings file.' }
        New-Item -ItemType Directory -Path (Split-Path -Parent $settingsFile) -Force | Out-Null
        [IO.File]::WriteAllText($settingsFile, '{"ParagraphPause":125}')
        try { Invoke-EventProbe $EventProbe @($tokenId, 'separator-paragraph-pause') }
        finally { Remove-Item -LiteralPath $settingsFile }
        return
    }

    if ($VerifyDialogueBoundaries) {
        if (-not $EventProbe) { throw 'The dialogue-boundary test requires the SAPI event probe.' }
        $settingsFile = Join-Path $payload 'Settings\speech.json'
        if (Test-Path -LiteralPath $settingsFile) { throw 'Expected a separate payload with no settings file.' }
        New-Item -ItemType Directory -Path (Split-Path -Parent $settingsFile) -Force | Out-Null
        [IO.File]::WriteAllText($settingsFile, '{"Inflection":100}')
        try {
            Invoke-EventProbe $EventProbe @($tokenId, 'dialogue-boundaries')
            $voice = New-Object -ComObject SAPI.SpVoice
            $voice.Voice = $token
            $dash = [char]0x2014
            $intro = 'Wszyscy czekali'
            $dialogue = "$dash Ola czeka $dash czy to nasza mama?"
            foreach ($case in @(
                @{ Name = 'reference'; Text = "<rate absspeed=`"5`">$dialogue</rate>" },
                @{ Name = 'full-line'; Text = "<rate absspeed=`"5`">$intro`r`n$dialogue</rate>" },
                @{ Name = 'before-rate'; Text = "$intro`r`n<rate absspeed=`"5`">$dialogue</rate>" },
                @{ Name = 'before-rate-indented'; Text = "$intro`n  <rate absspeed=`"5`">$dialogue</rate>" },
                @{ Name = 'before-rate-en-dash'; Text = "$intro`r<rate absspeed=`"5`">$($dialogue.Replace($dash, [char]0x2013))</rate>" },
                @{ Name = 'after-rate'; Text = "$intro<rate absspeed=`"5`">`r`n$dialogue</rate>" },
                @{ Name = 'after-rate-spaces'; Text = "$intro<rate absspeed=`"5`">  $dialogue</rate>" },
                @{ Name = 'bookmark'; Text = "$intro`r`n<bookmark mark=`"81`"/><rate absspeed=`"5`">$dialogue</rate>" },
                @{ Name = 'inline'; Text = "$intro <rate absspeed=`"5`">$dialogue</rate>" },
                @{ Name = 'before-rate-neutral'; Text = "$intro`r`n<rate absspeed=`"5`">$dialogue</rate>" },
                @{ Name = 'inline-neutral'; Text = "$intro <rate absspeed=`"5`">$dialogue</rate>" }
            )) {
                if ($case.Name -eq 'before-rate-neutral') { [IO.File]::WriteAllText($settingsFile, '{"Inflection":0}') }
                $stream = New-Object -ComObject SAPI.SpFileStream
                try {
                    $stream.Format.Type = 22
                    $stream.Open((Join-Path $outputRoot "dialogue-xml-$($case.Name).wav"), 3, $false)
                    $voice.AudioOutputStream = $stream
                    [void]$voice.Speak($case.Text, 8)
                    $stream.Close()
                }
                finally {
                    [void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($stream)
                    $stream = $null
                }
            }
        }
        finally { [IO.File]::Delete($settingsFile) }
        return
    }

    if ($VerifySettingsCommand) {
        $settingsDirectory = Join-Path $payload 'Settings'
        $settingsFile = Join-Path $settingsDirectory 'speech.json'
        if (Test-Path -LiteralPath $settingsFile) { throw 'Expected a fresh settings-command fixture.' }
        New-Item -ItemType Directory -Path $settingsDirectory -Force | Out-Null
        $voice = New-Object -ComObject SAPI.SpVoice
        $voice.Voice = $token
        try {
            foreach ($case in @(
                @{ Name = 'disabled'; Text = '\Dlg\'; Enable = $false },
                @{ Name = 'enabled'; Text = 'Ala \Dlg\\dLG\ ma kota'; Enable = $true },
                @{ Name = 'plain'; Text = 'Ala ma kota'; Enable = $true }
            )) {
                [IO.File]::WriteAllText($settingsFile, ('{"AllowSettingsCommand":' + "$($case.Enable)".ToLowerInvariant() + '}'))
                $stream = New-Object -ComObject SAPI.SpFileStream
                $stream.Format.Type = 22
                $stream.Open((Join-Path $outputRoot "dialog-$($case.Name).wav"), 3, $false)
                $voice.AudioOutputStream = $stream
                [void]$voice.Speak($case.Text, 16)
                $stream.Close()
                [Runtime.InteropServices.Marshal]::FinalReleaseComObject($stream) | Out-Null
                $stream = $null
            }
        }
        finally {
            if (Test-Path -LiteralPath $settingsFile) { Remove-Item -LiteralPath $settingsFile }
        }
        return
    }

    $polishText = 'Za' + [char]0x17c + [char]0xf3 + [char]0x142 + [char]0x107 + ' g' + [char]0x119 + [char]0x15b + 'l' + [char]0x105 + ' ja' + [char]0x17a + [char]0x144 + '.'
    $numberPrefix = 'slowo ' * 57
    $cases = @(
        @{ Name = 'slow.wav'; Rate = -8; Xml = $polishText },
        @{ Name = 'fast.wav'; Rate = 8; Xml = $polishText },
        @{ Name = 'low.wav'; Rate = 0; Xml = '<pitch middle="-5">' + $polishText + '</pitch>' },
        @{ Name = 'high.wav'; Rate = 0; Xml = '<pitch middle="+5">' + $polishText + '</pitch>' },
        @{ Name = 'punctuation.wav'; Rate = 0; Xml = '-<bookmark mark="43"/>' + $polishText },
        @{ Name = 'symbol.wav'; Rate = 0; Xml = '?' },
        @{ Name = 'emoticon.wav'; Rate = 0; Xml = ':-)' },
        @{ Name = 'repeated-symbol.wav'; Rate = 0; Xml = '========' },
        @{ Name = 'legacy-neutral.wav'; Rate = 0; Xml = 'Ala ma kota' },
        @{ Name = 'legacy-pause.wav'; Rate = 0; Xml = 'Ala \pau=150\ ma kota' },
        @{ Name = 'legacy-pause-bank-128.wav'; Rate = 0; Xml = '\Pit=128\\Alf=(p003 p010 p050 p100)\' },
        @{ Name = 'legacy-pause-bank-256.wav'; Rate = 0; Xml = '\Pit=256\\Alf=(p003 p010 p050 p100)\' },
        @{ Name = 'legacy-pitch.wav'; Rate = 0; Xml = 'Ala \pit=200\ ma kota' },
        @{ Name = 'legacy-characters.wav'; Rate = 0; Xml = '\RmS=1\Ala ma kota' },
        @{ Name = 'spell-xml.wav'; Rate = 0; Xml = '<spell>Wwa 2,.</spell>' },
        @{ Name = 'spell-reference.wav'; Rate = 0; Xml = '\RmS=1\Wwa2,.' },
        @{ Name = 'spell-repeat.wav'; Rate = 0; Xml = '<spell>uuuuuu</spell>' },
        @{ Name = 'spell-repeat-reference.wav'; Rate = 0; Xml = '\RmS=1\u\RmS=1\u\RmS=1\u\RmS=1\u\RmS=1\u\RmS=1\u' },
        @{ Name = 'spell-period.wav'; Rate = 0; Xml = '<spell>.</spell>' },
        @{ Name = 'spell-period-reference.wav'; Rate = 0; Xml = '\RmS=1\.' },
        @{ Name = 'pron-xml.wav'; Rate = 0; Xml = '<pron sym="K O T">Ala</pron>' },
        @{ Name = 'pron-insert.wav'; Rate = 0; Xml = '<pron sym="K O T"/>' },
        @{ Name = 'pron-reference.wav'; Rate = 0; Xml = '\Alf=(k-o-t)\' },
        @{ Name = 'pron-affricate.wav'; Rate = 0; Xml = '<pron sym="TS E DZ AN SC NJ W">Ala</pron>' },
        @{ Name = 'pron-affricate-reference.wav'; Rate = 0; Xml = '\Alf=(c-e-dz-an-si-ni-ll)\' },
        @{ Name = 'legacy-words.wav'; Rate = 0; Xml = '\RmW=1\Ala ma kota' },
        @{ Name = 'uppercase-preposition.wav'; Rate = 0; Xml = 'Ala W ma' },
        @{ Name = 'diacritic-abbreviation.wav'; Rate = 0; Xml = ([string][char]0x15a + 'w. Jan i ' + [char]0x15b + 'w. Anna.') },
        @{ Name = 'superscript.wav'; Rate = 0; Xml = '3 m' + [char]0xb2 },
        @{ Name = 'plain-exponent.wav'; Rate = 0; Xml = '3 m2' },
        @{ Name = 'arithmetic-times.wav'; Rate = 0; Xml = '3' + [char]0xd7 + '4.' },
        @{ Name = 'arithmetic-divide.wav'; Rate = 0; Xml = '3' + [char]0xf7 + '4.' },
        @{ Name = 'arithmetic-asterisk.wav'; Rate = 0; Xml = '3*4.' },
        @{ Name = 'grouped-number.wav'; Rate = 0; Xml = $numberPrefix + '1 234 567 koniec' },
        @{ Name = 'number-tail.wav'; Rate = 0; Xml = '1 234 567 koniec' },
        @{ Name = 'named-date-day-boundary.wav'; Rate = 0; Xml = $numberPrefix + 'mama 17 Oct 2026 koniec.' },
        @{ Name = 'named-date-year-boundary.wav'; Rate = 0; Xml = $numberPrefix + '17 Oct 2026 koniec.' },
        @{ Name = 'named-date-tail.wav'; Rate = 0; Xml = '17 Oct 2026 koniec.' },
        @{ Name = 'clock-suffix-boundary.wav'; Rate = 0; Xml = $numberPrefix + 'mama 08:05 AM koniec.' },
        @{ Name = 'clock-suffix-tail.wav'; Rate = 0; Xml = '08:05 AM koniec.' },
        @{ Name = 'polish.wav'; Rate = 0; Xml = $polishText; Volume = 100 },
        @{ Name = 'quiet.wav'; Rate = 0; Xml = $polishText; Volume = 20 },
        @{ Name = 'mute.wav'; Rate = 0; Xml = $polishText; Volume = 0 }
    )
    foreach ($case in $cases) {
        $path = Join-Path $outputRoot $case.Name
        $voice = New-Object -ComObject SAPI.SpVoice
        $voice.Voice = $token
        $voice.Rate = $case.Rate
        if ($case.ContainsKey('Volume')) { $voice.Volume = $case.Volume }
        $stream = New-Object -ComObject SAPI.SpFileStream
        $stream.Format.Type = 22
        $stream.Open($path, 3, $false)
        $voice.AudioOutputStream = $stream
        [void]$voice.Speak($case.Xml, 8)
        $stream.Close()
        [Runtime.InteropServices.Marshal]::FinalReleaseComObject($stream) | Out-Null
        [Runtime.InteropServices.Marshal]::FinalReleaseComObject($voice) | Out-Null
        $stream = $voice = $null
    }

    foreach ($name in @('spell', 'spell-period', 'spell-repeat')) {
        $actualName = if ($name -eq 'spell') { 'spell-xml.wav' } else { "$name.wav" }
        $actual = Get-FileHash -LiteralPath (Join-Path $outputRoot $actualName)
        $expected = Get-FileHash -LiteralPath (Join-Path $outputRoot "$name-reference.wav")
        if ($actual.Hash -ne $expected.Hash) { throw "SAPI character spelling differs for $name" }
    }

    foreach ($case in @(@('pron-xml.wav', 'pron-reference.wav'), @('pron-insert.wav', 'pron-reference.wav'),
            @('pron-affricate.wav', 'pron-affricate-reference.wav'))) {
        $actual = Get-FileHash -LiteralPath (Join-Path $outputRoot $case[0])
        $expected = Get-FileHash -LiteralPath (Join-Path $outputRoot $case[1])
        if ($actual.Hash -ne $expected.Hash) { throw "SAPI pronunciation differs for $($case[0])" }
    }

    $slow = Get-Item -LiteralPath (Join-Path $outputRoot 'slow.wav')
    $fast = Get-Item -LiteralPath (Join-Path $outputRoot 'fast.wav')
    $low = Get-Item -LiteralPath (Join-Path $outputRoot 'low.wav')
    $high = Get-Item -LiteralPath (Join-Path $outputRoot 'high.wav')
    if ($slow.Length -le $fast.Length) { throw "Rate test failed: slow=$($slow.Length), fast=$($fast.Length)." }
    if ($low.Length -ne $high.Length) { throw "Pitch changed duration: low=$($low.Length), high=$($high.Length)." }
    $lowHash = (Get-FileHash -LiteralPath $low.FullName -Algorithm SHA256).Hash
    $highHash = (Get-FileHash -LiteralPath $high.FullName -Algorithm SHA256).Hash
    if ($lowHash -eq $highHash) { throw 'Pitch test failed: low and high audio are identical.' }
    if ((Get-Item -LiteralPath (Join-Path $outputRoot 'punctuation.wav')).Length -lt 1000) {
        throw 'A silent fragment prevented later text from being spoken.'
    }
    if ((Get-Item -LiteralPath (Join-Path $outputRoot 'symbol.wav')).Length -lt 20000 -or
        (Get-Item -LiteralPath (Join-Path $outputRoot 'repeated-symbol.wav')).Length -lt 50000) {
        throw 'Standalone punctuation or repeated symbols were not spoken.'
    }
    if ((Get-Item -LiteralPath (Join-Path $outputRoot 'emoticon.wav')).Length -ne (46 + 2 * 20871)) {
        throw 'The historical emoticon reading was not delivered through SAPI 5.'
    }
    $legacyNeutral = Get-Item -LiteralPath (Join-Path $outputRoot 'legacy-neutral.wav')
    $legacyPause = Get-Item -LiteralPath (Join-Path $outputRoot 'legacy-pause.wav')
    $legacyPitch = Get-Item -LiteralPath (Join-Path $outputRoot 'legacy-pitch.wav')
    if ($legacyPause.Length - $legacyNeutral.Length -ne 6614 -or
        $legacyNeutral.Length - $legacyPitch.Length -ne 6304) {
        throw 'Historical SynTalk pause or pitch was not delivered through SAPI 5.'
    }
    if ((Get-Item -LiteralPath (Join-Path $outputRoot 'legacy-characters.wav')).Length -ne (46 + 2 * 76530) -or
        (Get-Item -LiteralPath (Join-Path $outputRoot 'legacy-words.wav')).Length -ne (46 + 2 * 25764)) {
        throw 'Historical character or word reading was not delivered through SAPI 5.'
    }
    if ((Get-Item -LiteralPath (Join-Path $outputRoot 'uppercase-preposition.wav')).Length -ne (46 + 2 * 27830)) {
        throw 'Contextual spelling of an uppercase letter was not delivered through SAPI 5.'
    }
    $super = Get-FileHash -LiteralPath (Join-Path $outputRoot 'superscript.wav') -Algorithm SHA256
    $plain = Get-FileHash -LiteralPath (Join-Path $outputRoot 'plain-exponent.wav') -Algorithm SHA256
    if ($super.Hash -ne $plain.Hash) { throw 'Unexpected superscript pronunciation.' }
    $tail = [IO.File]::ReadAllBytes((Join-Path $outputRoot 'number-tail.wav'))
    $grouped = [IO.File]::ReadAllBytes((Join-Path $outputRoot 'grouped-number.wav'))
    $pcmOffset = 46
    $pcmLength = $tail.Length - $pcmOffset
    $tailAudio = [Convert]::ToBase64String($tail, $pcmOffset, $pcmLength)
    if ($grouped.Length -lt $tail.Length -or
        $tailAudio -cne [Convert]::ToBase64String($grouped, $grouped.Length - $pcmLength, $pcmLength)) {
        throw 'SAPI split the grouped number.'
    }
    $dateTail = [IO.File]::ReadAllBytes((Join-Path $outputRoot 'named-date-tail.wav'))
    $dateLength = $dateTail.Length - $pcmOffset
    $expectedDate = [Convert]::ToBase64String($dateTail, $pcmOffset, $dateLength)
    foreach ($name in @('named-date-day-boundary.wav', 'named-date-year-boundary.wav')) {
        $actualDate = [IO.File]::ReadAllBytes((Join-Path $outputRoot $name))
        if ($actualDate.Length -lt $dateTail.Length -or
            [Convert]::ToBase64String($actualDate, $actualDate.Length - $dateLength, $dateLength) -cne $expectedDate) {
            throw "SAPI split the named date in $name."
        }
    }
    $clockTail = [IO.File]::ReadAllBytes((Join-Path $outputRoot 'clock-suffix-tail.wav'))
    $clockBoundary = [IO.File]::ReadAllBytes((Join-Path $outputRoot 'clock-suffix-boundary.wav'))
    $clockPcmLength = $clockTail.Length - $pcmOffset
    if ($clockBoundary.Length -lt $clockTail.Length -or
        [Convert]::ToBase64String($clockBoundary, $clockBoundary.Length - $clockPcmLength, $clockPcmLength) -cne
        [Convert]::ToBase64String($clockTail, $pcmOffset, $clockPcmLength)) {
        throw 'SAPI split the time from the AM or PM suffix.'
    }

    if ($EventProbe) {
        Invoke-EventProbe $EventProbe @($tokenId)
        Invoke-EventProbe $EventProbe @($tokenId, 'output-formats')
    }

    if ($VerifyControlPanelSettings) {
        $settingsPath = Join-Path $payload 'Settings\speech.json'
        $audioDirectory = Join-Path (Split-Path -Parent $settingsPath) 'Audio'
        if ($payload -notmatch '[\\/]unpacked-(x64|x86)[\\/]\{app\}$' -or
            (Test-Path -LiteralPath $settingsPath) -or
            (Test-Path -LiteralPath $audioDirectory) -or
            -not (Test-Path -LiteralPath (Join-Path $payload 'Panel\Syntalk.ControlPanel.exe'))) {
            throw 'Settings validation needs an untouched extracted package with its control panel.'
        }
        New-Item -ItemType Directory -Path (Split-Path -Parent $settingsPath) -Force | Out-Null
        $voice = New-Object -ComObject SAPI.SpVoice
        $voice.Voice = $token
        function Write-SettingsSample($name, $text, $settings, [int]$flags = 8) {
            [IO.File]::WriteAllText($settingsPath, $settings)
            $path = Join-Path $outputRoot "$name.wav"
            $file = New-Object -ComObject SAPI.SpFileStream
            try {
                $file.Format.Type = 22
                $file.Open($path, 3, $false)
                $voice.AudioOutputStream = $file
                [void]$voice.Speak($text, $flags)
                $file.Close()
            }
            finally { [void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($file) }
            return Get-Item -LiteralPath $path
        }
        try {
            $layoutPrefix = ('mama ' * 68) + 'abc Ola'
            $canonicalText = $layoutPrefix + ' ' + $polishText + ' ' + [char]0x015A + 'w. Jan i mi' + [char]0x015B + '.'
            $null = Write-SettingsSample 'canonical-precomposed' $canonicalText '{}'
            $null = Write-SettingsSample 'canonical-decomposed' ($canonicalText.Normalize([Text.NormalizationForm]::FormD)) '{}'
            foreach ($case in @(
                @{Name='tab'; Separator=[string][char]9},
                @{Name='crlf'; Separator=[string][char]13 + [char]10},
                @{Name='crlf-space'; Separator=[string][char]13 + [char]10 + '  '},
                @{Name='double-tab'; Separator=[string][char]9 + [char]9},
                @{Name='nonbreaking-words'; Separator=[string][char]0xa0}
            )) {
                $text = $layoutPrefix + $case.Separator + 'ananas i nos.'
                $null = Write-SettingsSample "layout-$($case.Name)" $text '{}'
                $null = Write-SettingsSample "layout-$($case.Name)-reference" ('\Mrk=312\' + $text) '{}'
            }
            foreach ($case in @('po kolacji.', 'brat gra.', 'mama. Ola.')) {
                $boundary = switch ($case) {'po kolacji.' {'po'} 'brat gra.' {'brat'} default {'mama.'}}
                $padding = $numberPrefix + ('a' * (349 - $numberPrefix.Length - $boundary.Length - 1)) + ' '
                $text = $padding + $case
                $key = $boundary.TrimEnd('.')
                $null = Write-SettingsSample "context-$key" $text '{}'
                # The no-op marker keeps this short text within a single native call.
                $null = Write-SettingsSample "context-$key-reference" ('\Mrk=312\' + $text) '{}'
            }
            $null = Write-SettingsSample 'context-xml-reference' 'Po kolacji.' '{}'
            $null = Write-SettingsSample 'context-xml-rate' 'Po <rate absspeed="0">kolacji.</rate>' '{}'
            $null = Write-SettingsSample 'context-xml-pitch' 'Po <pitch middle="0">kolacji.</pitch>' '{}'
            $null = Write-SettingsSample 'context-xml-pitch-raised' 'Po <pitch middle="+6">kolacji.</pitch>' '{}'
            $null = Write-SettingsSample 'context-xml-bookmark' 'Po <bookmark mark="312"/>kolacji.' '{}'
            $null = Write-SettingsSample 'context-xml-pause' 'Po <silence msec="300"/>kolacji.' '{}'
            New-Item -ItemType Directory -Path $audioDirectory -Force | Out-Null
            foreach ($format in @(@{Name='mono-22050'; Rate=22050; Channels=1},
                                 @{Name='mono-11025'; Rate=11025; Channels=1},
                                 @{Name='stereo-22050'; Rate=22050; Channels=2})) {
                $fileName = $format.Name + '.wav'
                $recording = Join-Path $audioDirectory $fileName
                $bytes = 2205 * 2 * $format.Channels
                $writer = [IO.BinaryWriter]::new([IO.File]::Open($recording, 'CreateNew', 'Write'))
                try {
                    $writer.Write([Text.Encoding]::ASCII.GetBytes('RIFF'))
                    $writer.Write([uint32](36 + $bytes))
                    $writer.Write([Text.Encoding]::ASCII.GetBytes('WAVEfmt '))
                    $writer.Write([uint32]16)
                    $writer.Write([uint16]1)
                    $writer.Write([uint16]$format.Channels)
                    $writer.Write([uint32]$format.Rate)
                    $writer.Write([uint32]($format.Rate * 2 * $format.Channels))
                    $writer.Write([uint16](2 * $format.Channels))
                    $writer.Write([uint16]16)
                    $writer.Write([Text.Encoding]::ASCII.GetBytes('data'))
                    $writer.Write([uint32]$bytes)
                    for ($sample = 0; $sample -lt 2205; $sample++) {
                        $value = [int16][Math]::Round(3000 * [Math]::Sin(2 * [Math]::PI * 440 * $sample / $format.Rate))
                        for ($channel = 0; $channel -lt $format.Channels; $channel++) { $writer.Write($value) }
                    }
                }
                finally { $writer.Dispose() }
                $tag = '\Wav="' + $fileName + '"\'
                $null = Write-SettingsSample ('wav-' + $format.Name + '-only') $tag '{"PlayLinkedAudio":true}'
                $null = Write-SettingsSample ('wav-' + $format.Name + '-middle') ('Ala ' + $tag + ' ma kota') '{"PlayLinkedAudio":true}'
                $null = Write-SettingsSample ('wav-' + $format.Name + '-start') ($tag + ' ma kota') '{"PlayLinkedAudio":true}'
                $null = Write-SettingsSample ('wav-' + $format.Name + '-end') ('Ala ' + $tag) '{"PlayLinkedAudio":true}'
            }
            $null = Write-SettingsSample 'wav-missing-middle' 'Ala \Wav="missing.wav"\ ma kota' '{"PlayLinkedAudio":true}'
            Copy-Item -LiteralPath (Join-Path $audioDirectory 'mono-22050.wav') -Destination (Join-Path (Split-Path -Parent $settingsPath) 'mono-22050.wav')
            $null = Write-SettingsSample 'wav-rejected-path' 'Ala \Wav="..\mono-22050.wav"\ ma kota' '{"PlayLinkedAudio":true}'
            $null = Write-SettingsSample 'wav-no-extension' '\Wav="mono-22050"\' '{"PlayLinkedAudio":true}'
            $null = Write-SettingsSample 'wav-disabled' '\Wav="mono-22050"\' '{}'
            $null = Write-SettingsSample 'wav-at-speed' '\Wav="mono-22050"\' '{"PlayLinkedAudio":true,"RateBoost":true}'
            $null = Write-SettingsSample 'wav-at-pitch' '\Wav="mono-22050"\' '{"PlayLinkedAudio":true,"PitchOffset":12}'
            [IO.File]::WriteAllText((Join-Path $audioDirectory 'malformed.wav'), 'not a wave container')
            $null = Write-SettingsSample 'wav-malformed-middle' 'Ala \Wav="malformed.wav"\ ma kota' '{"PlayLinkedAudio":true}'
            $codes = [byte[]](0..255) * 8
            $auHeader = [byte[]](46,115,110,100, 0,0,0,32, 0,0,8,0, 0,0,0,1, 0,0,43,17, 0,0,0,1)
            $au = $auHeader + [Text.Encoding]::ASCII.GetBytes('comment!') + $codes
            [IO.File]::WriteAllBytes((Join-Path $audioDirectory 'legacy-mulaw.snd'), $au)
            $au[23] = 2
            [IO.File]::WriteAllBytes((Join-Path $audioDirectory 'legacy-stereo.au'), $au)
            $au[23] = 1
            $au[15] = 3
            [IO.File]::WriteAllBytes((Join-Path $audioDirectory 'legacy-linear.au'), $au)
            foreach ($case in @(@{Name='wave8.wav'; Type='WAVE'; Width=8},
                                 @{Name='swav.spl'; Type='SWAV'; Width=16},
                                 @{Name='alof.alf'; Type='ALOF'; Width=16},
                                 @{Name='sals.als'; Type='SALS'; Width=16},
                                 @{Name='salu.salu'; Type='SALU'; Width=16})) {
                $payload = if ($case.Width -eq 8) {$codes} else {[byte[]](0,0,1,0,1,128,0,16)}
                $writer = [IO.BinaryWriter]::new([IO.File]::Open((Join-Path $audioDirectory $case.Name), 'CreateNew', 'Write'))
                try {
                    $writer.Write([Text.Encoding]::ASCII.GetBytes('RIFF'))
                    if ($case.Type -eq 'ALOF') { $writer.Write([Text.Encoding]::ASCII.GetBytes('    ')) }
                    else { $writer.Write([uint32](36 + $payload.Length)) }
                    $writer.Write([Text.Encoding]::ASCII.GetBytes($case.Type + 'fmt '))
                    $writer.Write([uint32]16)
                    $writer.Write([uint16]1)
                    $writer.Write([uint16]1)
                    $writer.Write([uint32]22050)
                    $writer.Write([uint32](22050 * $case.Width / 8))
                    $writer.Write([uint16]($case.Width / 8))
                    $writer.Write([uint16]$case.Width)
                    $writer.Write([Text.Encoding]::ASCII.GetBytes('data'))
                    $writer.Write([uint32]$payload.Length)
                    $writer.Write([byte[]]$payload)
                }
                finally { $writer.Dispose() }
            }
            foreach ($clip in @('wave8.wav', 'swav.spl', 'alof.alf', 'sals.als', 'salu.salu', 'legacy-mulaw.snd')) {
                $tag = '\Wav="' + $clip + '"\'
                $name = $clip.Split('.')[0]
                $null = Write-SettingsSample "linked-$name-only" $tag '{"PlayLinkedAudio":true}'
                $null = Write-SettingsSample "linked-$name-middle" ('Ala ' + $tag + ' ma kota') '{"PlayLinkedAudio":true}'
            }
            foreach ($clip in @('legacy-stereo.au', 'legacy-linear.au')) {
                $tag = 'Ala \Wav="' + $clip + '"\ ma kota'
                $null = Write-SettingsSample ('linked-' + $clip.Split('.')[0]) $tag '{"PlayLinkedAudio":true}'
            }
            if ($EventProbe) {
                Invoke-EventProbe $EventProbe @($tokenId, 'linked-audio')
            }
            $neutral = Write-SettingsSample 'panel-default' 'Ala ma kota' '{}'
            $boosted = Write-SettingsSample 'panel-boost' 'Ala ma kota' '{"RateBoost":true}'
            $rhythm = Write-SettingsSample 'panel-pause' 'Ala ma kota' '{"WordPause":100}'
            $null = Write-SettingsSample 'legacy-pause-25000' '\pau=25000\ Ala' '{}'
            $null = Write-SettingsSample 'legacy-pause-60000' '\pau=60000\ Ala' '{}'
            $null = Write-SettingsSample 'legacy-pause-99999' '\pau=99999\ Ala' '{}'
            $sentence = Write-SettingsSample 'panel-sentence' 'Ala ma kota. Ola ma psa' '{}'
            $sentencePause = Write-SettingsSample 'panel-sentence-pause' 'Ala ma kota. Ola ma psa' '{"SentencePause":200}'
            $paragraphText = 'Ala ma kota.' + [Environment]::NewLine + [Environment]::NewLine + 'Ola ma psa'
            $paragraph = Write-SettingsSample 'panel-paragraph' $paragraphText '{"Inflection":1}'
            $paragraphPause = Write-SettingsSample 'panel-paragraph-pause' $paragraphText '{"Inflection":1,"ParagraphPause":300}'
            foreach ($case in @(
                @{ Name = 'unicode'; Break = [string][char]0x2029 },
                @{ Name = 'form-feed'; Break = [string][char]12 },
                @{ Name = 'crlf'; Break = "`r`n  `r`n" },
                @{ Name = 'cr'; Break = "`r  `r" },
                @{ Name = 'mixed'; Break = "`r`n `r" },
                @{ Name = 'single'; Break = "`r`n" }
            )) {
                $text = 'Ala ma kota' + $case.Break + 'Ola ma psa'
                $null = Write-SettingsSample "sapi-paragraph-$($case.Name)" $text '{"ParagraphPause":300}'
            }
            if ($EventProbe) {
                Invoke-EventProbe $EventProbe @($tokenId, 'paragraph-skip')
            }
            $flat = Write-SettingsSample 'panel-question-flat' 'Czy mama ma nowego kota?' '{}'
            $rise = Write-SettingsSample 'panel-question-rise' 'Czy mama ma nowego kota?' '{"Inflection":100}'
            $clauseText = 'Kupimy banana, potem pomidora.'
            $null = Write-SettingsSample 'clause-flat' $clauseText '{}'
            $null = Write-SettingsSample 'clause-rise' $clauseText '{"Inflection":100}'
            $null = Write-SettingsSample 'clause-open-flat' 'Gdzie po obiedzie, na spokojnie, poczeka nasza mama?' '{}'
            $null = Write-SettingsSample 'clause-open-fall' 'Gdzie po obiedzie, na spokojnie, poczeka nasza mama?' '{"Inflection":100}'
            $null = Write-SettingsSample 'clause-polar-rise' 'Czy po obiedzie, na spokojnie, poczeka nasza mama?' '{"Inflection":100}'
            $quotedOpen = 'Ola zapyta' + [char]0x0142 + 'a: ' + [char]0x201e + 'Gdzie dzisiaj poczeka nasza mama?' + [char]0x201d
            $quotedPolar = $quotedOpen.Replace('Gdzie', 'Czy')
            $quietPunctuation = '{"UseExternalDictionary":false}'
            $quotedInflection = '{"Inflection":100,"UseExternalDictionary":false}'
            $null = Write-SettingsSample 'clause-quoted-flat' $quotedOpen $quietPunctuation
            $null = Write-SettingsSample 'clause-quoted-open' $quotedOpen $quotedInflection
            $null = Write-SettingsSample 'clause-quoted-polar' $quotedPolar $quotedInflection
            $null = Write-SettingsSample 'clause-colon-alternatives' 'Gdzie poczeka nasza mama: w domu czy w parku?' '{"Inflection":100}'
            $breakFirst = 'Ola ma kota'
            $breakSecond = 'Gdzie dzisiaj poczeka nasza mama?'
            $null = Write-SettingsSample 'clause-break-first' $breakFirst $quotedInflection
            $null = Write-SettingsSample 'clause-break-second' $breakSecond $quotedInflection
            $null = Write-SettingsSample 'clause-break-joined' ($breakFirst + '<silence msec="300"/>' + $breakSecond) $quotedInflection
            $null = Write-SettingsSample 'clause-break-final' ($breakFirst + '<silence msec="300"/>') $quotedInflection
            $null = Write-SettingsSample 'clause-break-zero' 'Gdzie dzisiaj <silence msec="0"/>poczeka nasza mama?' $quotedInflection
            $null = Write-SettingsSample 'clause-inline-break' ($breakFirst + '\Pau=300\' + $breakSecond) $quotedInflection
            $null = Write-SettingsSample 'clause-inline-sample-break' ($breakFirst + '\Pau=-6615\' + $breakSecond) $quotedInflection
            $null = Write-SettingsSample 'clause-inline-zero-break' 'Gdzie dzisiaj\Pau=0\poczeka nasza mama?' $quotedInflection
            $null = Write-SettingsSample 'classic-ringing-long' (('iy' * 2500) + ' i dalej.') '{}'
            foreach ($repeatCount in @(2047, 2048, 2049, 2500, 4000)) {
                $null = Write-SettingsSample "long-ty-$repeatCount" (('ty' * $repeatCount) + ' i dalej.') '{}'
            }
            $longPolishPair = 'Ala ma ' + (('i' + [char]0x0105) * 1750) + ' i dalej.'
            $null = Write-SettingsSample 'long-repetition-precomposed' $longPolishPair '{}'
            $null = Write-SettingsSample 'long-repetition-decomposed' (
                $longPolishPair.Normalize([Text.NormalizationForm]::FormD)) '{}'
            $null = Write-SettingsSample 'long-repetition-emoji' (
                'Ala ma ' + ('ty' * 2500) + [char]::ConvertFromUtf32(0x1f600) + ' i dalej.') '{}'
            $longPair = 'ty' * 2500
            $null = Write-SettingsSample 'tagged-repetition-volume' ('Ala ma \Vol=10000\' + $longPair + ' i dalej.') '{}'
            $null = Write-SettingsSample 'tagged-repetition-reset' ('Ala ma \Vol=10000\' + $longPair + '\Rst\ i dalej.') '{}'
            $null = Write-SettingsSample 'tagged-repetition-pause' ('Ala ma \Pau=300\' + $longPair + ' i dalej.') '{}'
            $null = Write-SettingsSample 'tagged-repetition-pitch' ('Ala ma \Pit=215\' + $longPair + ' i dalej.') '{}'
            $null = Write-SettingsSample 'tagged-repetition-double' (
                'Ala ma \Vol=10000\' + ('ty' * 1800) + ' i ' + ('uo' * 1800) + ' dalej.') '{}'
            $legacySpecialSymbols = -join ([char[]]@(0x201e, 0x2122, 0xa9, 0xae, 0xb1, 0xb5))
            $null = Write-SettingsSample 'rms-ignored-symbols' ('\RmS=1\Ala' + $legacySpecialSymbols + 'ma') '{}'
            $null = Write-SettingsSample 'rms-polish-symbols' '\RmS=1\Ala # & / ma' '{}'
            $null = Write-SettingsSample 'rms-hard-spaces' (
                '\RmS=1\Ala' + [char]0xa0 + 'ma' + [char]0x202f + 'kota') '{}'
            $null = Write-SettingsSample 'rms-pound-toggle' ('\RmS=1\Ala' + [char]0xa3 + '\RmS=0\ma kota.') '{}'
            $null = Write-SettingsSample 'prose-pound' ('Ala' + [char]0xa3 + 'ma') '{}'
            $null = Write-SettingsSample 'prose-hard-space' ('po' + [char]0xa0 + 'kolacji.') '{}'
            $null = Write-SettingsSample 'historical-cr' ("Ola`rOla ma psa.") '{}'
            $null = Write-SettingsSample 'historical-cr-repeat' ("a`r" * 8) '{}'
            $null = Write-SettingsSample 'historical-lf-repeat' ("a`n" * 4) '{}'
            $null = Write-SettingsSample 'historical-cr-numbers' "123`r456" '{}'
            $null = Write-SettingsSample 'historical-vt' ('i' + [char]11 + 'wiem.') '{}'
            $null = Write-SettingsSample 'historical-vt-number' ('2' + [char]11 + '3.') '{}'
            $null = Write-SettingsSample 'historical-unit-separator' ('12' + [char]31 + '34.') '{}'
            $null = Write-SettingsSample 'historical-soft-hyphen' ('po' + [char]0xad + 'kolacji.') '{}'
            $null = Write-SettingsSample 'historical-number-underscore' '10_000 km' '{}'
            $null = Write-SettingsSample 'historical-vowel-number' 'Od A1 do B22.' '{}'
            $null = Write-SettingsSample 'address-dotted-suffix' '99.1.1.1A.' '{}'
            $null = Write-SettingsSample 'address-dotted-port' '99.1.1.1:8080a' '{}'
            $null = Write-SettingsSample 'address-dotted-domain' '99.1.1.1A.pl' '{}'
            $null = Write-SettingsSample 'address-vowel-digit' '1a2@example.pl' '{}'
            $null = Write-SettingsSample 'address-bare-path' 'example.pl/test' '{}'
            $null = Write-SettingsSample 'address-bare-host' 'example.pl' '{}'
            $null = Write-SettingsSample 'address-mail-path' 'mailto:user@example.pl/test' '{}'
            $null = Write-SettingsSample 'address-mail-host' 'mailto:user@example.pl' '{}'
            $null = Write-SettingsSample 'host-label-number' 'example.12.pl' '{}'
            $null = Write-SettingsSample 'host-label-after-suffix' 'example.com.zz1' '{}'
            $null = Write-SettingsSample 'host-label-foreign' ('example.pl' + [char]0xe9) '{}'
            $null = Write-SettingsSample 'host-label-known' 'example.pl' '{}'
            $null = Write-SettingsSample 'address-short-local' 'x@example.pl' '{}'
            $null = Write-SettingsSample 'address-consonant-local' 'przyk@example.pl' '{}'
            $null = Write-SettingsSample 'host-label-vowel-pair' 'example.com.ou2' '{}'
            $null = Write-SettingsSample 'unicode-word-joined' 'synteza.' '{}'
            $null = Write-SettingsSample 'unicode-word-separated' 'syn teza.' '{}'
            $null = Write-SettingsSample 'unicode-word-joiner' ('syn' + [char]0x2060 + 'teza.') '{}'
            $null = Write-SettingsSample 'unicode-zero-width-nonjoiner' ('syn' + [char]0x200c + 'teza.') '{}'
            $null = Write-SettingsSample 'unicode-zero-width-joiner' ('syn' + [char]0x200d + 'teza.') '{}'
            $null = Write-SettingsSample 'unicode-zero-width-space' ('syn' + [char]0x200b + 'teza.') '{}'
            foreach ($mark in @('.', '?', '!?', '?!')) {
                $kind = @{'.'='period'; '?'='question'; '!?'='exclaim-question'; '?!'='question-exclaim'}[$mark]
                $null = Write-SettingsSample "cadence-monosyllable-$kind" "Tak$mark" '{"Inflection":100}'
            }
            $ellipsis = [char]0x2026
            $null = Write-SettingsSample 'ellipsis-flat' "Czy to nasza mama${ellipsis}?" $quietPunctuation
            $null = Write-SettingsSample 'ellipsis-polar' "Czy to nasza mama${ellipsis}?" $quotedInflection
            $null = Write-SettingsSample 'ellipsis-open' "Gdzie to nasza mama${ellipsis}?" $quotedInflection
            $null = Write-SettingsSample 'ellipsis-ascii' 'Czy to nasza mama...?' $quotedInflection
            $null = Write-SettingsSample 'ellipsis-statement' "Czy to nasza mama${ellipsis}" $quotedInflection
            $null = Write-SettingsSample 'ellipsis-mixed' "Czy to nasza mama${ellipsis}!?" $quotedInflection
            $null = Write-SettingsSample 'ellipsis-plain-question' 'Czy to nasza mama?' $quotedInflection
            $null = Write-SettingsSample 'ellipsis-next-sentence' "Czy to nasza mama${ellipsis}? Tak." $quotedInflection
            foreach ($case in @(
                @{ Name = 'question'; Phrase = 'Czy to nasza mama'; Mark = '?' },
                @{ Name = 'open'; Phrase = 'Gdzie czeka nasza mama'; Mark = '?' },
                @{ Name = 'exclamation'; Phrase = 'To nasza mama'; Mark = '!' },
                @{ Name = 'statement'; Phrase = 'To nasza mama'; Mark = '.' }
            )) {
                $phrase = $case.Phrase
                $mark = $case.Mark
                $name = $case.Name
                $null = Write-SettingsSample "separate-terminal-$name-reference" "$phrase$mark" $quotedInflection
                $null = Write-SettingsSample "separate-terminal-$name-bookmark" "$phrase<bookmark mark=`"81`"/>$mark" $quotedInflection
                $null = Write-SettingsSample "separate-terminal-$name-rate" "<rate absspeed=`"0`">$phrase</rate>$mark" $quotedInflection
            }
            foreach ($strength in @(0, 50, 100)) {
                $cadenceSettings = '{"Inflection":' + $strength + ',"UseExternalDictionary":false}'
                $null = Write-SettingsSample "cadence-continuity-$strength-full" 'Czy to nasz dom?' $cadenceSettings
                $null = Write-SettingsSample "cadence-continuity-$strength-bookmark" 'Czy to nasz <bookmark mark="81"/>dom?' $cadenceSettings
                $null = Write-SettingsSample "cadence-continuity-$strength-multiple" '<rate absspeed="0">Czy to </rate>nasz <bookmark mark="81"/>dom?' $cadenceSettings
                $null = Write-SettingsSample "cadence-continuity-$strength-pause" 'Czy to nasz<silence msec="300"/>dom?' $cadenceSettings
                $null = Write-SettingsSample "cadence-unmarked-$strength-full" 'To stary dom' $cadenceSettings
                $null = Write-SettingsSample "cadence-unmarked-$strength-bookmark" 'To stary <bookmark mark="81"/>dom' $cadenceSettings
                $null = Write-SettingsSample "cadence-unmarked-$strength-multiple" '<rate absspeed="0">To </rate>stary <bookmark mark="81"/>dom' $cadenceSettings
            }
            $questionTail = 'naprawde zostanie z nami nasza mama?'
            $openLongQuestion = 'Gdzie ' + ('teraz mamy ochote bardzo spokojnie rozmawiac ' * 8) + $questionTail
            $yesNoLongQuestion = 'Czy ' + ('teraz mamy ochote bardzo spokojnie rozmawiac ' * 8) + $questionTail
            $null = Write-SettingsSample 'panel-long-open-flat' $openLongQuestion '{}'
            $null = Write-SettingsSample 'panel-long-open-fall' $openLongQuestion '{"Inflection":100}'
            $null = Write-SettingsSample 'panel-long-yes-no-rise' $yesNoLongQuestion '{"Inflection":100}'
            $openXmlQuestion = '<rate absspeed="-2">Gdzie teraz</rate> zostanie z nami nasza mama?'
            $null = Write-SettingsSample 'panel-xml-open-flat' $openXmlQuestion '{}'
            $null = Write-SettingsSample 'panel-xml-open-fall' $openXmlQuestion '{"Inflection":100}'
            $null = Write-SettingsSample 'panel-xml-with-bookmark' 'Gdzie teraz <bookmark mark="81"/>zostanie z nami nasza mama?' '{"Inflection":100}'
            $null = Write-SettingsSample 'panel-xml-next-question' 'Gdzie teraz <bookmark mark="81"/>zostanie z nami nasza mama? <rate absspeed="0">Czy zostanie z nami nasza mama?</rate>' '{"Inflection":100}'
            $null = Write-SettingsSample 'panel-xml-preposition-open' 'Z <bookmark mark="81"/>kim rozmawia nasza mama?' '{"Inflection":100}'
            $null = Write-SettingsSample 'panel-xml-preposition-yes-no' 'W tym domu naprawde mieszka nasza mama?' '{"Inflection":100}'
            $null = Write-SettingsSample 'interrogative-case' 'Na <rate absspeed="0">czym siedzi nasza mama?</rate>' '{"Inflection":100}'
            $null = Write-SettingsSample 'interrogative-possession' 'Czyja to mama?' '{"Inflection":100}'
            $null = Write-SettingsSample 'interrogative-route' ('Kt' + [char]0xf3 + 'r' + [char]0x119 + 'dy wraca nasza mama?') '{"Inflection":100}'
            $null = Write-SettingsSample 'interrogative-polar' 'No i czy czeka nasza mama?' '{"Inflection":100}'
            $null = Write-SettingsSample 'interrogative-clause-open' 'Skoro wraca, gdzie poczeka nasza mama?' '{"Inflection":100}'
            $null = Write-SettingsSample 'interrogative-clause-polar' 'Kiedy dojedzie<bookmark mark="81"/>, czy poczeka nasza mama?' '{"Inflection":100}'
            $null = Write-SettingsSample 'interrogative-clause-indirect' 'Czy wiesz, gdzie poczeka nasza mama?' '{"Inflection":100}'
            $null = Write-SettingsSample 'interrogative-clause-trailing' 'Kiedy poczeka nasza mama, skoro wraca mama?' '{"Inflection":100}'
            $null = Write-SettingsSample 'interrogative-preface-apology' 'Przepraszam, gdzie poczeka nasza mama?' '{"Inflection":100}'
            $null = Write-SettingsSample 'interrogative-preface-address' 'Olu, gdzie poczeka nasza mama?' '{"Inflection":100}'
            $null = Write-SettingsSample 'interrogative-preface-split' 'W takim <bookmark mark="81"/>razie<bookmark mark="82"/>, gdzie poczeka nasza mama?' '{"Inflection":100}'
            $null = Write-SettingsSample 'interrogative-preface-closed' 'Przepraszam, czy poczeka nasza mama?' '{"Inflection":100}'
            $null = Write-SettingsSample 'interrogative-preface-embedded' 'Powiesz mi, gdzie poczeka nasza mama?' '{"Inflection":100}'
            $choiceQuestion = 'Przyjdzie Ania czy nasza mama?'
            foreach ($strength in @(0, 50, 100)) {
                $choiceSettings = '{"Inflection":' + $strength + ',"UseExternalDictionary":false}'
                $null = Write-SettingsSample "choice-direct-$strength" $choiceQuestion $choiceSettings
            }
            $null = Write-SettingsSample 'choice-split' 'Przyjdzie Ania <bookmark mark="81"/>czy nasza mama?' $choiceSettings
            $null = Write-SettingsSample 'choice-comma' 'Czy przyjdzie Ania, czy nasza mama?' $choiceSettings
            $null = Write-SettingsSample 'choice-embedded' 'Czy wiesz, czy poczeka nasza mama?' $choiceSettings
            $null = Write-SettingsSample 'choice-polar' 'Przyjdzie Ania albo nasza mama?' $choiceSettings
            $prompt = 'Sp' + [char]0xf3 + 'jrz jeszcze raz'
            $null = Write-SettingsSample 'choice-prompt' ($prompt + ', czy to nasza mama?') $choiceSettings
            $null = Write-SettingsSample 'choice-prompt-split' ($prompt + '<bookmark mark="81"/>,<bookmark mark="82"/> czy to nasza mama?') $choiceSettings
            $null = Write-SettingsSample 'choice-prompt-with-options' ($prompt + ', Ania czy nasza mama?') $choiceSettings
            $null = Write-SettingsSample 'choice-new-after-colon' 'Ola czeka: czy to nasza mama?' $choiceSettings
            foreach ($strength in @(0, 100)) {
                $prefaceSettings = '{"Inflection":' + $strength + '}'
                $null = Write-SettingsSample "preface-open-$strength" 'Mimo deszczu, gdzie poczeka nasza mama?' $prefaceSettings
                $null = Write-SettingsSample "preface-open-split-$strength" 'Mimo deszczu,<bookmark mark="81"/> gdzie poczeka nasza mama?' $prefaceSettings
                $null = Write-SettingsSample "preface-polar-$strength" 'Mimo deszczu, czy poczeka nasza mama?' $prefaceSettings
                $null = Write-SettingsSample "preface-choice-$strength" 'Czy poczeka tata, czy nasza mama?' $prefaceSettings
                $null = Write-SettingsSample "preface-embedded-$strength" 'Czy wiesz, gdzie poczeka nasza mama?' $prefaceSettings
                $participle = 'Jad' + [char]0x105 + 'c przez miasto,'
                $null = Write-SettingsSample "preface-participle-open-$strength" ($participle + ' gdzie poczeka nasza mama?') $prefaceSettings
                $null = Write-SettingsSample "preface-participle-split-$strength" ($participle + '<bookmark mark="81"/> gdzie poczeka nasza mama?') $prefaceSettings
                $null = Write-SettingsSample "preface-participle-polar-$strength" ($participle + ' czy poczeka nasza mama?') $prefaceSettings
                $dependent = 'Wiedz' + [char]0x105 + 'c, gdzie poczeka nasza mama?'
                $null = Write-SettingsSample "preface-participle-dependent-$strength" $dependent $prefaceSettings
                $sitting = 'Siedz' + [char]0x105 + 'c na ' + [char]0x142 + 'awce, '
                $closed = 'Zamkn' + [char]0x105 + 'wszy drzwi, '
                $null = Write-SettingsSample "preface-sitting-open-$strength" ($sitting + 'gdzie poczeka nasza mama?') $prefaceSettings
                $null = Write-SettingsSample "preface-sitting-polar-$strength" ($sitting + 'czy poczeka nasza mama?') $prefaceSettings
                $null = Write-SettingsSample "preface-closed-open-$strength" ($closed + '<bookmark mark="81"/>gdzie poczeka nasza mama?') $prefaceSettings
            }
            $null = Write-SettingsSample 'choice-new-after-semicolon-split' 'Ola czeka<bookmark mark="81"/>;<bookmark mark="82"/> czy to nasza mama?' $choiceSettings
            $null = Write-SettingsSample 'choice-options-after-colon' 'Ola pyta: Ania czy nasza mama?' $choiceSettings
            foreach ($strength in @(0, 50, 100)) {
                $boundarySettings = '{"Inflection":' + $strength + ',"UseExternalDictionary":false}'
                $null = Write-SettingsSample "question-clause-polar-$strength" ('Gdzie by' + [char]0x142 + 'a Ola: czy to nasza mama?') $boundarySettings
                $null = Write-SettingsSample "question-clause-open-$strength" 'Czy przyjdzie Ola<bookmark mark="81"/>;<bookmark mark="82"/> gdzie poczeka nasza mama?' $boundarySettings
            }
            $number = Write-SettingsSample 'panel-number' '9876' '{}'
            $digits = Write-SettingsSample 'panel-digits' '9876' '{"ReadDigits":true}'
            $groupedDecimal = '1' + [char]0xa0 + '234,56'
            $narrowDecimal = '1' + [char]0x202f + '234,56'
            $null = Write-SettingsSample 'decimal-group' $groupedDecimal '{}'
            $null = Write-SettingsSample 'decimal-narrow-group' $narrowDecimal '{}'
            $null = Write-SettingsSample 'decimal-ungrouped' '1234,56' '{}'
            $null = Write-SettingsSample 'decimal-group-after-buffer' (($numberPrefix + 'mama ') + $narrowDecimal + ' koniec') '{}'
            $null = Write-SettingsSample 'decimal-group-tail' '1234,56 koniec' '{}'
            $null = Write-SettingsSample 'decimal-group-digits' $narrowDecimal '{"ReadDigits":true}'
            $null = Write-SettingsSample 'decimal-ungrouped-digits' '1234,56' '{"ReadDigits":true}'
            $null = Write-SettingsSample 'decimal-leading' '0002,05' '{}'
            $null = Write-SettingsSample 'decimal-signed-leading' '-001,05' '{}'
            $null = Write-SettingsSample 'decimal-long' '2,098765432101234567890001. Ala.' '{}'
            $null = Write-SettingsSample 'decimal-long-last-zero' '2,098765432101234567890000. Ala.' '{}'
            $null = Write-SettingsSample 'decimal-following-sentence' 'Ala.' '{}'
            $dottedComma = Write-SettingsSample 'decimal-dotted-comma' '2.50, Ala.' '{}'
            $dottedSpace = Write-SettingsSample 'decimal-dotted-space' '2.50 Ala.' '{}'
            if ((Get-FileHash -LiteralPath $dottedComma.FullName).Hash -ne
                    (Get-FileHash -LiteralPath $dottedSpace.FullName).Hash) {
                throw 'A comma immediately after a dotted decimal added an unexpected pause.'
            }
            $dottedTime = Write-SettingsSample 'decimal-dotted-time' '1.5:03 Ala.' '{}'
            $dottedTimeWritten = Write-SettingsSample 'decimal-dotted-time-written' '1.5:03 Ala.' '{"Times":"Written"}'
            if ((Get-FileHash -LiteralPath $dottedTime.FullName).Hash -eq
                    (Get-FileHash -LiteralPath $dottedTimeWritten.FullName).Hash) {
                throw 'The clock mode did not reach a time value after a decimal point.'
            }
            $null = Write-SettingsSample 'numeric-dot-list' '1., 2., 3.' '{}'
            $null = Write-SettingsSample 'numeric-dot-list-symbols' '1., 2., 3.' '{"ReadPunctuation":true}'
            $null = Write-SettingsSample 'numeric-dot-brackets' '(1.) Kot' '{"ReadPunctuation":true}'
            $null = Write-SettingsSample 'numeric-dot-date' '1.2.) Kat' '{}'
            $null = Write-SettingsSample 'numeric-temperature' ('5 ' + [char]0x2103) '{}'
            $null = Write-SettingsSample 'numeric-temperature-expanded' ('5 ' + [char]0xb0 + 'C') '{}'
            $null = Write-SettingsSample 'numeric-times' ('2' + [char]0xd7 + '4') '{}'
            $null = Write-SettingsSample 'numeric-times-spaced' ('2 ' + [char]0xd7 + ' 4') '{}'
            $ringText = 'iyiyiyiyiyiyiyiyiy'
            $ringing = Write-SettingsSample 'classic-ringing-iy' $ringText '{}'
            $spokenIy = Write-SettingsSample 'classic-ringing-iy-off' $ringText '{"ClassicRinging":false}'
            $null = Write-SettingsSample 'classic-ringing-yi' 'yiyiyiyiyiyiyiyiyi' '{}'
            $null = Write-SettingsSample 'classic-ringing-yi-off' 'yiyiyiyiyiyiyiyiyi' '{"ClassicRinging":false}'
            foreach ($addressCase in @(
                @{ Name = 'address'; Text = 'iyiyiy@example.pl' },
                @{ Name = 'address-uppercase'; Text = 'IYIYIYIY@example.pl' },
                @{ Name = 'address-path'; Text = 'example.pl/iyiy' }
            )) {
                $ringAddress = Write-SettingsSample "classic-ringing-$($addressCase.Name)" $addressCase.Text '{}'
                $spokenAddress = Write-SettingsSample "classic-ringing-$($addressCase.Name)-off" $addressCase.Text '{"ClassicRinging":false}'
                if ((Get-FileHash -LiteralPath $ringAddress.FullName).Hash -ne
                        (Get-FileHash -LiteralPath $spokenAddress.FullName).Hash) {
                    throw "The classic ringing setting changed $($addressCase.Text)."
                }
            }
            $repeatText = 'tytytytytytytytyty'
            $count = Write-SettingsSample 'panel-repetition-count' $repeatText '{}'
            $literal = Write-SettingsSample 'panel-repetition-literal' $repeatText '{"CountRepetitions":false}'
            $ordinary = Write-SettingsSample 'panel-repetition-ordinary' $repeatText '{"Repetitions":"Ordinary","CountRepetitions":false}'
            $null = Write-SettingsSample 'panel-repetition-ordinary-lowercase' 'aaaa' '{"Repetitions":"Ordinary"}'
            $null = Write-SettingsSample 'panel-repetition-ordinary-uppercase' 'AAAA' '{"Repetitions":"Ordinary"}'
            $null = Write-SettingsSample 'repeated-vertical-bar' '|a|a|a|a' '{}'
            $null = Write-SettingsSample 'repeated-hard-space' (('a' + [char]0xa0) * 4 + 'koniec.') '{}'
            $null = Write-SettingsSample 'repeated-dotted-digits' '5.11111111 i dalej.' '{}'
            $clock = Write-SettingsSample 'panel-clock' '14:45' '{}'
            $clockWritten = Write-SettingsSample 'panel-clock-written' '14:45' '{"Times":"Written"}'
            $date = Write-SettingsSample 'panel-date' '17.10.2026' '{}'
            $dateWritten = Write-SettingsSample 'panel-date-written' '17.10.2026' '{"Dates":"Written"}'
            $separated = Write-SettingsSample 'panel-separated' 'Ala ma kota' '{"SeparateWords":true}'
            $rhythmReset = Write-SettingsSample 'panel-rhythm-reset' '\Rst\ Ala ma kota' '{"SeparateWords":true}'
            $fluentControl = Write-SettingsSample 'panel-rhythm-rmw' '\RmW=0\ Ala ma kota' '{"SeparateWords":true}'
            foreach ($sample in @($rhythmReset, $fluentControl)) {
                if ((Get-FileHash -LiteralPath $sample.FullName).Hash -ne (Get-FileHash -LiteralPath $neutral.FullName).Hash) {
                    throw 'A historical rhythm control did not restore fluent speech.'
                }
            }
            $spaces = Write-SettingsSample 'panel-spoken-spaces' 'Ala ma kota' '{"SpeakSpaces":true}'
            $null = Write-SettingsSample 'panel-emoticons-off' ':-)' '{"ReadEmoticons":false}'
            $null = Write-SettingsSample 'panel-emoticons-on' 'Ala :-) Ola' '{"ReadEmoticons":true}'
            $punctuation = '{"ReadPunctuation":true}'
            $null = Write-SettingsSample 'panel-punctuation-dot' '.' $punctuation
            $null = Write-SettingsSample 'panel-punctuation-comma' ',' $punctuation
            $null = Write-SettingsSample 'panel-punctuation-middle' 'Ala? Ola' $punctuation
            $null = Write-SettingsSample 'panel-punctuation-final' 'Ala?' $punctuation
            $null = Write-SettingsSample 'panel-punctuation-number' '12,34' $punctuation
            $null = Write-SettingsSample 'panel-punctuation-default' 'Ala, ma kota.' '{}'
            $null = Write-SettingsSample 'panel-punctuation-enabled' 'Ala, ma kota.' $punctuation
            $null = Write-SettingsSample 'panel-accent-hyphen' 'nie-ma' '{}'
            $null = Write-SettingsSample 'panel-accent-spaced-hyphen' 'nie - ma' '{}'
            $null = Write-SettingsSample 'panel-accent-apostrophe' "nie'ma" '{}'
            $null = Write-SettingsSample 'panel-accent-typographic' ('nie' + [char]0x2019 + 'ma') '{}'
            $null = Write-SettingsSample 'panel-accent-spaced-semicolon' 'nie ; ma' '{}'
            $null = Write-SettingsSample 'panel-accent-unspoken-slashes' 'a/a/a' '{"UseExternalDictionary":false}'
            $word = 'id' + [char]0x119
            $nasalOff = Write-SettingsSample 'panel-nasal-off' $word '{}'
            $nasalOn = Write-SettingsSample 'panel-nasal-on' $word '{"FullNasalVowels":true}'
            $nasalControl = Write-SettingsSample 'panel-nasal-pro' ('\Pro=0\' + $word) '{}'
            $nasalReset = Write-SettingsSample 'panel-nasal-reset' ('\Rst\' + $word) '{"FullNasalVowels":true}'
            if ((Get-FileHash -LiteralPath $nasalControl.FullName).Hash -ne (Get-FileHash -LiteralPath $nasalOn.FullName).Hash) {
                throw 'The historical Pro control did not preserve the nasal vowel.'
            }
            if ((Get-FileHash -LiteralPath $nasalReset.FullName).Hash -ne (Get-FileHash -LiteralPath $nasalOff.FullName).Hash) {
                throw 'The historical Rst control did not restore the default nasal pronunciation.'
            }
            $abbr = Write-SettingsSample 'panel-abbr-on' 'Ala W ma' '{}'
            $abbrOff = Write-SettingsSample 'panel-abbr-off' 'Ala W ma' '{"SpellAbbreviations":false}'
            $contextualOff = Write-SettingsSample 'panel-context-abbr-off' 'Ala W ma' '{"ContextualAbbreviations":false}'
            $abbrPrefix = 'ABC ' + ('mama ' * 78)
            $null = Write-SettingsSample 'long-context-abbr' ($abbrPrefix + ' W maju i Z domu.') '{}'
            $null = Write-SettingsSample 'long-context-abbr-hyphen' ($abbrPrefix + '- W maju i Z domu.') '{}'
            $null = Write-SettingsSample 'long-context-abbr-stop' ($abbrPrefix + '. W maju i Z domu.') '{}'
            $null = Write-SettingsSample 'long-context-abbr-disabled' ($abbrPrefix + ' W maju i Z domu.') '{"ContextualAbbreviations":false}'
            $dictionaryOn = Write-SettingsSample 'panel-dictionary-on' 'np. itp. itd.' '{}'
            $dictionaryOff = Write-SettingsSample 'panel-dictionary-off' 'np. itp. itd.' '{"UseExternalDictionary":false}'
            $quietQuestion = Write-SettingsSample 'panel-dictionary-off-question' 'Ala? W szkole.' $quietPunctuation
            $quietStatement = Write-SettingsSample 'panel-dictionary-off-statement' 'Ala. W szkole.' $quietPunctuation
            $quietExclamation = Write-SettingsSample 'panel-dictionary-off-exclamation' 'Ala! W szkole.' $quietPunctuation
            $namedQuestion = Write-SettingsSample 'panel-dictionary-off-question-named' 'Ala? W szkole.' `
                '{"UseExternalDictionary":false,"ReadPunctuation":true}'
            $unstatedHash = (Get-FileHash -LiteralPath $quietStatement.FullName).Hash
            foreach ($sample in @($quietQuestion, $quietExclamation)) {
                if ((Get-FileHash -LiteralPath $sample.FullName).Hash -ne $unstatedHash) {
                    throw 'Sentence punctuation did not reset the abbreviation context with the dictionary disabled.'
                }
            }
            if ($namedQuestion.Length -le $quietQuestion.Length) {
                throw 'SpVoice did not read the built-in question-mark name with the dictionary disabled.'
            }
            $builtinSigns = '{"UseExternalDictionary":false,"ReadPunctuation":true}'
            $null = Write-SettingsSample 'panel-dictionary-off-named-apostrophe' "Ala'Ola" $builtinSigns
            $null = Write-SettingsSample 'panel-dictionary-off-named-backslash' 'Ala\Ola' $builtinSigns
            $null = Write-SettingsSample 'panel-dictionary-off-number-apostrophe' "12' Ola" $quietPunctuation
            $null = Write-SettingsSample 'panel-dictionary-on-number-apostrophe' "12' Ola" '{}'
            $null = Write-SettingsSample 'panel-dictionary-off-underscore' '1_234' $quietPunctuation
            $null = Write-SettingsSample 'panel-dictionary-off-number-angle' '12< Ola' $quietPunctuation 16
            $null = Write-SettingsSample 'panel-dictionary-on-number-typographic-apostrophe' `
                ('12' + [char]0x2018 + ' Ola') '{}'
            $null = Write-SettingsSample 'panel-dictionary-on-number-vertical-bar' '12| Ola' $punctuation
            $url = 'https://example.pl/a'
            $address = Write-SettingsSample 'panel-address-on' $url '{}'
            $addressOff = Write-SettingsSample 'panel-address-off' $url '{"RecognizeAddresses":false}'
            $null = Write-SettingsSample 'address-path-close' ($url + ') Kot.') '{}'
            $null = Write-SettingsSample 'address-path-plain' ($url + ' Kot.') '{}'
            $null = Write-SettingsSample 'address-host-close' 'https://example.pl) Kot.' '{}'
            $null = Write-SettingsSample 'address-host-fragment' 'https://example.pl#tekst koniec.' '{}'
            $null = Write-SettingsSample 'address-path-fragment' 'https://example.pl/a#tekst koniec.' '{}'
            $null = Write-SettingsSample 'address-path-before-fragment' 'https://example.pl/a koniec.' '{}'
            $null = Write-SettingsSample 'address-mail-adjacent' 'Uwaga!adres@example.pl. Ola.' '{}'
            $null = Write-SettingsSample 'address-mail-numbered' 'Ala (123@example.pl) Kot.' '{}'
            $null = Write-SettingsSample 'address-mail-empty-field' 'ala:@example.pl' '{}'
            $null = Write-SettingsSample 'address-mail-no-field' 'ala@example.pl' '{}'
            $null = Write-SettingsSample 'address-mail-digit-field' 'ala:ha2lo@example.pl' '{}'
            $null = Write-SettingsSample 'address-mail-mark-field' 'ala:haslo!@example.pl' '{}'
            $null = Write-SettingsSample 'address-mail-escape' 'ala%20ola@example.pl koniec.' '{}'
            $null = Write-SettingsSample 'address-mail-invalid-escape' 'ala%2Zola@example.pl koniec.' '{}'
            $null = Write-SettingsSample 'address-mail-local-parentheses' 'ala(kot)@example.pl koniec.' '{}'
            $pitch = Write-SettingsSample 'panel-pitch' 'Ala ma kota' '{"PitchOffset":5}'
            foreach ($mode in @('neutral', 'raised')) {
                $sibilantSettings = if ($mode -eq 'raised') { '{"PitchOffset":8}' } else { '{}' }
                foreach ($specimen in @(@{ Name = 's'; Text = '\Alf=(s)\' }, @{ Name = 'sz'; Text = '\Alf=(sz)\' },
                    @{ Name = 'mixed'; Text = ('Sze' + [char]0x15b + [char]0x107 + ' szczeni' + [char]0x105 + 't szura szczotk' + [char]0x105 + '.') })) {
                    $null = Write-SettingsSample "voiced-pitch-$($specimen.Name)-$mode" $specimen.Text $sibilantSettings
                }
            }
            $palatalPhrase = ([char]0x106 + 'ma leci do ' + [char]0x15b + 'wiat' + [char]0x142 + 'a.')
            foreach ($mode in @('neutral', 'lowest', 'raised', 'highest', 'fast-neutral', 'fast-highest')) {
                $pitchOffset = switch -Wildcard ($mode) { '*highest' { 16 }; 'lowest' { -12 }; 'raised' { 8 }; default { 0 } }
                $rateOffset = if ($mode -like 'fast-*') { 5 } else { 0 }
                $palatalSettings = '{"PitchOffset":' + $pitchOffset + ',"RateOffset":' + $rateOffset + '}'
                foreach ($specimen in @(@{ Name = 'si'; Text = '\Alf=(si)\' }, @{ Name = 'ci'; Text = '\Alf=(ci)\' },
                    @{ Name = 'phrase'; Text = $palatalPhrase }, @{ Name = 'vowels'; Text = '\Alf=(a a a a a a)\' },
                    @{ Name = 'c'; Text = '\Alf=(c)\' }, @{ Name = 's'; Text = '\Alf=(s)\' },
                    @{ Name = 'sz'; Text = '\Alf=(sz)\' }, @{ Name = 'cz'; Text = '\Alf=(cz)\' })) {
                    $null = Write-SettingsSample "palatal-$($specimen.Name)-$mode" $specimen.Text $palatalSettings
                }
            }
            $null = Write-SettingsSample 'historic-mark-number-ellipsis' ('5' + [char]0x2026 + ' dom') '{}'
            $null = Write-SettingsSample 'historic-mark-number-parens' '5() dom' '{}'
            $null = Write-SettingsSample 'historic-mark-silent-quotes' ('Ala' + [char]0xab + [char]0xbb + ' dom') '{}'
            foreach ($noise in @('h', 'hi', 'ch')) {
                $null = Write-SettingsSample "cadence-noise-$noise" ('\Alf=(' + $noise + ')\') '{}'
            }
            foreach ($strength in @(0, 50, 100)) {
                $contour = '{"Inflection":' + $strength + '}'
                $null = Write-SettingsSample "cadence-noise-h-$strength" 'Hala?' $contour
                $null = Write-SettingsSample "cadence-noise-hi-$strength" 'Hiena?' $contour
                $null = Write-SettingsSample "cadence-noise-ch-$strength" 'Ucho?' $contour
            }
            foreach ($strength in @(0, 100)) {
                $contour = '{"Inflection":' + $strength + '}'
                $dash = [char]0x2014
                $null = Write-SettingsSample "clause-dash-polar-$strength" "Ola czeka $dash czy to nasza mama?" $contour
                $null = Write-SettingsSample "clause-dash-open-$strength" "Ola czeka $dash gdzie poczeka nasza mama?" $contour
                $null = Write-SettingsSample "clause-dash-aside-$strength" (
                    "Gdzie $dash tak my" + [char]0x15b + 'l' + [char]0x119 + " $dash poczeka nasza mama?") $contour
                $null = Write-SettingsSample "dialogue-dash-polar-$strength" "$dash Ola czeka $dash czy to nasza mama?" $contour
                $null = Write-SettingsSample "dialogue-dash-aside-$strength" (
                    "$dash Gdzie $dash tak my" + [char]0x15b + 'l' + [char]0x119 + " $dash poczeka nasza mama?") $contour
                $null = Write-SettingsSample "line-dialogue-polar-$strength" (
                    "Wszyscy czekali`r`n$dash Ola czeka $dash czy to nasza mama?") $contour
                $null = Write-SettingsSample "line-dialogue-aside-$strength" (
                    "Wszyscy czekali`n$dash Gdzie $dash tak my" + [char]0x15b + 'l' + [char]0x119 +
                    " $dash poczeka nasza mama?") $contour
            }
            $pitchSweepText = 'Mama ma nowego kota. Ola znowu uczy sie polskiej wymowy.'
            $pitchFloor = Write-SettingsSample 'pitch-floor' $pitchSweepText '{"PitchOffset":-12}'
            $pitchCenter = Write-SettingsSample 'pitch-center' $pitchSweepText '{}'
            $pitchCeiling = Write-SettingsSample 'pitch-ceiling' $pitchSweepText '{"PitchOffset":16}'
            foreach ($offset in @(-6, 4, 7, 12)) {
                $null = Write-SettingsSample "pitch-step-$offset" $pitchSweepText ('{"PitchOffset":' + $offset + '}')
            }
            if ($pitchFloor.Length -ne $pitchCenter.Length -or $pitchCenter.Length -ne $pitchCeiling.Length) {
                throw 'SAPI changed utterance duration across the legacy pitch range.'
            }
            $rate = Write-SettingsSample 'panel-rate' 'Ala ma kota' '{"RateOffset":5}'
            $volume = Write-SettingsSample 'panel-volume' 'Ala ma kota' '{"Volume":20}'
            $invalid = Write-SettingsSample 'panel-invalid' 'Ala ma kota' '{"Inflection":150}'
            if ([Math]::Abs(($neutral.Length - 46) / ($boosted.Length - 46) - 1.7) -gt 0.02) {
                throw 'SAPI did not apply the control panel rate boost.'
            }
            if ($rhythm.Length - $neutral.Length -ne 8820) {
                throw 'SAPI did not apply the control panel word pauses.'
            }
            if ($sentencePause.Length - $sentence.Length -ne 8820 -or
                $paragraphPause.Length - $paragraph.Length -ne 13230) {
                throw 'SAPI did not apply the control panel sentence or paragraph pauses.'
            }
            if ($pitch.Length -ne $neutral.Length -or $rate.Length -ge $neutral.Length -or
                $volume.Length -ne $neutral.Length -or $spaces.Length -le $neutral.Length) {
                throw 'SAPI did not apply the control panel pitch, rate, volume or spoken spaces.'
            }
            $pairs = @(
                @{ Name = 'inflection'; Original = $flat; Changed = $rise },
                @{ Name = 'digits'; Original = $number; Changed = $digits },
                @{ Name = 'repetitions'; Original = $count; Changed = $literal },
                @{ Name = 'ordinary versus counted repetitions'; Original = $count; Changed = $ordinary },
                @{ Name = 'ordinary versus individually spoken repetitions'; Original = $literal; Changed = $ordinary },
                @{ Name = 'classic ringing'; Original = $ringing; Changed = $spokenIy },
                @{ Name = 'clock'; Original = $clock; Changed = $clockWritten },
                @{ Name = 'date'; Original = $date; Changed = $dateWritten },
                @{ Name = 'word rhythm'; Original = $neutral; Changed = $separated },
                @{ Name = 'nasal vowels'; Original = $nasalOff; Changed = $nasalOn },
                @{ Name = 'abbreviations'; Original = $abbr; Changed = $abbrOff },
                @{ Name = 'contextual abbreviations'; Original = $abbr; Changed = $contextualOff },
                @{ Name = 'pronunciation dictionary'; Original = $dictionaryOn; Changed = $dictionaryOff },
                @{ Name = 'addresses'; Original = $address; Changed = $addressOff },
                @{ Name = 'pitch'; Original = $neutral; Changed = $pitch },
                @{ Name = 'volume'; Original = $neutral; Changed = $volume }
            )
            foreach ($pair in $pairs) {
                if ((Get-FileHash -LiteralPath $pair.Original.FullName).Hash -eq
                    (Get-FileHash -LiteralPath $pair.Changed.FullName).Hash) {
                    throw "SAPI did not apply the control panel $($pair.Name) setting."
                }
            }
            if ((Get-FileHash $neutral.FullName).Hash -ne (Get-FileHash $invalid.FullName).Hash) {
                throw 'SAPI did not fall back to default settings for an invalid value.'
            }
            Write-Host "[$Architecture] Live reload and audio assertions for control panel settings: OK"
        }
        finally {
            if (Test-Path -LiteralPath $settingsPath) { Remove-Item -LiteralPath $settingsPath }
            if (Test-Path -LiteralPath $audioDirectory -PathType Container) {
                foreach ($name in @('mono-22050.wav','mono-11025.wav','stereo-22050.wav','malformed.wav',
                                    'wave8.wav','swav.spl','alof.alf','sals.als','salu.salu',
                                    'legacy-mulaw.snd','legacy-stereo.au','legacy-linear.au')) {
                    $recording = Join-Path $audioDirectory $name
                    if (Test-Path -LiteralPath $recording -PathType Leaf) { Remove-Item -LiteralPath $recording }
                }
                if (Test-Path -LiteralPath $audioDirectory -PathType Container) { [IO.Directory]::Delete($audioDirectory) }
            }
        }
    }

    Write-Host "[$Architecture] Rate independent: slow=$($slow.Length), fast=$($fast.Length) bytes"
    Write-Host "[$Architecture] Pitch independent: equal duration ($($low.Length) bytes), different audio hashes"
    Write-Host "SAPI.SpVoice $Architecture smoke test: OK"
}
finally {
    try {
        foreach ($object in @($stream, $voice, $token)) {
            if ($object -and [Runtime.InteropServices.Marshal]::IsComObject($object)) {
                try { [void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($object) }
                catch { Write-Warning $_.Exception.Message }
            }
        }
    }
    finally {
        try {
            if ($createdToken) { $registry.DeleteSubKeyTree($tokenKey, $false) }
        }
        finally {
            if ($createdClass) { $registry.DeleteSubKeyTree($classKey, $false) }
            $registry.Dispose()
        }
    }
}
