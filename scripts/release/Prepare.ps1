param([string]$InputDll = (Join-Path $PSScriptRoot 'FIFAStreet2.dll'))
$ErrorActionPreference = 'Stop'
$targetHash = '2eeae9b89faeed8d903a61f649ffa590c4b69e45ca7364dca5f0fda3af14a21c'
$stockHash = 'd8d9c2cdc2e932e53a1729c660367cf90ce95f3e9db2e150ddb65b47f3bf5be5'
function Get-RemadeHash([byte[]]$Bytes) {
    $sha = [Security.Cryptography.SHA256]::Create()
    try { return [BitConverter]::ToString($sha.ComputeHash($Bytes)).Replace('-', '') }
    finally { $sha.Dispose() }
}
if (!(Test-Path -LiteralPath $InputDll -PathType Leaf)) {
    throw 'Copy your v1.0.19 FIFAStreet2.dll beside Prepare.cmd first.'
}
$bytes = [IO.File]::ReadAllBytes((Resolve-Path -LiteralPath $InputDll).Path)
$hash = Get-RemadeHash $bytes
if ($hash -notin @($stockHash, $targetHash,
    '3514e6c53adfb40d163d34714325b013e99b3140835b7ef8546af71ed0da85e1',
    '5d16b49cf4dde174b1eae2179fb53d5f498dea20d30ac68bd813b19f632e0235')) {
    throw 'Unrecognized DLL. Use a compatible v1.0.19 file.'
}
if ($hash -eq $stockHash) {
    $hex = [BitConverter]::ToString($bytes).Replace('-', '')
    $pattern = '448D427C468B0407448987F85B3400448D4278468B0407448987FC5B3400'
    $index = $hex.IndexOf($pattern, [StringComparison]::Ordinal)
    if ($index -lt 0 -or $index % 2) { throw 'Font check failed.' }
    $bytes[$index / 2 + 3] = 0x40
    $bytes[$index / 2 + 18] = 0x44
}
[BitConverter]::GetBytes([int](96 * 1MB)).CopyTo($bytes, 0x5f4c0f)
if ((Get-RemadeHash $bytes) -ne $targetHash) { throw 'Output verification failed.' }
$folder = Join-Path $PSScriptRoot 'Ready'
if (Test-Path -LiteralPath $folder) { throw 'Ready already exists. Move it before preparing another pair.' }
$exe = Join-Path $PSScriptRoot 'FIFAStreet2.exe'
if (!(Test-Path -LiteralPath $exe)) { throw 'Extract the whole ZIP first.' }
New-Item -ItemType Directory -Path $folder | Out-Null
Copy-Item -LiteralPath $exe -Destination $folder
$dll = Join-Path $folder 'FIFAStreet2.dll'
[IO.File]::WriteAllBytes($dll, $bytes)
(Get-Item -LiteralPath $dll).LastWriteTimeUtc = (Get-Item -LiteralPath $exe).LastWriteTimeUtc.AddSeconds(5)
Write-Host 'Verified. Copy both files from Ready to your separate v1.0.19 game folder.'
