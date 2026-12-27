param([Parameter(Mandatory=$true)][string]$GameFolder)
$ErrorActionPreference = 'Stop'
$folder = (Resolve-Path -LiteralPath $GameFolder).Path
function Check-Value($condition, $message) {
    if (!$condition) { throw $message }
}
$log = Get-Content -LiteralPath "$folder\logs\compile.log" -Raw
Check-Value ($log -match 'Remade: compiling 96 MiB heap and logical XFN coordinates') 'Missing Remade compiler log'
$id = (Get-Content -LiteralPath "$folder\FIFAStreet2.build-id" -Raw).Trim().Split(' ')
Check-Value ($id.Length -eq 3) 'Unexpected build identity'
Check-Value ($id[0] -eq (Get-FileHash -LiteralPath "$folder\FIFAStreet2.exe" -Algorithm SHA256).Hash) 'Runtime changed'
Check-Value ($id[1] -eq '9c59ced6a2e361ba7130bb0dbfdb9106026574d5') 'Unexpected Xbox image'
Check-Value ($id[2] -eq (Get-FileHash -LiteralPath "$folder\FIFAStreet2.dll" -Algorithm SHA256).Hash) 'Generated code changed'
$running = Select-String -LiteralPath "$folder\logs\fifast2.log" -Pattern 'memory: pool KiB request 163840' -Quiet
Check-Value $running 'No 160 MiB heap request in current game log'
Write-Host 'FIFA Street 2 Remade verified the standalone build identity and 160 MiB heap.'
