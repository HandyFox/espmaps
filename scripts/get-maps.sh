#!/usr/bin/env bash
# Downloads espmaps map data onto an SD card (macOS / Linux).
#
#   bash get-maps.sh /Volumes/SDCARD            everything (about 30 GB)
#   bash get-maps.sh /Volumes/SDCARD dc,md,va   only some states (plus routing and city search)
#
# Safe to run again: finished files are skipped, partial ones resume.
set -euo pipefail
REPO="${ESPMAPS_REPO:-HandyFox/espmaps}"
sd="${1:-}"
states="${2:-all}"
if [ -z "$sd" ] || [ ! -d "$sd" ]; then
  echo "usage: bash get-maps.sh SD_CARD_FOLDER [states, e.g. dc,md,va]"
  exit 1
fi
root="$sd/espmaps"
mkdir -p "$root/maps" "$root/search" "$root/route" "$root/user"

# Published data releases, newest first (drafts are skipped).
tags=$(curl -sSfL "https://api.github.com/repos/$REPO/releases?per_page=50" | tr ',' '\n' |
  awk -F'"' '/"tag_name"/ {t=$4} /"draft"/ {if ($0 ~ /false/ && t ~ /^data-/) print t}' || true)
tag="${ESPMAPS_TAG:-$(echo "$tags" | head -1)}"
[ -n "$tag" ] || { echo "No map data release found in $REPO"; exit 1; }
echo "Map data release: $tag"
base="https://github.com/$REPO/releases/download/$tag"
curl -sSfL -o "$root/manifest.tsv" "$base/manifest.tsv"
# Every file with the release it comes from. A release without maps, search
# or routing (e.g. a routing-only update) takes that folder from the newest
# release that has it.
list="$root/.files.tsv"
awk -F'\t' -v b="$base" 'NF>=4 {print $0 "\t" b}' "$root/manifest.tsv" > "$list"
for folder in maps search route; do
  grep -q "^$folder/" "$list" && continue
  for t in $tags; do
    [ "$t" = "$tag" ] && continue
    m=$(curl -sSfL "https://github.com/$REPO/releases/download/$t/manifest.tsv" 2>/dev/null || true)
    if echo "$m" | grep -q "^$folder/"; then
      echo "$folder from release: $t"
      echo "$m" | grep "^$folder/" | awk -F'\t' -v b="https://github.com/$REPO/releases/download/$t" 'NF>=4 {print $0 "\t" b}' >> "$list"
      break
    fi
  done
done

wanted() {
  local path="$1"
  [ "$states" = "all" ] && return 0
  case "$path" in
    route/*|maps/world.pmtiles*|search/us-areas.emsx*) return 0 ;;
  esac
  local st
  st=$(basename "$path" | cut -c1-2)
  [[ ",$states," == *",$st,"* ]]
}

sha() { if command -v sha256sum >/dev/null; then sha256sum "$1" | cut -d' ' -f1; else shasum -a 256 "$1" | cut -d' ' -f1; fi; }

# Files verified by checksum, so a rerun (or a newer release with files of
# the same size) never keeps stale data.
verified="$root/.verified.tsv"
touch "$verified"
total=0; count=0; failed=0
while IFS=$'\t' read -r path asset size sum from; do
  [ -z "$path" ] && continue
  wanted "$path" || continue
  dest="$root/$path"
  count=$((count + 1)); total=$((total + size))
  if [ -f "$dest" ] && [ "$(wc -c < "$dest" | tr -d ' ')" = "$size" ]; then
    if grep -qxF "$path	$sum" "$verified" || [ "$(sha "$dest")" = "$sum" ]; then
      grep -qxF "$path	$sum" "$verified" || printf '%s\t%s\n' "$path" "$sum" >> "$verified"
      echo "ok        $path"
      continue
    fi
  fi
  echo "download  $path ($((size / 1048576)) MB)"
  part="$dest.part"
  curl -sSfL --retry 5 -C - -o "$part" "$from/$asset" || curl -sSfL --retry 5 -o "$part" "$from/$asset" || true
  if [ -f "$part" ] && [ "$(sha "$part")" = "$sum" ]; then
    mv -f "$part" "$dest"
    printf '%s\t%s\n' "$path" "$sum" >> "$verified"
  else
    echo "CHECKSUM MISMATCH: $path (run the script again)"; rm -f "$part"; failed=$((failed + 1))
  fi
done < "$list"
rm -f "$list"
echo
echo "$count files, $((total / 1073741824)) GB in $root"
[ "$failed" = 0 ] && echo "Done. Put the card in the device." || { echo "$failed files failed; run the script again."; exit 1; }
