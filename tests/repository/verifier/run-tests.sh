#!/bin/sh
set -eu
# Use this assignment's scratch root if a long-lived shell has an older value.
prep=/pal/references/workspace_preparation/workspace_preparation.json
if [ -r "$prep" ]; then
    PAL_BUILD_SCRATCH=$(python3 -B -c 'import json, sys; print(json.load(open(sys.argv[1]))["build_scratch_root"])' "$prep")
fi
: "${PAL_BUILD_SCRATCH:?set to the disposable verifier build directory}"
out=$(mktemp -d "$PAL_BUILD_SCRATCH/container-verifier.XXXXXX")
export TMPDIR="$out"
ulimit -c 0
cases=tests/repository/verifier
failed=0
run() {
    name=$1; shift
    if "${CXX:-c++}" -I. -Wall -Wextra -Wpedantic "$@" "$cases/$name.cpp" -o "$out/$name" && "$out/$name"; then
        echo "PASS $name $*"
    else
        echo "FAIL $name $*" >&2; failed=1
    fi
}
for std in c++14 c++20; do
    run copy_commit -std=$std
    run inplace_swap -std=$std
    run equality -std=$std
    run strict_payload -std=$std -fno-exceptions -DFLUX_FOUNDRY_NO_EXCEPTION_STRICT=1
    run swap_detection -std=$std
    run explicit_transfer -std=$std
    run explicit_transfer -std=$std -DCHECK_STEAL
    run void_error_assignment -std=$std
    run swap_detection -std=$std -fno-exceptions -DFLUX_FOUNDRY_NO_EXCEPTION_STRICT=1
done
exit "$failed"
