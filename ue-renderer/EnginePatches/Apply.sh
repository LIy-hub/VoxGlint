#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C
# Non-login Git Bash does not always add its bundled utilities to PATH.
case "$OSTYPE" in msys*) export PATH="/usr/bin:/mingw64/bin:$PATH" ;; esac
fail() { echo "VoxGlint: $*" >&2; exit 1; }
here="$(cd "$(dirname "$0")" && pwd)"

cd "${1:?Pass the UE source root}" || exit 1
[[ -f Engine/Build/Build.version && ! -f Engine/Build/InstalledBuild.txt ]] ||
    fail "UE 5.8.4 source required. Set UE_ROOT to the source directory containing Engine."
for entry in MajorVersion:5 MinorVersion:8 PatchVersion:4; do
    grep -Eq "\"${entry%:*}\"[[:space:]]*:[[:space:]]*${entry#*:}([[:space:],}]|$)" Engine/Build/Build.version ||
        fail "Expected UE 5.8.4 at $PWD"
done
if command -v sha256sum >/dev/null; then hash=(sha256sum); else hash=(shasum -a 256); fi
# Git for Windows may have checked the source out with CRLF.
matches() {
    local digest file actual
    while read -r digest file; do
        [[ -f "$file" ]] || return 1
        actual=$(tr -d '\r' < "$file" | "${hash[@]}") || return 1
        [[ "${actual%% *}" == "$digest" ]] || return 1
    done < "$1"
}
before="$here/UE-5.8.4.sha256"
after="$here/UE-5.8.4-applied.sha256"
[[ -s "$before" && -s "$after" && -s "$here/Generate.sh" ]] || fail "Missing patch or checksums in $here"
if matches "$after"; then
    echo 'VoxGlint: colored transmission already applied.'
    exit 0
fi
matches "$before" || fail "UE files differ from both known versions. Check local changes or a partial patch in $PWD."
# Generate the diff locally so the repository contains no upstream context.
stage=$(mktemp -d)
trap 'rm -rf -- "$stage"' EXIT
while read -r digest file; do
    mkdir -p "$stage/new/$(dirname "$file")"
    if grep -Fq "  $file" "$before"; then
        mkdir -p "$stage/old/$(dirname "$file")"
        tr -d '\r' < "$file" > "$stage/old/$file"
    elif [[ -e "$file" || -L "$file" ]]; then
        fail "Conflicting file: $file"
    fi
done < "$after"
(
    cd "$stage"
    bash "$here/Generate.sh"
    (cd new && matches "$after") || fail "Generated files failed verification."
    git -c core.autocrlf=false diff --no-index --no-prefix --no-ext-diff --no-color old new > changes.patch || [[ $? == 1 ]]
)
git apply -p1 --ignore-space-change --check "$stage/changes.patch" || fail "Patch conflict. No files changed."
git apply -p1 --ignore-space-change "$stage/changes.patch"
matches "$after" || fail "Patch verification failed. Build stopped."
echo 'VoxGlint: applied and verified colored transmission.'
