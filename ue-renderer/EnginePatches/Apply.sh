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
        [[ -f "$file" && ! -L "$file" ]] || return 1
        actual=$(sed $'s/\r$//' "$file" | "${hash[@]}") || return 1
        [[ "${actual%% *}" == "$digest" ]] || return 1
    done < "$1"
}
# Preflight every group before writing to the engine. All generators work on
# disjoint inputs. Build one local patch, including on zip-based UE installs.
stage=$(mktemp -d)
trap 'rm -rf -- "$stage"' EXIT
prepare_patch_set() (
    local name="$1" before="$2" after="$3" generator="$4"
    local digest file
    [[ -s "$before" && -s "$after" && -s "$generator" ]] || fail "Missing $name generator or checksums."
    if matches "$after"; then
        echo "VoxGlint: $name already applied."
        return
    fi
    matches "$before" || fail "UE files for $name differ from both known versions. Check local changes or a partial patch in $PWD."
    while read -r digest file; do
        mkdir -p "$stage/new/$(dirname "$file")"
        if grep -Fq "  $file" "$before"; then
            mkdir -p "$stage/old/$(dirname "$file")"
            sed $'s/\r$//' "$file" > "$stage/old/$file"
        elif [[ -e "$file" || -L "$file" ]]; then
            fail "Conflicting file: $file"
        fi
    done < "$after"
    (
        cd "$stage"
        bash "$generator"
        (cd new && matches "$after") || fail "Generated files for $name failed verification."
    )
    cat "$after" >> "$stage/verify.sha256"
    echo "VoxGlint: prepared $name."
)

prepare_patch_set "colored transmission" "$here/UE-5.8.4.sha256" "$here/UE-5.8.4-applied.sha256" "$here/Generate.sh"
prepare_patch_set "Lumen card culling" "$here/UE-5.8.4-lumen-card-cull.sha256" \
    "$here/UE-5.8.4-lumen-card-cull-applied.sha256" "$here/GenerateLumenCardCull.sh"
prepare_patch_set "distributed Rect Lights" "$here/UE-5.8.4-distributed-rects.sha256" \
    "$here/UE-5.8.4-distributed-rects-applied.sha256" "$here/GenerateDistributedRects.sh"
prepare_patch_set "Lumen emissive-only card optimization" "$here/UE-5.8.4-lumen-emissive-opt.sha256" \
    "$here/UE-5.8.4-lumen-emissive-opt-applied.sha256" "$here/GenerateLumenEmissiveOpt.sh"

[[ -s "$stage/verify.sha256" ]] || exit 0
while read -r digest file; do
    [[ -f "$stage/old/$file" ]] || continue
    # Diff the actual on-disk line endings. Preserve a missing final newline.
    # Git Bash grep can strip CR in text mode. Compare with the normalized copy byte-for-byte.
    if cmp -s "$file" "$stage/old/$file"; then
        continue
    else
        [[ $? == 1 ]] || fail "Cannot compare line endings for $file."
        cp "$file" "$stage/old/$file"
        rule=$'s/$/\r/'
        if [[ -n "$(tail -c 1 "$stage/new/$file")" ]]; then rule='$!'"$rule"; fi
        sed "$rule" "$stage/new/$file" > "$stage/crlf"
        mv "$stage/crlf" "$stage/new/$file"
    fi
done < "$stage/verify.sha256"
(
    cd "$stage"
    git -c core.autocrlf=false diff --no-index --no-prefix --no-ext-diff --no-color old new > changes.patch || [[ $? == 1 ]]
)
apply=(git -c core.autocrlf=false apply -p1 --whitespace=nowarn)
"${apply[@]}" --check "$stage/changes.patch" || fail "Engine patch conflict. No files changed."
"${apply[@]}" "$stage/changes.patch"
matches "$stage/verify.sha256" || fail "Engine patch verification failed. Build stopped."
echo "VoxGlint: applied and verified all pending engine patches."
