#!/bin/bash
# Copy only the files a Mac needs into a new directory, and refuse anything private or binary. Uploads nothing.
# usage: tools/gpu-ci/export.sh NEW_DIRECTORY
set -euo pipefail
shopt -s nullglob
cd "$(dirname "$0")/../.."
out=${1:?NEW_DIRECTORY}
[ ! -e "$out" ] || { echo "$out exists" >&2; exit 1; }
mkdir -p "$out/.github/workflows"
while read -r pattern; do
  found=($pattern)
  [ -e "${found[0]:-}" ] || { echo "nothing matches $pattern" >&2; exit 1; }
  cp --parents "${found[@]}" "$out"
done < tools/gpu-ci/files.txt
cp tools/gpu-ci/gpu-user.yml "$out/.github/workflows/"
bad=$(grep -rIlE '/home/[a-z]|/Users/[a-z]|([0-9a-f]{2}:){5}[0-9a-f]{2}|1d4eb066' "$out" || true)
bad+=$(find "$out" -type f -size +0 -print0 | xargs -0 grep -L -I '' || true)
[ -z "$bad" ] || { echo "refused, private or binary: $bad" >&2; exit 1; }
echo "$(find "$out" -type f | wc -l) files, $(du -sh "$out" | cut -f1) in $out"
