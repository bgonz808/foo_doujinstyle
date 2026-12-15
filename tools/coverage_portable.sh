#!/usr/bin/env bash
# One coverage report over the worker and every portable test binary, after
# PORTABLE_COVERAGE=1 tools/test_portable.sh. llvm-cov and llvm-profdata are the ones beside the compiler: on CI
# runners the pinned release archive's (tools/provision_llvm.sh), elsewhere the installed llvm-cov-23 and
# llvm-profdata-23.
set -euo pipefail
: "${PYTHON:=python3}"
cov=llvm-cov-23
profdata=llvm-profdata-23
binaries=()
while IFS= read -r binary; do binaries+=(--binary "$binary"); done \
  < <(find build-linux -maxdepth 1 -type f -executable | LC_ALL=C sort)
[[ "${#binaries[@]}" -gt 0 ]] || { echo 'No test binaries; run PORTABLE_COVERAGE=1 tools/test_portable.sh first' >&2; exit 1; }
"$PYTHON" -m tools.quality.coverage "${binaries[@]}" --profiles build-linux/quality/profiles --source-root native \
  --output build-linux/quality --scope portable-all-tests --llvm-cov "$cov" --llvm-profdata "$profdata"
