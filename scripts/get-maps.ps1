# Downloads espmaps map data onto an SD card (Windows 10/11).
#
#   powershell -ExecutionPolicy Bypass -File get-maps.ps1 E:            everything (about 30 GB)
#   powershell -ExecutionPolicy Bypass -File get-maps.ps1 E: dc,md,va   only some states
#
# Safe to run again: finished files are skipped, partial ones resume.
param(
    [Parameter(Mandatory = $true)][string]$Sd,
    [string]$States = "all"
)
$ErrorActionPreference = "Stop"
$Repo = if ($env:ESPMAPS_REPO) { $env:ESPMAPS_REPO } else { "HandyFox/espmaps" }
if ($Sd.Length -eq 2 -and $Sd.EndsWith(":")) { $Sd = "$Sd\" }
if (-not (Test-Path $Sd)) { Write-Host "SD card folder $Sd not found"; exit 1 }
$Root = Join-Path $Sd "espmaps"
foreach ($d in "maps", "search", "route", "user") { New-Item -ItemType Directory -Force -Path (Join-Path $Root $d) | Out-Null }

$Tag = $env:ESPMAPS_TAG
if (-not $Tag) {
    $rels = Invoke-RestMethod "https://api.github.com/repos/$Repo/releases?per_page=50"
    $Tag = ($rels | Where-Object { $_.tag_name -like "data-*" -and -not $_.draft } | Select-Object -First 1).tag_name
}
if (-not $Tag) { Write-Host "No map data release found in $Repo"; exit 1 }
Write-Host "Map data release: $Tag"
$Base = "https://github.com/$Repo/releases/download/$Tag"
$Manifest = Join-Path $Root "manifest.tsv"
curl.exe -sSfL -o $Manifest "$Base/manifest.tsv"
if ($LASTEXITCODE -ne 0) { Write-Host "Could not download the manifest"; exit 1 }

$want = $States.ToLower().Split(",") | ForEach-Object { $_.Trim() }
$total = 0; $count = 0; $failed = 0
foreach ($line in Get-Content $Manifest) {
    if (-not $line) { continue }
    $f = $line.Split("`t")
    $path = $f[0]; $asset = $f[1]; $size = [int64]$f[2]; $sum = $f[3]
    if ($States -ne "all") {
        $national = $path -like "route/*" -or $path -like "maps/world.pmtiles*" -or $path -like "search/us-areas.emsx*"
        $st = [System.IO.Path]::GetFileName($path).Substring(0, 2)
        if (-not $national -and -not ($want -contains $st)) { continue }
    }
    $dest = Join-Path $Root ($path -replace "/", "\")
    $count++; $total += $size
    if ((Test-Path $dest) -and ((Get-Item $dest).Length -eq $size)) { Write-Host "ok        $path"; continue }
    Write-Host ("download  {0} ({1} MB)" -f $path, [int]($size / 1MB))
    curl.exe -sSfL --retry 5 -C - -o $dest "$Base/$asset"
    if ($LASTEXITCODE -ne 0) { curl.exe -sSfL --retry 5 -o $dest "$Base/$asset" }
    $h = (Get-FileHash -Algorithm SHA256 $dest).Hash.ToLower()
    if ($h -ne $sum) { Write-Host "CHECKSUM MISMATCH: $path (run the script again)"; Remove-Item $dest; $failed++ }
}
Write-Host ""
Write-Host ("{0} files, {1:N1} GB in {2}" -f $count, ($total / 1GB), $Root)
if ($failed -eq 0) { Write-Host "Done. Put the card in the device." } else { Write-Host "$failed files failed; run the script again."; exit 1 }
