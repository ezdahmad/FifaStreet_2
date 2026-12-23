# Run against a local game folder after the logo, or after both clips with -Intro.
param(
    [Parameter(Mandatory=$true)][string]$GameFolder,
    [switch]$Stock,
    [switch]$Intro
)
$ErrorActionPreference = 'Stop'
$folder = (Resolve-Path -LiteralPath $GameFolder).Path
$log = Get-Content -LiteralPath "$folder\logs\fifast2.log" -Raw -Encoding UTF8
if ($log -notmatch 'D3D12 adapter') { throw 'Game renderer did not start' }
if ($Stock) {
    if ($Intro -and $log -match 'Movie mod: .*intron\.mp4') { throw 'Unexpected intro override' }
    if ($log -match 'Movie mod: .*eabign\.mp4') { throw 'Unexpected EA BIG override' }
    Write-Host 'No EA BIG override selected.'
    return
}
$list = Get-Content -LiteralPath "$folder\mods\active.txt" -Encoding UTF8
$winner = foreach ($entry in $list) {
    if (!$entry.Trim() -or $entry.StartsWith('#')) { continue }
    $file = Join-Path "$folder\mods" "$($entry.TrimEnd())\data\movies\eabign.mp4"
    if (Test-Path -LiteralPath $file -PathType Leaf) { $file; break }
}
if (!$winner -or !$log.Contains("Movie mod: $winner")) { throw 'Unexpected movie mod selection' }
if ($log -notmatch 'Movie mod: FFmpeg decoded first 1080p frame' -or $log -notmatch 'released after frame 156, 157 uploads') {
    throw 'Expected all 157 frames. Check for a skip or a late frame.'
}
Write-Host "Verified EA BIG playback from $winner"

if ($Intro) {
    $introPath = foreach ($entry in $list) {
        if (!$entry.Trim() -or $entry.StartsWith('#')) { continue }
        $file = Join-Path "$folder\mods" "$($entry.TrimEnd())\data\movies\intron.mp4"
        if (Test-Path -LiteralPath $file -PathType Leaf) { $file; break }
    }
    if (!$introPath) { throw 'No enabled intro replacement' }
    $logoEnd = $log.IndexOf('released after frame 156, 157 uploads')
    $ready = $log.IndexOf('Movie mod: FFmpeg decoded first 1080p frame', $logoEnd)
    $start = $log.IndexOf("Movie mod: $introPath", $logoEnd)
    if ($ready -lt 0 -or $start -lt $ready) { throw 'Intro was not ready before playback' }
    $end = $log.IndexOf('Movie mod: released after frame', $start)
    if ($end -lt 0 -or !$log.Substring($end).StartsWith('Movie mod: released after frame 1799, 1800 uploads')) {
        throw 'Expected all 1800 intro frames'
    }
    Write-Host "Verified intro preloading and 1800 uploads from $introPath"
}
