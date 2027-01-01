[CmdletBinding()]
param(
    [ValidateRange(-10, 10)] [int]$Rate = 0,
    [ValidateRange(-10, 10)] [int]$Pitch = 0,
    [string]$Text = 'To jest test glosu SynTalk w standardzie SAPI piec.',
    [string]$Output = (Join-Path (Get-Location).Path 'SynTalk-test.wav')
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$architecture = if ([IntPtr]::Size -eq 8) { 'x64' } else { 'x86' }
$voiceName = "Neurosoft SynTalk SAPI 5 $architecture"
$outputPath = [IO.Path]::GetFullPath($Output)
$parent = Split-Path -Parent $outputPath
if (-not (Test-Path -LiteralPath $parent -PathType Container)) {
    New-Item -ItemType Directory -Path $parent -Force | Out-Null
}

$voice = $stream = $null
try {
    $voice = New-Object -ComObject SAPI.SpVoice
    $voices = $voice.GetVoices("Name=$voiceName", '')
    if ($voices.Count -lt 1) { throw "The $voiceName voice is not installed." }
    $voice.Voice = $voices.Item(0)
    $voice.Rate = $Rate
    $stream = New-Object -ComObject SAPI.SpFileStream
    $stream.Format.Type = 22
    $stream.Open($outputPath, 3, $false)
    $voice.AudioOutputStream = $stream
    $escapedText = [Security.SecurityElement]::Escape($Text)
    $xml = "<pitch middle=`"$Pitch`">$escapedText</pitch>"
    [void]$voice.Speak($xml, 8)
    $stream.Close()
    Write-Host "Created with $voiceName`: $outputPath"
    Write-Host "Rate: $Rate, pitch: $Pitch"
}
finally {
    if ($stream) {
        try { $stream.Close() } catch {}
        [Runtime.InteropServices.Marshal]::FinalReleaseComObject($stream) | Out-Null
    }
    if ($voice) { [Runtime.InteropServices.Marshal]::FinalReleaseComObject($voice) | Out-Null }
}
