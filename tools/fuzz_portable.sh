#!/usr/bin/env bash
# Time-boxed libFuzzer smoke run of the archive, CUE, FLAC, descriptor and UnRAR parsers.
# The fuzzer and sanitizer runtimes are the compiler's own: the pinned release archive carries them in its resource
# directory (tools/provision_llvm.sh), so nothing more is fetched here.
set -euo pipefail
cd "$(dirname "$0")/.."
: "${RUNNER_TEMP:?fuzzing runs on an isolated CI runner only}"
: "${CXX:=clang++-23}"
: "${PYTHON:=python3}"
seconds="${FUZZ_SECONDS:-15}"
overlay="$("$CXX" -print-resource-dir)"
[[ -n "$(find "$overlay/lib" -name 'libclang_rt.fuzzer*.a' -print -quit)" ]] ||
  { echo "No fuzzer runtime in the compiler's resource directory $overlay" >&2; exit 1; }
echo "FUZZ-INPUT resource-dir $overlay"
# --runtime-only: the sanitizer runtime for sanitized unit tests; last line is the resource dir.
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
