#!/usr/bin/env bash
# Time-boxed libFuzzer smoke run of the archive, CUE, FLAC, descriptor and UnRAR parsers.
# Fuzz runtime (owner decision 2026-12-03, #25 — private unpack, no apt): libclang-rt-23-dev is
# fetched by exact URL and checked against the SHA-256 and size recorded from the signed
# apt.llvm.org index for the pinned LLVM 23.1.6 build; only its x86_64 runtime archives are
# extracted into a private clang resource-dir overlay. No package is installed, no maintainer
# script runs, and the system toolchain is untouched.
set -euo pipefail
cd "$(dirname "$0")/.."
: "${RUNNER_TEMP:?fuzzing runs on an isolated CI runner only}"
: "${CXX:=clang++-23}"
: "${PYTHON:=python3}"
seconds="${FUZZ_SECONDS:-15}"
url='https://apt.llvm.org/noble/pool/main/l/llvm-toolchain-23/libclang-rt-23-dev_23.1.8~++20261201074025+07d1eed783f3-1~exp1~20261201194036.104_amd64.deb'
sha256='a62ae8ee73eebb9b40a616cec85a1a29fed77c45b68439a8e938a48e792444e4'
size=4355706
deb="$RUNNER_TEMP/libclang-rt-23-dev.deb"
curl --fail --location --silent --show-error --proto '=https' --tlsv1.2 "$url" -o "$deb"
[[ "$(stat -c %s "$deb")" == "$size" ]] || { echo 'Fuzz runtime archive size mismatch' >&2; exit 1; }
echo "$sha256  $deb" | sha256sum --check --status || { echo 'Fuzz runtime archive digest mismatch' >&2; exit 1; }
extract="$RUNNER_TEMP/clang-rt-extract"
rm -rf "$extract" && mkdir -p "$extract"
dpkg-deb --fsys-tarfile "$deb" | tar -x -C "$extract" --wildcards '*/lib/clang/23/lib/linux/*x86_64*'
resource="$("$CXX" -print-resource-dir)"
overlay="$RUNNER_TEMP/clang-resource-fuzz"
rm -rf "$overlay" && mkdir -p "$overlay/lib"
ln -s "$resource/include" "$overlay/include"
if [[ -d "$resource/share" ]]; then ln -s "$resource/share" "$overlay/share"; fi
cp -R "$extract/usr/lib/llvm-23/lib/clang/23/lib/linux" "$overlay/lib/linux"
echo "FUZZ-INPUT libclang-rt-23-dev sha256=$sha256 size=$size"
# --runtime-only: the verified sanitizer runtime for sanitized unit tests; last line is the resource dir.
if [[ "${1:-}" == --runtime-only ]]; then
  echo "$overlay"
  exit 0
fi

out=build-linux/fuzz
rm -rf "$out" && mkdir -p "$out/unrar"
flags=(-std=c++20 -O1 -g -resource-dir "$overlay" -I native)
first_party=(-fsanitize=address,undefined -fno-sanitize-recover=undefined)
# Vendored UnRAR units: AddressSanitizer only (upstream code; UBSan findings would be upstream's).
"$PYTHON" native/unrar_source.py build-linux/unrar
mapfile -t units < <("$PYTHON" -c 'import sys; sys.path.insert(0, "native"); import unrar_source; print("\n".join(u[:-4] for u in unrar_source.COMPILE))')
unrar=()
for unit in "${units[@]}"; do
  "$CXX" "${flags[@]}" -w -fsanitize=address,fuzzer-no-link -D_FILE_OFFSET_BITS=64 -D_LARGEFILE_SOURCE -DRAR_SMP \
    -I build-linux/unrar -c "build-linux/unrar/$unit.cpp" -o "$out/unrar/$unit.o"
  unrar+=("$out/unrar/$unit.o")
done
"$CXX" "${flags[@]}" "${first_party[@]}" -fsanitize=fuzzer-no-link -D_FILE_OFFSET_BITS=64 -D_LARGEFILE_SOURCE -DRAR_SMP \
  -isystem build-linux/unrar -c native/rar_unpack.cpp -o "$out/rar_unpack.o"
"$CXX" "${flags[@]}" "${first_party[@]}" -fsanitize=fuzzer-no-link -c native/descriptor.cpp -o "$out/descriptor.o"

printf '%s\n' '"Rar!\x1a\x07\x00"' '"Rar!\x1a\x07\x01\x00"' '"\x74"' '"\x73"' '"\x7b"' > "$out/rar.dict"
printf '%s\n' '"FILE"' '"TRACK"' '"INDEX 01 "' '"INDEX 00 "' '"TITLE \""' '"PERFORMER"' '"REM DATE"' '" WAVE"' \
  '"\xef\xbb\xbf"' '"00:00:00"' > "$out/cue.dict"
printf '%s\n' '"fLaC"' '"\x00\x00\x00\x22"' '"\x81"' '"\x03"' '"\xff\xf8"' '"\xff\xf9"' > "$out/flac.dict"
printf '%s\n' '"DOUJIN-TRACK 1\x0a"' '"URL=https://"' '"MEMBER="' '"ARCHIVE_CONTAINER=rar\x0a"' '"MEMBER_DATA="' \
  '"CUE_FRAMES="' '"MEMBER_LOCATOR="' > "$out/descriptor.dict"

build() {  # name, dictionary, extra objects...
  local name="$1"
  shift 2
  "$CXX" "${flags[@]}" "${first_party[@]}" -fsanitize=fuzzer "native/fuzz/fuzz_$name.cpp" "$@" -pthread -o "$out/fuzz_$name"
}
build rar_catalog rar
build cue_sheet cue
build flac flac
build descriptor descriptor "$out/descriptor.o"
build rar_unpack rar "$out/rar_unpack.o" "${unrar[@]}"
for target in rar_catalog:rar cue_sheet:cue flac:flac descriptor:descriptor rar_unpack:rar; do
  name="${target%%:*}"
  mkdir -p "$out/corpus-$name"
  start=$SECONDS
  status=0
  "$out/fuzz_$name" -max_total_time="$seconds" -timeout=10 -rss_limit_mb=2048 -print_final_stats=1 \
    -dict="$out/${target##*:}.dict" "$out/corpus-$name" > "$out/$name.log" 2>&1 || status=$?
  grep -E '^(#[0-9]+ +DONE|stat::number_of_executed_units|==[0-9]+==ERROR|SUMMARY)' "$out/$name.log" || true
  echo "FUZZ-METRIC target=$name seconds=$((SECONDS-start)) exit=$status corpus=$(find "$out/corpus-$name" -type f | wc -l)"
  if (( status != 0 )); then tail -n 80 "$out/$name.log" >&2; exit "$status"; fi
done
