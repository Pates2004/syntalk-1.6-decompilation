param([Parameter(Mandatory)][string]$Destination)

$ErrorActionPreference = 'Stop'
$encoding = [Text.Encoding]::GetEncoding(1250, [Text.EncoderFallback]::ExceptionFallback,
    [Text.DecoderFallback]::ExceptionFallback)
$source = Join-Path $PSScriptRoot '..\Syntalk.Native\polish-dictionary.txt'
$utf8 = [Text.UTF8Encoding]::new($false, $true)
if (Test-Path -LiteralPath $source -PathType Leaf) {
    $text = [IO.File]::ReadAllText($source, $utf8)
} else {
    $original = Join-Path $PSScriptRoot '..\Syntalk.LegacyHost\runtime\client.exp'
    $overrides = [IO.File]::ReadAllLines((Join-Path $PSScriptRoot 'polish-overrides.txt'), $utf8)
    $changes = [Collections.Generic.Dictionary[string,string]]::new([StringComparer]::Ordinal)
    $spelling = [Collections.Generic.List[string]]::new()
    foreach ($line in $overrides) {
        if (!$line) { continue }
        $key, $reading = $line -split '\t', 2
        if ($reading -eq '@literuj') { $spelling.Add($line) }
        else { $changes.Add($key, $reading) }
    }

    $words = [Collections.Generic.List[string]]::new()
    $polish = '^(bezinteresown|bud\u017Cet|jab\u0142ko$|klien|marz|przemarz|SynTalk|tak\u017Ce$|tarzan|zamarz|zintegrow|zintegruj|zmarz)'
    $abbreviations = '^(cdn\.|kHz|km|np\.|pkt\.|pt\.|r\.|str\.|tab\.|tj\.|tzn\.|tzw\.|ul\.|WIG)$'
    foreach ($line in [IO.File]::ReadAllLines($original, $encoding)) {
        if ($line -notmatch '^(\S+)[ \t]+(.+)$') { continue }
        $key = $Matches[1]
        $reading = $Matches[2].TrimEnd()
        if ($key -ceq 'e' -or ($key.Length -gt 1 -and $key -cnotmatch $polish -and $key -cnotmatch $abbreviations)) {
            continue
        }
        if ($changes.ContainsKey($key)) { $reading = $changes[$key] }
        $words.Add("$key`t$reading")
        if ($key -ceq [char]0xB1) {
            foreach ($symbol in [string][char]0xD7,[string][char]0xF7) { $words.Add("$symbol`t$($changes[$symbol])") }
        }
    }
    $words.Add('')
    $words.AddRange($spelling)
    $text = ($words -join "`r`n") + "`r`n"
}
[IO.File]::WriteAllText($Destination, $text, $encoding)
