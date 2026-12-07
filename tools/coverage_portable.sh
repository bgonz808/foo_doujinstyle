#!/usr/bin/env bash
# One coverage report over the worker and every portable test binary, after
# PORTABLE_COVERAGE=1 tools/test_portable.sh. On CI runners llvm-cov and llvm-profdata come from the exact llvm-23
# package, fetched by digest and unpacked privately: no package is installed and no maintainer script runs.
# Elsewhere the installed llvm-cov-23 and llvm-profdata-23 are used.
set -euo pipefail
: "${PYTHON:=python3}"
cov=llvm-cov-23
profdata=llvm-profdata-23
if [[ -n "${RUNNER_TEMP:-}" ]]; then
  url='https://apt.llvm.org/noble/pool/main/l/llvm-toolchain-23/llvm-23_23.1.8~++20261201074025+07d1eed783f3-1~exp1~20261201194036.104_amd64.deb'
  sha256='c4ef797dd51e664b90028539e7c4cce2a3040ca22f1abc5dc243880f038aec99'
  deb="$RUNNER_TEMP/llvm-23.deb"
  curl --fail --location --silent --show-error --proto '=https' --tlsv1.2 "$url" -o "$deb"
  echo "$sha256  $deb" | sha256sum --check --status || { echo 'Coverage tool archive digest mismatch' >&2; exit 1; }
  extract="$RUNNER_TEMP/llvm-tools-extract"
  rm -rf "$extract" && mkdir -p "$extract"
  dpkg-deb --fsys-tarfile "$deb" | tar -x -C "$extract" --wildcards '*/bin/llvm-cov' '*/bin/llvm-profdata'
  cov="$extract/usr/lib/llvm-23/bin/llvm-cov"
  profdata="$extract/usr/lib/llvm-23/bin/llvm-profdata"
  echo "COVERAGE-INPUT llvm-23 sha256=$sha256 size=$(stat -c '%s' "$deb")"
fi
binaries=()
while IFS= read -r binary; do binaries+=(--binary "$binary"); done \
  < <(find build-linux -maxdepth 1 -type f -executable | LC_ALL=C sort)
[[ "${#binaries[@]}" -gt 0 ]] || { echo 'No test binaries; run PORTABLE_COVERAGE=1 tools/test_portable.sh first' >&2; exit 1; }
"$PYTHON" -m tools.quality.coverage "${binaries[@]}" --profiles build-linux/quality/profiles --source-root native \
  --output build-linux/quality --scope portable-all-tests --llvm-cov "$cov" --llvm-profdata "$profdata"
