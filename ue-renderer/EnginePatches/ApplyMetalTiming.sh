#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C
cd "${1:?Pass the UE source root}"
file=Engine/Source/Runtime/Apple/MetalRHI/Private/MetalSubmission.cpp
# Preserve sub-second precision for Metal absolute-time queries.
before='uint64(CmdBuffer->GPUEndTime()) * 1000000'
after='uint64(CmdBuffer->GPUEndTime() * 1000000.0)'
if grep -Fq "$after" "$file"; then exit 0; fi
[[ $(grep -Fc "$before" "$file") == 1 ]] || { echo "Unexpected Metal timestamp conversion in $file" >&2; exit 1; }
perl -pi -e 's/uint64\(CmdBuffer->GPUEndTime\(\)\) \* 1000000/uint64(CmdBuffer->GPUEndTime() * 1000000.0)/' "$file"
grep -Fq "$after" "$file"
