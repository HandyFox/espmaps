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

tag="${ESPMAPS_TAG:-}"
if [ -z "$tag" ]; then
  tag=$(curl -sSfL "https://api.github.com/repos/$REPO/releases?per_page=50" | grep -o '"tag_name": *"data-[^"]*"' | head -1 | sed 's/.*"\(data-[^"]*\)"/\1/')
fi
[ -n "$tag" ] || { echo "No map data release found in $REPO"; exit 1; }
echo "Map data release: $tag"
base="https://github.com/$REPO/releases/download/$tag"
curl -sSfL -o "$root/manifest.tsv" "$base/manifest.tsv"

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

total=0; count=0; failed=0
while IFS=$'\t' read -r path asset size sum; do
  [ -z "$path" ] && continue
  wanted "$path" || continue
  dest="$root/$path"
  count=$((count + 1)); total=$((total + size))
  if [ -f "$dest" ] && [ "$(wc -c < "$dest" | tr -d ' ')" = "$size" ]; then
    echo "ok        $path"
    continue
  fi
  echo "download  $path ($((size / 1048576)) MB)"
  curl -sSfL --retry 5 -C - -o "$dest" "$base/$asset" || curl -sSfL --retry 5 -o "$dest" "$base/$asset"
  if [ "$(sha "$dest")" != "$sum" ]; then
    echo "CHECKSUM MISMATCH: $path (run the script again)"; rm -f "$dest"; failed=$((failed + 1))
  fi
done < "$root/manifest.tsv"
echo
echo "$count files, $((total / 1073741824)) GB in $root"
[ "$failed" = 0 ] && echo "Done. Put the card in the device." || { echo "$failed files failed; run the script again."; exit 1; }
