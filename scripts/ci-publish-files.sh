#!/usr/bin/env bash
# Used by the data workflow: splits files over 1 GiB into parts, uploads them
# to a release and writes manifest lines (sd-card path, asset name, size, sha256).
#   ci-publish-files.sh TAG MANIFEST FILE...
set -euo pipefail
tag="$1"; manifest="$2"; shift 2
: > "$manifest"
part_size=$((1024 * 1024 * 1024))
for f in "$@"; do
  [ "$f" = "$manifest" ] && continue
  case "$f" in manifest-*) continue ;; esac
  folder="${f%%__*}"
  name="${f#*__}"
  size=$(stat -c %s "$f")
  if [ "$size" -gt "$part_size" ]; then
    split -b "$part_size" -d -a 3 "$f" "$f."
    rm "$f"
    parts=$(ls "$f".[0-9][0-9][0-9])
  else
    parts="$f"
  fi
  for p in $parts; do
    suffix="${p#$f}"
    sz=$(stat -c %s "$p")
    sum=$(sha256sum "$p" | cut -d' ' -f1)
    printf '%s/%s%s\t%s\t%s\t%s\n' "$folder" "$name" "$suffix" "$p" "$sz" "$sum" >> "$manifest"
    ok=0
    for i in 1 2 3 4 5; do
      if gh release upload "$tag" "$p" --clobber -R "$GITHUB_REPOSITORY"; then ok=1; break; fi
      echo "upload failed, retrying ($i)"; sleep $((i * 15))
    done
    [ "$ok" = 1 ] || { echo "could not upload $p"; exit 1; }
  done
done
cat "$manifest"
