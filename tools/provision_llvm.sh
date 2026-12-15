#!/usr/bin/env bash
# The Linux compiler, analyzer, coverage tools and sanitizer runtimes from LLVM's official release archive, pinned by
# SHA-256 and size. The archive is checked before anything is read from it; only the named tools and the compiler's own
# resource directory are written (about 0.6 of its 11.8 GiB). No package is installed and no maintainer script runs.
# A release archive stays published; the apt.llvm.org snapshot feed pinned before did not.
# The hosted runner base supplies OpenSSL/zlib/Python development prerequisites.
set -euo pipefail
mode="${1:?usage: provision_llvm.sh compile|analysis|all}"
case "$mode" in
  compile|analysis|all) ;;
  *) echo "Invalid LLVM provisioning mode: $mode" >&2; exit 2 ;;
esac
: "${RUNNER_TEMP:?requires isolated runner temp}"
[[ "$(uname -m)" == x86_64 ]]
. /etc/os-release
[[ "$ID" == ubuntu && "$VERSION_CODENAME" == noble ]]
version='23.1.7'
major="${version%%.*}"
asset="LLVM-$version-Linux-X64.tar.zst"
url="https://github.com/llvm/llvm-project/releases/download/llvmorg-$version/$asset"
sha256='bfee2ae6c504a25959214f4af7bfaa7e29b4aaef54f98f59daa3385449c5baf0'
size=1201033408
baseline=(libssl-dev zlib1g-dev)
if [[ "$mode" == compile || "$mode" == all ]]; then baseline+=(python3-venv); fi
for package in "${baseline[@]}"; do
  status="$(dpkg-query -W -f='${Status} ${Version}' "$package")"
  [[ "$status" == 'install ok installed '* ]] || { echo "Missing runner prerequisite $package" >&2; exit 1; }
  echo "RUNNER-INPUT $package $status"
done
command -v zstd >/dev/null || { echo 'Missing runner prerequisite zstd' >&2; exit 1; }
root="$RUNNER_TEMP/llvm-$version"
tools=(clang clang++ "clang-$major" llvm-cov llvm-profdata llvm-symbolizer)
if [[ "$mode" == analysis || "$mode" == all ]]; then tools+=(clang-tidy); fi
start=$SECONDS
ready=true
for tool in "${tools[@]}"; do [[ -x "$root/bin/$tool" ]] || ready=false; done
if [[ "$ready" != true ]]; then
  archive="$RUNNER_TEMP/$asset"
  curl --fail --location --silent --show-error --proto '=https' --tlsv1.2 "$url" -o "$archive"
  echo "PROVISION-METRIC stage=download seconds=$((SECONDS-start)) mode=$mode"
  [[ "$(stat -c %s "$archive")" == "$size" ]] || { echo 'LLVM archive size mismatch' >&2; exit 1; }
  echo "$sha256  $archive" | sha256sum --check --status || { echo 'LLVM archive digest mismatch' >&2; exit 1; }
  # Only now is the archive read: the tools by name, and the compiler's resource directory (its headers and runtimes).
  members=()
  for tool in "${tools[@]}"; do members+=("LLVM-$version-Linux-X64/bin/$tool"); done
  members+=("LLVM-$version-Linux-X64/lib/clang/$major")
  extract_start=$SECONDS
  rm -rf "$root" && mkdir -p "$root"
  zstd --decompress --long=31 --stdout "$archive" | tar -x -C "$root" --strip-components=1 --no-same-owner "${members[@]}"
  rm -f "$archive"
  echo "PROVISION-METRIC stage=extract seconds=$((SECONDS-extract_start)) mode=$mode"
else
  echo 'PROVISION-METRIC stage=already-provisioned seconds=0'
fi
# The names the jobs call, as the versioned packages had them.
for tool in clang++ clang-tidy llvm-cov llvm-profdata llvm-symbolizer; do
  if [[ -x "$root/bin/$tool" ]]; then ln -sf "$tool" "$root/bin/$tool-$major"; fi
done
export PATH="$root/bin:$PATH"
if [[ -n "${GITHUB_PATH:-}" ]]; then echo "$root/bin" >> "$GITHUB_PATH"; fi
echo "LLVM-INPUT $asset sha256=$sha256 size=$size"
"clang++-$major" --version | grep -E "clang version ${version//./[.]}([[:space:]]|\$)"
if [[ "$mode" == analysis || "$mode" == all ]]; then
  "clang-tidy-$major" --version | grep -E "version ${version//./[.]}([[:space:]]|\$)"
fi
echo "PROVISION-METRIC stage=total seconds=$((SECONDS-start)) mode=$mode"
