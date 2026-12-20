# Run against a local game folder after letting the startup logo finish.
param(
    [Parameter(Mandatory=$true)][string]$GameFolder,
    [switch]$Stock
)
$ErrorActionPreference = 'Stop'
$folder = (Resolve-Path -LiteralPath $GameFolder).Path
$log = Get-Content -LiteralPath "$folder\logs\fifast2.log" -Raw
if ($log -notmatch 'D3D12 adapter') { throw 'Game renderer did not start' }
if ($Stock) {
    if ($log -match 'Movie mod: .*eabign\.mp4') { throw 'Unexpected EA BIG override' }
    Write-Host 'No EA BIG override selected.'
    return
}
$list = Get-Content -LiteralPath "$folder\mods\active.txt"
$winner = foreach ($entry in $list) {
    if (!$entry.Trim() -or $entry.StartsWith('#')) { continue }
    $file = Join-Path "$folder\mods" "$($entry.TrimEnd())\data\movies\eabign.mp4"
    if (Test-Path -LiteralPath $file -PathType Leaf) { $file; break }
}
if (!$winner -or !$log.Contains("Movie mod: $winner")) { throw 'Unexpected movie mod selection' }
if ($log -notmatch 'Movie mod: 1080p ready' -or $log -notmatch 'released after frame 156, 157 uploads') {
    throw 'Expected all 157 frames. Check for a skip or a late frame.'
}
Write-Host "Verified EA BIG playback from $winner"
