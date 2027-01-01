[CmdletBinding()]
param([string]$EventProbeDirectory)

. (Join-Path $PSScriptRoot '..\project_materials.ps1')

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

if ([IntPtr]::Size -ne 8) { throw 'Run the combined test from 64-bit PowerShell.' }

$test = Join-Path $PSScriptRoot 'SmokeTest-Sapi5.ps1'
$x64 = if ($EventProbeDirectory) { Join-Path $EventProbeDirectory 'x64.exe' } else { '' }
$x86 = if ($EventProbeDirectory) { Join-Path $EventProbeDirectory 'x32.exe' } else { '' }
& $test -Architecture x64 -EventProbe $x64

$powershell32 = Join-Path $env:WINDIR 'SysWOW64\WindowsPowerShell\v1.0\powershell.exe'
$arguments = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $test, '-Architecture', 'x86')
if ($x86) { $arguments += @('-EventProbe', $x86) }
& $powershell32 @arguments
if ($LASTEXITCODE -ne 0) { throw "The x86 SAPI test failed with exit code $LASTEXITCODE." }

Write-Host 'Both SAPI 5 architectures passed.'
