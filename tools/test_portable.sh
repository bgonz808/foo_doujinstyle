#!/usr/bin/env bash
# Offline native/SQLite contract regression; no live provider requests.
set -euo pipefail
cd "$(dirname "$0")/.."
: "${CC:=clang}"
: "${CXX:=clang++}"
: "${PYTHON:=python3}"
# Keep the existing O0 baseline by default; fortified toolchains may need O1.
: "${PORTABLE_CPP_OPT:=0}"
case "$PORTABLE_CPP_OPT" in
  0|1) ;;
  *) echo 'PORTABLE_CPP_OPT must be 0 or 1' >&2; exit 2 ;;
esac
echo "PORTABLE-METRIC cpp_optimization=$PORTABLE_CPP_OPT"
# Every C++ test is built and run by this script, in any folder.
unlisted=()
while IFS= read -r test; do
  name=$(basename "$test" .cpp)
  grep -qE "($test|^linked_test ${name#test_}( |$))" tools/test_portable.sh || unlisted+=("$test")
done < <(find native -name 'test_*.cpp' -not -path 'native/fuzz/*' | LC_ALL=C sort)
if (( ${#unlisted[@]} )); then
  printf 'C++ tests this script does not build and run:\n' >&2
  printf '  %s\n' "${unlisted[@]}" >&2
  exit 1
fi
echo "PORTABLE-METRIC cpp_tests=$(find native -name 'test_*.cpp' -not -path 'native/fuzz/*' | wc -l)"
mkdir -p build-linux/sqlite
coverage_flags=()
if [[ "${PORTABLE_COVERAGE:-0}" == 1 ]]; then
  coverage_flags=(-fprofile-instr-generate -fcoverage-mapping)
  # CI runners take the profiling runtime from the pinned, verified archive the sanitizers use.
  if [[ -n "${RUNNER_TEMP:-}" ]]; then
    coverage_flags+=(-resource-dir "$(tools/fuzz_portable.sh --runtime-only | tail -n 1)")
  fi
  mkdir -p build-linux/quality/profiles
  if compgen -G 'build-linux/quality/profiles/*.profraw' >/dev/null; then
    echo 'Refusing stale coverage profiles; use fresh build directory' >&2; exit 1
  fi
  export LLVM_PROFILE_FILE="$PWD/build-linux/quality/profiles/%m-%p.profraw"
fi
# PORTABLE_SANITIZE=1: first-party C++ under AddressSanitizer, UndefinedBehaviorSanitizer and libstdc++ assertions.
san=()
if [[ "${PORTABLE_SANITIZE:-0}" == 1 ]]; then
  [[ "${PORTABLE_COVERAGE:-0}" != 1 ]] || { echo 'Sanitizers and coverage are separate runs' >&2; exit 2; }
  # CI runners use the pinned, verified runtime the fuzzers use; elsewhere the compiler's own.
  if [[ -n "${RUNNER_TEMP:-}" ]]; then
    runtime=$(tools/fuzz_portable.sh --runtime-only | tail -n 1)
    san=(-resource-dir "$runtime")
  fi
  san+=(-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer -D_GLIBCXX_ASSERTIONS)
  # LSAN_OPTIONS=exitcode=0 would also zero ASan's exit code (a common flag): leaks are triaged locally.
  export ASAN_OPTIONS=detect_leaks=0
  export UBSAN_OPTIONS=print_stacktrace=1
  # Each canary must be stopped by the check it names, so a flag that stops applying fails the run.
  canary() {
    printf '%s\n' "$2" > "build-linux/canary_$1.cpp"
    "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 "build-linux/canary_$1.cpp" -o "build-linux/canary_$1"
    if "build-linux/canary_$1" >/dev/null 2>&1; then echo "Sanitizer check not active: $1" >&2; exit 1; fi
  }
  canary address '#include <cstdlib>
int main(int argc, char**) { int* p = static_cast<int*>(std::malloc(4)); volatile int v = p[argc]; (void)v; std::free(p); return 0; }'
  canary undefined '#include <climits>
int main(int argc, char**) { volatile int x = INT_MAX; x = x + argc; return 0; }'
  canary bounds '#include <vector>
int main(int argc, char**) { std::vector<int> v; v.reserve(8); volatile int x = v[argc]; (void)x; return 0; }'
  echo "PORTABLE-METRIC sanitizers=address,undefined,bounds"
fi
"$PYTHON" tools/build_identity.py --header build-linux/doujinstyle_build_version.hpp >/dev/null
"$PYTHON" native/sqlite_source.py build-linux/sqlite
"$PYTHON" native/unrar_source.py build-linux/unrar
# Vendored UnRAR decompression subset: unmodified upstream units (their warnings are upstream's);
# the first-party bridge sees the upstream headers as system headers and stays -Werror clean.
unrar_defs=(-D_FILE_OFFSET_BITS=64 -D_LARGEFILE_SOURCE -DRAR_SMP)
mapfile -t unrar_units < <("$PYTHON" -c 'import sys; sys.path.insert(0, "native"); import unrar_source; print("\n".join(u[:-4] for u in unrar_source.COMPILE))')
unrar_objects=(build-linux/rar_unpack.o)
for unit in "${unrar_units[@]}"; do unrar_objects+=("build-linux/unrar/$unit.o"); done
compile_unrar_lane() {
  local unit
  for unit in "${unrar_units[@]}"; do
    "$CXX" -std=c++20 -O2 -g0 -fPIC "${unrar_defs[@]}" -w -I build-linux/unrar -c "build-linux/unrar/$unit.cpp" -o "build-linux/unrar/$unit.o" || return 1
  done
  "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -fPIC "${unrar_defs[@]}" -isystem build-linux/unrar -I native -c native/rar_unpack.cpp -o build-linux/rar_unpack.o
}
# Both independent compile lanes use identical flags to the former serial build.
# The publisher and SQLite are the expensive TUs; overlap them without a
# competing architecture or unbounded worker pool. All children must succeed.
compile_sqlite_lane() {
  "$CC" -std=c11 -O2 -fPIC -I build-linux/sqlite -c native/sqlite_amalgamation.c -o build-linux/sqlite3.o &&
    "$CC" -std=c11 -O2 -fPIC -DUTF8PROC_STATIC -c native/third_party/utf8proc/utf8proc.c -o build-linux/utf8proc.o &&
    "$CC" -shared build-linux/sqlite3.o -o build-linux/libsqlite3.so
}
compile_cpp_lane() {
  local flags=("${coverage_flags[@]}" -std=c++20 "-O$PORTABLE_CPP_OPT" -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native -I build-linux -I build-linux/sqlite)
  "$CXX" "${san[@]}" -Wshadow "${flags[@]}" -c native/publish_references.cpp -o build-linux/publish_references.o &&
    "$CXX" "${san[@]}" -Wshadow "${flags[@]}" -c native/descriptor.cpp -o build-linux/descriptor.o &&
    "$CXX" "${san[@]}" -Wshadow "${flags[@]}" -c native/worker_build_identity.cpp -o build-linux/worker_build_identity.o &&
    "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O2 -Wall -Wextra -Wpedantic -Werror -I native native/test_facet_sort.cpp -o build-linux/test_facet_sort
}
timed() {
  local label="$1" start=$SECONDS rc=0
  shift
  "$@" || rc=$?
  printf 'PORTABLE-METRIC stage=%s seconds=%s exit=%s\n' "$label" "$((SECONDS-start))" "$rc"
  return "$rc"
}
start=$SECONDS
timed sqlite_lane compile_sqlite_lane &
sqlite_pid=$!
timed cpp_lane compile_cpp_lane &
cpp_pid=$!
timed unrar_lane compile_unrar_lane &
unrar_pid=$!
failed=0
wait "$sqlite_pid" || failed=1
wait "$cpp_pid" || failed=1
wait "$unrar_pid" || failed=1
if (( failed )); then
  echo 'Portable compilation failed' >&2
  exit 1
fi
timed publisher_link "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -pthread build-linux/publish_references.o build-linux/descriptor.o build-linux/worker_build_identity.o \
  build-linux/sqlite3.o build-linux/utf8proc.o "${unrar_objects[@]}" -lz -lcrypto -o build-linux/foo_doujinstyle_worker
timed rar_unpack_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native native/test_rar_unpack.cpp "${unrar_objects[@]}" -o build-linux/test_rar_unpack
timed rar_unpack_run build-linux/test_rar_unpack
echo "PORTABLE-METRIC stage=compile_and_link seconds=$((SECONDS-start)) workers=2"
build-linux/foo_doujinstyle_worker --version
build-linux/test_facet_sort
timed site_offers_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native native/test_site_offers.cpp build-linux/descriptor.o -o build-linux/test_site_offers
timed site_offers_run build-linux/test_site_offers
timed content_kind_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -I native native/test_content_kind.cpp -o build-linux/test_content_kind
timed content_kind_run build-linux/test_content_kind
timed rar_catalog_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -I native native/test_rar_catalog.cpp -o build-linux/test_rar_catalog
timed rar_catalog_run build-linux/test_rar_catalog
timed cue_sheet_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -I native native/test_cue_sheet.cpp -o build-linux/test_cue_sheet
timed cue_sheet_run build-linux/test_cue_sheet
timed thread_name_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -I native native/test_thread_name.cpp -o build-linux/test_thread_name
timed thread_name_run build-linux/test_thread_name
timed job_accounting_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -I native native/test_job_accounting.cpp -o build-linux/test_job_accounting
timed job_accounting_run build-linux/test_job_accounting
timed track_range_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -I native native/test_track_range.cpp -o build-linux/test_track_range
timed track_range_run build-linux/test_track_range
timed range_retry_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -I native native/test_range_retry.cpp -o build-linux/test_range_retry
timed range_retry_run build-linux/test_range_retry
# Archive range windows and member cache (previously never built in CI).
timed archive_range_policy_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -I native native/test_archive_range_policy.cpp -o build-linux/test_archive_range_policy
timed archive_range_policy_run build-linux/test_archive_range_policy
timed fetch_gate_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native native/test_fetch_gate.cpp -o build-linux/test_fetch_gate
timed fetch_gate_run build-linux/test_fetch_gate
timed span_cache_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -I native native/test_span_cache.cpp -o build-linux/test_span_cache
timed span_cache_run build-linux/test_span_cache
timed prefs_layout_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -I native native/test_prefs_layout.cpp -o build-linux/test_prefs_layout
timed prefs_layout_run build-linux/test_prefs_layout
timed session_linger_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -I native native/test_session_linger.cpp -o build-linux/test_session_linger
timed session_linger_run build-linux/test_session_linger
timed link_reuse_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -I native native/test_link_reuse.cpp -o build-linux/test_link_reuse
timed link_reuse_run build-linux/test_link_reuse
timed sqlite_config_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I build-linux/sqlite native/test_sqlite_config.cpp build-linux/sqlite3.o -o build-linux/test_sqlite_config
timed sqlite_config_run build-linux/test_sqlite_config
timed heal_settle_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -I native native/test_heal_settle.cpp -o build-linux/test_heal_settle
timed heal_settle_run build-linux/test_heal_settle
timed log_histogram_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -I native native/test_log_histogram.cpp -o build-linux/test_log_histogram
timed log_histogram_run build-linux/test_log_histogram
timed start_stats_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native native/test_start_stats.cpp -o build-linux/test_start_stats
timed start_stats_run build-linux/test_start_stats
timed stats_chart_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -I native native/test_stats_chart.cpp -o build-linux/test_stats_chart
timed stats_chart_run build-linux/test_stats_chart
timed search_layout_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -I native native/test_search_layout.cpp -o build-linux/test_search_layout
timed search_layout_run build-linux/test_search_layout
timed menu_commands_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -I native native/test_menu_commands.cpp -o build-linux/test_menu_commands
timed menu_commands_run build-linux/test_menu_commands
timed stats_view_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -I native native/test_stats_view.cpp -o build-linux/test_stats_view
timed stats_view_run build-linux/test_stats_view
timed sparse_histogram_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -I native native/test_sparse_histogram.cpp -o build-linux/test_sparse_histogram
timed sparse_histogram_run build-linux/test_sparse_histogram
timed user_paths_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -I native native/test_user_paths.cpp -o build-linux/test_user_paths
timed user_paths_run build-linux/test_user_paths
timed request_pacer_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native native/test_request_pacer.cpp -o build-linux/test_request_pacer
timed request_pacer_run build-linux/test_request_pacer
timed playback_headroom_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native native/test_playback_headroom.cpp -o build-linux/test_playback_headroom
timed playback_headroom_run build-linux/test_playback_headroom
timed start_path_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native native/test_start_path.cpp -o build-linux/test_start_path
timed start_path_run build-linux/test_start_path
timed stop_wait_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native native/test_stop_wait.cpp -o build-linux/test_stop_wait
timed stop_wait_contract build-linux/test_stop_wait
timed log_limit_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native native/test_log_limit.cpp -o build-linux/test_log_limit
timed log_limit_run build-linux/test_log_limit
timed connection_reuse_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native native/test_connection_reuse.cpp -o build-linux/test_connection_reuse
timed connection_reuse_run build-linux/test_connection_reuse
timed start_timeline_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native native/test_start_timeline.cpp -o build-linux/test_start_timeline
timed start_timeline_run build-linux/test_start_timeline
timed art_queue_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native native/test_art_queue.cpp -o build-linux/test_art_queue
timed art_queue_run build-linux/test_art_queue
timed cover_fit_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native native/test_cover_fit.cpp -o build-linux/test_cover_fit
timed cover_fit_run build-linux/test_cover_fit
timed page_cover_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native native/test_page_cover.cpp -o build-linux/test_page_cover
timed page_cover_run build-linux/test_page_cover
timed art_policy_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native native/test_art_policy.cpp -o build-linux/test_art_policy
timed art_policy_run build-linux/test_art_policy
timed id3_tags_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native native/test_id3_tags.cpp -o build-linux/test_id3_tags
timed id3_tags_run build-linux/test_id3_tags
timed link_estimate_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native native/test_link_estimate.cpp -o build-linux/test_link_estimate
timed link_estimate_run build-linux/test_link_estimate
timed stream_policy_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native native/test_stream_policy.cpp -o build-linux/test_stream_policy
timed stream_policy_run build-linux/test_stream_policy
timed link_progress_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native native/test_link_progress.cpp -o build-linux/test_link_progress
timed link_progress_run build-linux/test_link_progress
timed request_cancel_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native native/test_request_cancel.cpp -o build-linux/test_request_cancel
timed request_cancel_run build-linux/test_request_cancel
timed http3_policy_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native native/test_http3_policy.cpp -o build-linux/test_http3_policy
timed http3_policy_run build-linux/test_http3_policy
timed fetched_ranges_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native native/test_fetched_ranges.cpp -o build-linux/test_fetched_ranges
timed fetched_ranges_run build-linux/test_fetched_ranges
timed mega_pieces_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native native/test_mega_pieces.cpp -o build-linux/test_mega_pieces
timed mega_pieces_run build-linux/test_mega_pieces
timed release_selection_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native native/test_release_selection.cpp -o build-linux/test_release_selection
timed release_selection_run build-linux/test_release_selection
timed host_gate_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native native/test_host_gate.cpp -o build-linux/test_host_gate
timed host_gate_run build-linux/test_host_gate
timed art_sources_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -I native native/test_art_sources.cpp -o build-linux/test_art_sources
timed art_sources_run build-linux/test_art_sources
timed member_packing_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -I native native/test_member_packing.cpp -o build-linux/test_member_packing
timed member_packing_run build-linux/test_member_packing
timed picture_absence_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -I native native/test_picture_absence.cpp -o build-linux/test_picture_absence
timed picture_absence_run build-linux/test_picture_absence
timed member_keys_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -I native native/test_member_keys.cpp -o build-linux/test_member_keys
timed member_keys_run build-linux/test_member_keys
timed flac_frames_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -I native native/test_flac_frames.cpp -o build-linux/test_flac_frames
timed flac_frames_run build-linux/test_flac_frames
timed flac_seek_points_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -I native native/test_flac_seek_points.cpp -o build-linux/test_flac_seek_points
timed flac_seek_points_run build-linux/test_flac_seek_points
# Archive-inspection parity harness (ZIP + head probe); previously never compiled, so always skipped.
timed archive_inspection_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native -I build-linux/sqlite native/test_archive_inspection.cpp build-linux/sqlite3.o build-linux/descriptor.o build-linux/utf8proc.o "${unrar_objects[@]}" -lz -lcrypto -o build-linux/test_archive_inspection
export DOUJINSTYLE_TEST_ARCHIVE_INSPECTION="$PWD/build-linux/test_archive_inspection"
# Published-reference input fixture (descriptor tests + member resolution); previously never built, so skipped.
timed input_fixture_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native native/test_descriptor.cpp build-linux/descriptor.o -o build-linux/input_fixture
timed input_fixture_run build-linux/input_fixture
export DOUJINSTYLE_TEST_INPUT_FIXTURE="$PWD/build-linux/input_fixture"
# Historical negative control: compile the same test against the exact merged
# r355 header, without changing the checkout. CI must observe the known failure.
wire_baseline=aaab4e435a5b3ac007f28b845dbe9ba9437e650e
if git cat-file -e "$wire_baseline:native/site_offers.hpp" 2>/dev/null; then
  mkdir -p build-linux/wire-baseline
  # r355 named its JSON type through doujin::discovery::Json, an alias in site_discovery.hpp that 717 removed.
  { printf '%s\n' '#include "site_discovery.hpp"' 'namespace doujin::discovery { using Json = nlohmann::ordered_json; }'
    git show "$wire_baseline:native/site_offers.hpp"; } > build-linux/wire-baseline/site_offers.hpp
  cp native/test_site_offers.cpp build-linux/wire-baseline/test_site_offers.cpp
  timed site_offers_baseline_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native build-linux/wire-baseline/test_site_offers.cpp build-linux/descriptor.o -o build-linux/wire-baseline/test_site_offers
  baseline_rc=0
  build-linux/wire-baseline/test_site_offers --wire-contract > build-linux/wire-baseline/result.log 2>&1 || baseline_rc=$?
  cat build-linux/wire-baseline/result.log
  if [[ "$baseline_rc" != 1 ]] || ! grep -Fq 'WIRE-CONTRACT mismatch: https://example.test/?p=home&page=1' build-linux/wire-baseline/result.log; then
    echo 'Expected r355 URL regression was not reproduced' >&2
    exit 1
  fi
  echo 'WIRE-CONTRACT RED: exact r355 header rejected by same contract'
elif [[ "${GITHUB_ACTIONS:-}" == true ]]; then
  echo 'Required historical wire baseline missing' >&2
  exit 1
else
  echo 'Historical wire baseline unavailable (shallow local checkout); current contract executed'
fi
# Index re-probe eligibility (previously only exercised through the Windows worker IPC test).
timed catalog_index_plan_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native -I build-linux/sqlite native/test_catalog_index_plan.cpp build-linux/sqlite3.o build-linux/descriptor.o build-linux/utf8proc.o -lz -lcrypto -o build-linux/test_catalog_index_plan
timed catalog_index_plan_run build-linux/test_catalog_index_plan
timed site_search_job_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native -I build-linux/sqlite native/test_site_search_job.cpp build-linux/sqlite3.o build-linux/descriptor.o build-linux/utf8proc.o -lz -lcrypto -o build-linux/test_site_search_job
timed site_search_job_run build-linux/test_site_search_job
timed archive_resume_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native -I build-linux/sqlite native/test_archive_resume.cpp build-linux/sqlite3.o build-linux/descriptor.o build-linux/utf8proc.o "${unrar_objects[@]}" -lz -lcrypto -o build-linux/test_archive_resume
timed archive_resume_run build-linux/test_archive_resume
timed archive_progress_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native -I build-linux/sqlite native/test_archive_progress.cpp build-linux/sqlite3.o build-linux/descriptor.o build-linux/utf8proc.o -lz -lcrypto -o build-linux/test_archive_progress
timed archive_progress_run build-linux/test_archive_progress
timed site_allowance_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native -I build-linux/sqlite native/test_site_allowance.cpp build-linux/sqlite3.o build-linux/descriptor.o build-linux/utf8proc.o -lz -lcrypto -o build-linux/test_site_allowance
timed site_allowance_run build-linux/test_site_allowance
timed site_ledger_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native native/test_site_ledger.cpp -o build-linux/test_site_ledger
timed site_ledger_run build-linux/test_site_ledger
timed release_forms_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native native/test_release_forms.cpp build-linux/descriptor.o build-linux/utf8proc.o -lz -lcrypto -o build-linux/test_release_forms
timed release_forms_run build-linux/test_release_forms
timed entry_outcome_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native -I build-linux/sqlite native/test_entry_outcome.cpp build-linux/sqlite3.o build-linux/descriptor.o build-linux/utf8proc.o -lz -lcrypto -o build-linux/test_entry_outcome
timed entry_outcome_run build-linux/test_entry_outcome
timed picture_dates_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native -I build-linux/sqlite native/test_picture_dates.cpp build-linux/sqlite3.o build-linux/descriptor.o build-linux/utf8proc.o -lz -lcrypto -o build-linux/test_picture_dates
timed picture_dates_run build-linux/test_picture_dates
timed index_queue_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native native/test_index_queue.cpp -o build-linux/test_index_queue
timed index_queue_run build-linux/test_index_queue
timed worker_control_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native native/test_worker_control.cpp -o build-linux/test_worker_control
timed worker_control_run build-linux/test_worker_control
timed playlist_entry_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native native/test_playlist_entry.cpp -o build-linux/test_playlist_entry
timed playlist_entry_run build-linux/test_playlist_entry
timed catalog_queue_dispatch_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native -I build-linux/sqlite native/test_catalog_queue_dispatch.cpp build-linux/sqlite3.o build-linux/descriptor.o build-linux/utf8proc.o -lz -lcrypto -o build-linux/test_catalog_queue_dispatch
timed catalog_queue_dispatch_run build-linux/test_catalog_queue_dispatch
# Seek maps measured during playback, kept in the catalog and projected into each CUE track's .djt.
timed measured_seek_maps_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native -I build-linux/sqlite native/test_measured_seek_maps.cpp build-linux/sqlite3.o build-linux/descriptor.o build-linux/utf8proc.o -lz -lcrypto -o build-linux/test_measured_seek_maps
timed measured_seek_maps_run build-linux/test_measured_seek_maps
timed audio_bitrate_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native -I build-linux/sqlite native/test_audio_bitrate.cpp build-linux/sqlite3.o build-linux/descriptor.o build-linux/utf8proc.o -lz -lcrypto -o build-linux/test_audio_bitrate
timed audio_bitrate_run build-linux/test_audio_bitrate
timed release_date_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native -I build-linux/sqlite native/test_release_date.cpp build-linux/sqlite3.o build-linux/descriptor.o build-linux/utf8proc.o -lz -lcrypto -o build-linux/test_release_date
timed release_date_run build-linux/test_release_date
# Tests linked against the catalog, descriptor and archive objects; every failure is listed, then the run fails.
linked_failures=()
linked_test() {
  local name="$1"
  shift
  if ! timed "${name}_compile" "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 "-O$PORTABLE_CPP_OPT" -g0 -Wall -Wextra -Wpedantic -Werror -pthread \
      -I native -I build-linux -I build-linux/sqlite "native/test_$name.cpp" build-linux/sqlite3.o build-linux/descriptor.o \
      build-linux/utf8proc.o "${unrar_objects[@]}" -lz -lcrypto -o "build-linux/test_$name"; then
    linked_failures+=("$name (build)")
    return 0
  fi
  timed "${name}_run" "build-linux/test_$name" "$@" || linked_failures+=("$name (run)")
}
rm -rf build-linux/catalog-tags-layout.sqlite build-linux/checkpoint-index
mkdir -p build-linux/checkpoint-index
linked_test archive_digest
linked_test archive_job_plan
linked_test catalog_archive_dispatch
linked_test catalog_browse_step
linked_test catalog_chart_frontend
linked_test catalog_explicit_job_frontend
linked_test catalog_idle_details
linked_test catalog_idle_frontend
linked_test catalog_index_dispatch
linked_test catalog_schema_revision
linked_test catalog_offer_executor
linked_test catalog_robots_advisory
linked_test catalog_search_frontend
linked_test catalog_tags build-linux/catalog-tags-layout.sqlite layout-fixture
linked_test catalog_zip_range
linked_test cache_usage
linked_test checkpoint_index build-linux/checkpoint-index
linked_test deflate_stream
linked_test failure_report
linked_test hosts
linked_test idle_gate
linked_test mediafire_download_policy
linked_test mega_filename
linked_test mega_folder
linked_test mega_mac
linked_test mega_public
linked_test mega_transfer
linked_test mega_zip_catalog
linked_test site_layouts
linked_test whole_file_track
linked_test unpacker_listing
linked_test memory_window
linked_test live_view
linked_test menu_label
linked_test open_tracks
linked_test post_attempt_ledger
linked_test result_projection
linked_test start_sets
linked_test units
linked_test zip_inventory
linked_test zip_name_resolution
if (( ${#linked_failures[@]} )); then
  printf 'Linked tests failed:\n' >&2
  printf '  %s\n' "${linked_failures[@]}" >&2
  exit 1
fi
# Hand matchers that replaced std::regex, checked against the former regexes (test-only oracles).
timed hand_matchers_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O1 -g0 -Wall -Wextra -Wpedantic -Werror -I native native/test_hand_matchers.cpp -o build-linux/test_hand_matchers
timed hand_matchers_run build-linux/test_hand_matchers
timed decoder_budget_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O2 -Wall -Wextra -Wpedantic -Werror -I native native/test_mp3_startup.cpp -o build-linux/test_decoder_io_budget
timed decoder_budget_contract build-linux/test_decoder_io_budget
for contract in catalog_search_frontend catalog_chart_frontend catalog_explicit_job_frontend; do
  timed "${contract}_compile" "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native -I build-linux/sqlite "native/test_${contract}.cpp" build-linux/sqlite3.o -o "build-linux/test_${contract}"
  timed "${contract}_run" "build-linux/test_${contract}"
done
timed catalog_index_corpus_compile "$CXX" "${san[@]}" -Wshadow "${coverage_flags[@]}" -std=c++20 -O0 -g0 -Wall -Wextra -Wpedantic -Werror -pthread -I native -I build-linux/sqlite native/test_catalog_index_corpus.cpp build-linux/sqlite3.o build-linux/descriptor.o build-linux/utf8proc.o -lz -lcrypto -o build-linux/test_catalog_index_corpus
timed catalog_index_corpus_run build-linux/test_catalog_index_corpus
export DOUJINSTYLE_TEST_PUBLISHER="$PWD/build-linux/foo_doujinstyle_worker"
export LD_PRELOAD="$PWD/build-linux/libsqlite3.so${LD_PRELOAD:+:$LD_PRELOAD}"
"$PYTHON" -m tools.portable_test_suite --junit build-linux/quality/tests/portable.xml
"$PYTHON" native/pack_search_worker.py --inventory > build-linux/legacy-python-fixture-inventory.json
"$PYTHON" native/embed_worker.py --inventory > build-linux/python-inventory.json
"$PYTHON" - <<'__INVENTORY_PY__'
import json
from pathlib import Path
x=json.loads(Path('build-linux/python-inventory.json').read_text())
legacy=json.loads(Path('build-linux/legacy-python-fixture-inventory.json').read_text())
assert legacy['python_lines'] < 1083, legacy['python_lines']
assert legacy['fallback_python_lines'] == 0
assert x['python_lines'] == 0 and x['python_files'] == 0
print('Legacy parity fixture only:', legacy['python_lines'], 'lines (not shipped)')
assert x['fallback_python_lines'] == 0
print('Runtime Python:', x['python_lines'], 'lines; fallbacks:', x['fallback_python_lines'])
__INVENTORY_PY__
# Python guard (owner direction 2026-12-04: "Anything Python should be caught in CI/CD"; new tests
# are compiled C++). No Python file may be added: tools/python_files.txt lists the ones that exist
# and may only shrink. And nothing shipped starts a process but our own worker (one launch site).
git ls-files '*.py' | LC_ALL=C sort > build-linux/python-files.txt
added_python=$(LC_ALL=C comm -13 tools/python_files.txt build-linux/python-files.txt)
if [[ -n "$added_python" ]]; then
  printf 'New Python files are not allowed (write the test in C++):\n%s\n' "$added_python" >&2
  exit 1
fi
launch_sites=$(grep -rl --include='*.cpp' --include='*.hpp' 'CreateProcess' native | grep -vE '/test_[^/]*$|^native/(third_party|zlib|build)/' || true)
if [[ "$launch_sites" != "native/search.cpp" || $(grep -c 'CreateProcessW(' native/search.cpp) -ne 1 ]]; then
  printf 'Shipped code may start only its own worker (one CreateProcessW in native/search.cpp): %s\n' "$launch_sites" >&2
  exit 1
fi
echo "PYTHON-GUARD existing_python_files=$(wc -l < tools/python_files.txt) added=0 launch_sites=1"
# Time-boxed libFuzzer smoke of the archive/CUE/FLAC/descriptor/UnRAR parsers (CI runners only;
# the pinned fuzz runtime is privately unpacked, see tools/fuzz_portable.sh).
if [[ -n "${RUNNER_TEMP:-}" && "${PORTABLE_COVERAGE:-0}" != 1 ]]; then
  timed fuzz_smoke env CXX="$CXX" PYTHON="$PYTHON" tools/fuzz_portable.sh
fi
