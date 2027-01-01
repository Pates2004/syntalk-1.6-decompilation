[CmdletBinding(DefaultParameterSetName = 'Setup')]
param(
    [Parameter(Mandatory, ParameterSetName = 'Setup')][string]$InstallerDirectory,
    [Parameter(ParameterSetName = 'Setup')][string]$NativeProbeDirectory,
    [Parameter(Mandatory, ParameterSetName = 'Probe')][ValidateSet('x86', 'x64')][string]$ProbeArchitecture,
    [Parameter(Mandatory)][string]$ResultsDirectory
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$results = [IO.Path]::GetFullPath($ResultsDirectory)
if ($PSCmdlet.ParameterSetName -eq 'Probe') {
    $actual = if ([IntPtr]::Size -eq 8) { 'x64' } else { 'x86' }
    if ($actual -ne $ProbeArchitecture) { throw "Probe requires a $ProbeArchitecture process." }
    $voiceName = "Neurosoft SynTalk SAPI 5 $actual"
    $voice = New-Object -ComObject SAPI.SpVoice
    try {
        $tokens = $voice.GetVoices("Name=$voiceName", '')
        if ($tokens.Count -ne 1) { throw "Expected one installed voice named $voiceName." }
        $voice.Voice = $tokens.Item(0)
        if ($voice.Voice.Id -notlike "HKEY_LOCAL_MACHINE\*\SynTalkSapi5$actual") {
            throw "Unexpected voice token: $($voice.Voice.Id)"
        }
        foreach ($sample in @(
            @{ Name = 'neutral'; Rate = 0; Pitch = 0 },
            @{ Name = 'fast'; Rate = 8; Pitch = 0 },
            @{ Name = 'raised'; Rate = 0; Pitch = 8 }
        )) {
            $stream = New-Object -ComObject SAPI.SpFileStream
            try {
                $path = Join-Path $results "$actual-$($sample.Name).wav"
                $stream.Format.Type = 22
                $stream.Open($path, 3, $false)
                $voice.AudioOutputStream = $stream
                $voice.Rate = $sample.Rate
                $xml = '<pitch middle="{0}">Mama ma kota. Ola ma psa.</pitch>' -f $sample.Pitch
                [void]$voice.Speak($xml, 8)
                $stream.Close()
            }
            finally { [void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($stream) }
        }
        Write-Output "$actual SpVoice enumerated HKLM, synthesized speech and independently adjusted speed and pitch."
    }
    finally { [void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($voice) }
    return
}

$principal = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
if ([IntPtr]::Size -ne 8 -or -not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw 'Run this installation test from elevated 64-bit PowerShell in a disposable Windows instance.'
}

$installers = (Get-Item -LiteralPath $InstallerDirectory).FullName
$base = 'SOFTWARE\Microsoft\Speech\Voices\Tokens'
$clsid = '{D5A5A8B1-3B18-46E7-8BF3-59FE39F7C5CB}'
$inproc = "SOFTWARE\Classes\CLSID\$clsid\InprocServer32"
$uninstallRoot = 'SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall'
$windowsPowerShell = 'WindowsPowerShell\v1.0\powershell.exe'
$platforms = [ordered]@{
    x64 = @{
        View = [Microsoft.Win32.RegistryView]::Registry64
        AppId = '{8F365DB3-6F2B-46AA-A263-0404B553472D}_is1'
        ComHost = 'Syntalk.Sapi5Engine.comhost.dll'
        Shell = Join-Path $env:WINDIR "System32\$windowsPowerShell"
    }
    x86 = @{
        View = [Microsoft.Win32.RegistryView]::Registry32
        AppId = '{39D94DFE-B297-4418-A7BA-60A6274B2B65}_is1'
        ComHost = 'Syntalk.Sapi5Engine.x86.comhost.dll'
        Shell = Join-Path $env:WINDIR "SysWOW64\$windowsPowerShell"
    }
}

function Read-Registration($Hive, $View, [string]$Path, [string[]]$Names = @('')) {
    $root = [Microsoft.Win32.RegistryKey]::OpenBaseKey($Hive, $View)
    try {
        $key = $root.OpenSubKey($Path)
        if ($null -eq $key) { return $null }
        try {
            $values = @{}
            foreach ($name in $Names) { $values[$name] = $key.GetValue($name) }
            return $values
        }
        finally { $key.Dispose() }
    }
    finally { $root.Dispose() }
}

function Get-MachineRegistration($View, [string]$Path, [string[]]$Names = @('')) {
    Read-Registration ([Microsoft.Win32.RegistryHive]::LocalMachine) $View $Path $Names
}

function Confirm-Absent([string]$Architecture) {
    $platform = $platforms[$Architecture]
    foreach ($path in @("$base\SynTalkSapi5$Architecture", $inproc, "$uninstallRoot\$($platform.AppId)")) {
        if ($null -ne (Get-MachineRegistration $platform.View $path)) { throw "Unexpected installed key: $path" }
    }
}

function Get-InstalledDirectory([string]$Architecture) {
    $platform = $platforms[$Architecture]
    $token = Get-MachineRegistration $platform.View "$base\SynTalkSapi5$Architecture" @('CLSID', '415')
    $registration = Get-MachineRegistration $platform.View $inproc
    $uninstall = Get-MachineRegistration $platform.View "$uninstallRoot\$($platform.AppId)" @('InstallLocation', 'DisplayVersion')
    if ($null -eq $token -or $null -eq $registration -or $null -eq $uninstall -or
            $token['CLSID'] -ne $clsid -or $token['415'] -ne "Neurosoft SynTalk SAPI 5 $Architecture" -or
            -not $uninstall['InstallLocation'] -or -not $uninstall['DisplayVersion']) {
        throw "Incomplete $Architecture registration."
    }
    $dir = [IO.Path]::GetFullPath($uninstall['InstallLocation']).TrimEnd('\')
    $com = Join-Path $dir "$Architecture\$($platform.ComHost)"
    if ($registration[''] -ne $com -or -not (Test-Path -LiteralPath $com -PathType Leaf)) {
        throw "Incorrect $Architecture COM registration: $($registration[''])"
    }
    foreach ($relative in @("$Architecture\SynTalkNative.dll", "$Architecture\SynTalkSonic.dll",
            'Common\runtime\client.exp', 'Settings\Audio', 'Panel\Syntalk.ControlPanel.exe')) {
        if (-not (Test-Path -LiteralPath (Join-Path $dir $relative))) { throw "Missing $Architecture file: $relative" }
    }
    $opposite = if ($Architecture -eq 'x64') { 'x86' } else { 'x64' }
    if ($null -ne (Get-MachineRegistration $platforms[$opposite].View "$base\SynTalkSapi5$Architecture")) {
        throw "The $Architecture voice leaked into the $opposite voice registry view."
    }
    $programs = [Environment]::GetFolderPath([Environment+SpecialFolder]::CommonPrograms)
    $shortcut = Join-Path $programs "SynTalk SAPI 5 Settings $Architecture.lnk"
    $shell = New-Object -ComObject WScript.Shell
    try {
        if (-not (Test-Path -LiteralPath $shortcut -PathType Leaf) -or
                $shell.CreateShortcut($shortcut).TargetPath -ne (Join-Path $dir 'Panel\Syntalk.ControlPanel.exe')) {
            throw "The $Architecture panel shortcut is missing or points elsewhere."
        }
    }
    finally { [void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($shell) }
    Write-Host "$Architecture version $($uninstall['DisplayVersion']) registered at $dir"
    return $dir
}

function Start-Setup([string]$File, [string]$Log, [string[]]$Options) {
    if (-not (Test-Path -LiteralPath $File -PathType Leaf)) { throw "Program missing: $File" }
    $arguments = @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', "/LOG=`"$Log`"") + $Options
    $process = Start-Process -FilePath $File -ArgumentList $arguments -WindowStyle Hidden -Wait -PassThru
    if ($process.ExitCode -ne 0) { throw "$File returned $($process.ExitCode). See $Log." }
}

function Invoke-InstalledVoice([string]$Architecture, [string]$Run) {
    $platform = $platforms[$Architecture]
    $folder = Join-Path $results $Run
    New-Item -ItemType Directory -Force -Path $folder | Out-Null
    $stdout = Join-Path $results "$Run-$Architecture-stdout.log"
    $stderr = Join-Path $results "$Run-$Architecture-stderr.log"
    $arguments = @('-NoProfile', '-File', ('"{0}"' -f $PSCommandPath), '-ProbeArchitecture', $Architecture,
        '-ResultsDirectory', ('"{0}"' -f $folder))
    $probeFile = $platform.Shell
    if ($NativeProbeDirectory) {
        $probeFile = Join-Path $NativeProbeDirectory "ProbeInstalledVoice-$Architecture.exe"
        if (-not (Test-Path -LiteralPath $probeFile -PathType Leaf)) { throw "Probe missing: $probeFile" }
        $arguments = @(('"{0}"' -f $folder))
    }
    $start = @{
        FilePath = $probeFile
        ArgumentList = $arguments
        WindowStyle = 'Hidden'
        Wait = $true
        PassThru = $true
        RedirectStandardOutput = $stdout
        RedirectStandardError = $stderr
    }
    $process = Start-Process @start
    Get-Content -LiteralPath $stdout
    if ($process.ExitCode -ne 0) {
        Get-Content -LiteralPath $stderr
        throw "Installed $Architecture voice failed the $Run probe with exit code $($process.ExitCode)."
    }
    $neutral = Get-Item -LiteralPath (Join-Path $folder "$Architecture-neutral.wav")
    $fast = Get-Item -LiteralPath (Join-Path $folder "$Architecture-fast.wav")
    $raised = Get-Item -LiteralPath (Join-Path $folder "$Architecture-raised.wav")
    if ($neutral.Length -lt 10000 -or $fast.Length -ge $neutral.Length * 0.75 -or
            $raised.Length -ne $neutral.Length -or
            (Get-FileHash -LiteralPath $neutral.FullName).Hash -eq (Get-FileHash -LiteralPath $raised.FullName).Hash) {
        throw "$Architecture did not produce the expected neutral, faster and higher-pitched audio."
    }
}

foreach ($arch in $platforms.Keys) {
    Confirm-Absent $arch
    $package = Join-Path $installers "SynTalk-SAPI5-$arch-Setup.exe"
    if (-not (Test-Path -LiteralPath $package -PathType Leaf)) { throw "Installer missing: $package" }
}
New-Item -ItemType Directory -Path $results | Out-Null
foreach ($arch in $platforms.Keys) {
    $package = Join-Path $installers "SynTalk-SAPI5-$arch-Setup.exe"
    Write-Output "$arch SHA-256 $((Get-FileHash -LiteralPath $package).Hash)"
    Start-Setup $package (Join-Path $results "install-$arch.log") @('/LANG=english')
    [void](Get-InstalledDirectory $arch)
}

foreach ($arch in $platforms.Keys) { Invoke-InstalledVoice $arch 'both-installed' }
foreach ($sample in 'neutral', 'fast', 'raised') {
    $x86 = Join-Path $results "both-installed\x86-$sample.wav"
    $x64 = Join-Path $results "both-installed\x64-$sample.wav"
    if ((Get-FileHash -LiteralPath $x86).Hash -ne (Get-FileHash -LiteralPath $x64).Hash) {
        throw "Installed voices produced different $sample audio."
    }
}

foreach ($arch in 'x86', 'x64') {
    $directory = Get-InstalledDirectory $arch
    $uninstallers = @(Get-ChildItem -LiteralPath $directory -File -Filter 'unins*.exe')
    if ($uninstallers.Count -ne 1) { throw "Expected one uninstaller for $arch." }
    Start-Setup $uninstallers[0].FullName (Join-Path $results "uninstall-$arch.log") @()
    Confirm-Absent $arch
    $programs = [Environment]::GetFolderPath([Environment+SpecialFolder]::CommonPrograms)
    if (Test-Path -LiteralPath (Join-Path $programs "SynTalk SAPI 5 Settings $arch.lnk")) {
        throw "$arch panel shortcut survived uninstall."
    }
    if ($arch -eq 'x86') {
        [void](Get-InstalledDirectory 'x64')
        Invoke-InstalledVoice 'x64' 'after-x86-uninstall'
        foreach ($sample in 'neutral', 'fast', 'raised') {
            $original = Join-Path $results "both-installed\x64-$sample.wav"
            $surviving = Join-Path $results "after-x86-uninstall\x64-$sample.wav"
            if ((Get-FileHash -LiteralPath $original).Hash -ne (Get-FileHash -LiteralPath $surviving).Hash) {
                throw "Removing x86 changed the remaining x64 voice."
            }
        }
    }
}
Write-Output 'Both installers, side-by-side SAPI operation and both uninstallers passed.'
