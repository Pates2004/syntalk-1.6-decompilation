param([Parameter(Mandatory)][string]$PayloadPath)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot '..\project_materials.ps1')
$workspace = Join-ProjectMaterialPath (Split-Path -Parent $PSScriptRoot) 'Workspace\sonic'
$revision = 'b93885dcb70aae50c6f76b0fe4e0868f029a077e'
$files = @{
    'sonic.c' = '4A21D8086F844E3E68CB4F85961623A69D35DA8CA93CF6EA704CCD125E64EAF5'
    'sonic.h' = 'A2FC087B68C25141E2FB7AB56E71B111BEE79CF311FCC850D492EB574C0EEFFE'
    'LICENSE' = 'CFC7749B96F63BD31C3C42B5C471BF756814053E847C10F3EB003417BC523D30'
}
New-Item -ItemType Directory -Path $workspace -Force | Out-Null
foreach ($name in $files.Keys) {
    $path = Join-Path $workspace $name
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
        $download = "$path.download"
        Invoke-WebRequest -UseBasicParsing -Uri "https://raw.githubusercontent.com/waywardgeek/sonic/$revision/$name" -OutFile $download
        if ((Get-FileHash -LiteralPath $download).Hash -ne $files[$name]) { throw "Invalid Sonic checksum: $name" }
        Move-Item -LiteralPath $download -Destination $path
    }
    if ((Get-FileHash -LiteralPath $path).Hash -ne $files[$name]) { throw "Invalid Sonic checksum: $name" }
}

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$install = if (Test-Path -LiteralPath $vswhere -PathType Leaf) {
    & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath |
        Select-Object -First 1
}
if (-not $install) { $install = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\2022\BuildTools' }
$patchPath = Join-Path $PSScriptRoot 'SonicResampler.h'
$upstream = [IO.File]::ReadAllText((Join-Path $workspace 'sonic.c')).Replace("`r`n", "`n")
$patch = [IO.File]::ReadAllText($patchPath).Replace("`r`n", "`n")
# The project resampler replaces the upstream coefficient table and interpolation.
foreach ($section in @(
    '(?s)/\* The number of points to use in the sinc FIR filter.*?(?=/\* These functions allocate)',
    '(?s)/\* Approximate the sinc function times a Hann window.*?(?=/\* Change the rate\.)'
)) {
    if ([regex]::Matches($upstream, $section).Count -ne 1) {
        throw "Unexpected Sonic interpolation source: $section"
    }
    $upstream = [regex]::Replace($upstream, $section, '')
}
$changes = [ordered]@{
    'struct sonicStreamStruct {' = "$patch`nstruct sonicStreamStruct {`n  SyntalkResampler resampler;`n  int resampleHistory;"
    '  int remainingSamples = stream->numInputSamples;' = @'
  int remainingSamples = stream->numInputSamples;
  int pendingPitchSamples = stream->numPitchSamples - stream->resampleHistory;
'@
    '(remainingSamples / speed + stream->numPitchSamples) / rate' =
        '(remainingSamples / speed + pendingPitchSamples) / rate'
    '  stream->numInputSamples += 2 * maxRequired;' =
        '  updateNumInputSamples(stream, 2 * maxRequired);'
    '  /* Empty input and pitch buffers */' = @'
  /* Reset the interpolation origin before the next utterance. */
  stream->resampleHistory = 0;
  stream->oldRatePosition = 0;
  stream->newRatePosition = 0;
  /* Empty input and pitch buffers */
'@
    '  if (!moveNewSamplesToPitchBuffer(stream, originalNumOutputSamples)) {' = @'
  if (!stream->resampleHistory) {
    /* The FIR window is centered after its first tap. Supply the missing
       samples before the start of speech so the first center is at time zero. */
    int history = SYNTALK_RESAMPLE_HISTORY;
    if (history > stream->pitchBufferSize) return 0;
    memset(stream->pitchBuffer, 0, history * numChannels * sizeof(short));
    stream->numPitchSamples = history;
    stream->resampleHistory = history;
  }
  if (!moveNewSamplesToPitchBuffer(stream, originalNumOutputSamples)) {
'@
    '  int N = SINC_FILTER_POINTS;' = '  const int N = SYNTALK_RESAMPLE_TAPS;'
    '/* Change the rate.  Interpolate with a sinc FIR filter using a Hann window. */' =
        '/* Change the rate using the project resampler. */'
    '  /* Leave at least N pitch sample in the buffer */' = @'
  syntalkPrepareResampler(&stream->resampler, oldSampleRate, newSampleRate);
  /* Leave at least N pitch samples in the buffer. */
'@
    '        *out++ = interpolate(stream, in, oldSampleRate, newSampleRate);' = @'
        const int fraction = stream->newRatePosition * oldSampleRate - stream->oldRatePosition * newSampleRate;
        *out++ = syntalkResample(&stream->resampler, in, numChannels, fraction * SYNTALK_RESAMPLE_PHASES);
'@
}
foreach ($change in $changes.GetEnumerator()) {
    if ([regex]::Matches($upstream, [regex]::Escape($change.Key)).Count -ne 1) {
        throw "Unexpected Sonic resampler source at: $($change.Key)"
    }
    $upstream = $upstream.Replace($change.Key, $change.Value)
}
$source = Join-Path $workspace 'sonic-syntalk.c'
$voicedPitch = [IO.File]::ReadAllText((Join-Path $PSScriptRoot 'SonicVoicedPitch.h'))
[IO.File]::WriteAllText($source, $upstream + "`n" + $voicedPitch)
$exports = Join-Path $PSScriptRoot 'Sonic.def'
foreach ($architecture in @('x86','x64')) {
    $setup = if ($architecture -eq 'x86') { 'vcvars32.bat' } else { 'vcvars64.bat' }
    $vcvars = Join-Path $install "VC\Auxiliary\Build\$setup"
    if (-not (Test-Path -LiteralPath $vcvars -PathType Leaf)) { throw "Visual C++ $architecture tools are required." }
    $out = Join-Path $PayloadPath $architecture
    $obj = Join-Path $workspace "sonic-$architecture.obj"
    $importLib = Join-Path $workspace "sonic-$architecture.lib"
    $dll = Join-Path $out 'SynTalkSonic.dll'
    $command = '"{0}" >nul && cl.exe /nologo /TC /O2 /MT /LD /Fo:"{1}" /Fe:"{2}" "{3}" /link /DEF:"{4}" /IMPLIB:"{5}"' -f $vcvars,$obj,$dll,$source,$exports,$importLib
    & cmd.exe /d /c $command
    if ($LASTEXITCODE -ne 0) { throw "Sonic build failed on $architecture." }
    Copy-Item -LiteralPath (Join-Path $workspace 'LICENSE') -Destination (Join-Path $out 'Sonic-LICENSE.txt') -Force
}
