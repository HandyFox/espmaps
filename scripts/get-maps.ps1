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

$rels = Invoke-RestMethod "https://api.github.com/repos/$Repo/releases?per_page=50"
$dataTags = @($rels | Where-Object { $_.tag_name -like "data-*" -and -not $_.draft } | ForEach-Object { $_.tag_name })
$Tag = if ($env:ESPMAPS_TAG) { $env:ESPMAPS_TAG } else { $dataTags | Select-Object -First 1 }
if (-not $Tag) { Write-Host "No map data release found in $Repo"; exit 1 }
Write-Host "Map data release: $Tag"
$Base = "https://github.com/$Repo/releases/download/$Tag"
$Manifest = Join-Path $Root "manifest.tsv"
curl.exe -sSfL -o $Manifest "$Base/manifest.tsv"
if ($LASTEXITCODE -ne 0) { Write-Host "Could not download the manifest"; exit 1 }
# Every file with the release it comes from. A release without maps, search
# or routing (e.g. a routing-only update) takes that folder from the newest
# release that has it.
$files = @()
foreach ($line in Get-Content $Manifest) { if ($line) { $files += ,@($line, $Base) } }
foreach ($folder in "maps", "search", "route") {
    if ($files | Where-Object { $_[0] -like "$folder/*" }) { continue }
    foreach ($t in $dataTags) {
        if ($t -eq $Tag) { continue }
        $tmp = Join-Path $Root "manifest-other.tsv"
        curl.exe -sSfL -o $tmp "https://github.com/$Repo/releases/download/$t/manifest.tsv"
        if ($LASTEXITCODE -ne 0) { continue }
        $lines = @(Get-Content $tmp | Where-Object { $_ -like "$folder/*" })
        Remove-Item $tmp
        if ($lines.Count -gt 0) {
            Write-Host "$folder from release: $t"
            foreach ($l in $lines) { $files += ,@($l, "https://github.com/$Repo/releases/download/$t") }
            break
        }
    }
}

$want = $States.ToLower().Split(",") | ForEach-Object { $_.Trim() }
# Files verified by checksum, so a rerun (or a newer release with files of
# the same size) never keeps stale data.
$Verified = Join-Path $Root ".verified.tsv"
if (-not (Test-Path $Verified)) { New-Item -ItemType File -Path $Verified | Out-Null }
$known = @{}
foreach ($v in Get-Content $Verified) { if ($v) { $known[$v] = $true } }
$total = 0; $count = 0; $failed = 0
foreach ($entry in $files) {
    $line = $entry[0]; $from = $entry[1]
    $f = $line.Split("`t")
    $path = $f[0]; $asset = $f[1]; $size = [int64]$f[2]; $sum = $f[3]
    if ($States -ne "all") {
        $national = $path -like "route/*" -or $path -like "maps/world.pmtiles*" -or $path -like "search/us-areas.emsx*"
        $st = [System.IO.Path]::GetFileName($path).Substring(0, 2)
        if (-not $national -and -not ($want -contains $st)) { continue }
    }
    $dest = Join-Path $Root ($path -replace "/", "\")
    $count++; $total += $size
    $key = "$path`t$sum"
    if ((Test-Path $dest) -and ((Get-Item $dest).Length -eq $size)) {
        if ($known.ContainsKey($key) -or (Get-FileHash -Algorithm SHA256 $dest).Hash.ToLower() -eq $sum) {
            if (-not $known.ContainsKey($key)) { Add-Content $Verified $key; $known[$key] = $true }
            Write-Host "ok        $path"; continue
        }
    }
    Write-Host ("download  {0} ({1} MB)" -f $path, [int]($size / 1MB))
    $part = "$dest.part"
    curl.exe -sSfL --retry 5 -C - -o $part "$from/$asset"
    if ($LASTEXITCODE -ne 0) { curl.exe -sSfL --retry 5 -o $part "$from/$asset" }
    if ((Test-Path $part) -and (Get-FileHash -Algorithm SHA256 $part).Hash.ToLower() -eq $sum) {
        Move-Item -Force $part $dest
        Add-Content $Verified $key; $known[$key] = $true
    } else {
        Write-Host "CHECKSUM MISMATCH: $path (run the script again)"
        if (Test-Path $part) { Remove-Item $part }
        $failed++
    }
}
Write-Host ""
Write-Host ("{0} files, {1:N1} GB in {2}" -f $count, ($total / 1GB), $Root)
if ($failed -eq 0) { Write-Host "Done. Put the card in the device." } else { Write-Host "$failed files failed; run the script again."; exit 1 }
