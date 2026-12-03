"""Unpack the checksum-pinned UnRAR 7.3.2 decompression subset for native builds.

Rule-based vendoring, no patches: the upstream tarball is verified (SHA-256 and SHA3-256),
then only the declaration headers and the decompression translation units listed below are
written out, byte-identical. Archive creation, file I/O, console, encryption key derivation
and command-line code are never extracted; the I/O bridge is first-party (rar_unpack.cpp).
"""
from hashlib import sha256, sha3_256
from pathlib import Path
import sys
import tarfile

ARCHIVE = "unrarsrc-7.3.2.tar.gz"
SHA256 = "f61a1160d6e2ebbda2ad353c8e82f62ab4312f97fde23c6c2c982d25e0014f99"
SHA3 = "d1c45555dbd9eb385c019b8ab8a0143a7ab103913580c6b7ac4c0a07ff57d11d"
SIZE = 281897

# Decompression translation units (unpack.cpp #includes coder, suballoc, model, unpack15/20/30/50,
# unpack50frag, unpack50mt and unpackinline). The thread pool and large-page allocator are
# required by the Unpack class layout under RAR_SMP; only one decoding thread is ever used.
# largepage.cpp is not extracted: the bridge keeps large pages disabled (upstream default).
SOURCES = (
    "unpack.cpp", "coder.cpp", "suballoc.cpp", "model.cpp", "unpackinline.cpp", "unpack15.cpp",
    "unpack20.cpp", "unpack30.cpp", "unpack50.cpp", "unpack50frag.cpp", "unpack50mt.cpp",
    "rarvm.cpp", "getbits.cpp", "crc.cpp", "threadpool.cpp", "threadmisc.cpp",
    "global.cpp", "hash.cpp", "blake2s.cpp", "blake2s_sse.cpp", "blake2sp.cpp",
)
# Translation units compiled into the static library (the rest are #included by these).
# ComprDataIO embeds DataHash members, hence hash/blake2s; the bridge never hashes.
COMPILE = ("unpack.cpp", "rarvm.cpp", "getbits.cpp", "crc.cpp", "threadpool.cpp", "global.cpp", "hash.cpp",
           "blake2s.cpp")
NOTICES = ("license.txt", "acknow.txt", "readme.txt")


def members():
    path = Path(__file__).with_name(ARCHIVE)
    data = path.read_bytes()
    if len(data) != SIZE or sha256(data).hexdigest() != SHA256 or sha3_256(data).hexdigest() != SHA3:
        raise ValueError("UnRAR 7.3.2 source archive checksum mismatch")
    with tarfile.open(path, "r:gz") as archive:
        for info in archive.getmembers():
            name = info.name
            if not info.isfile() or not name.startswith("unrar/") or name.count("/") != 1:
                continue
            base = name[len("unrar/"):]
            if base.endswith(".hpp") or base in SOURCES or base in NOTICES:
                yield base, archive.extractfile(info).read()


def prepare(output):
    output.mkdir(parents=True, exist_ok=True)
    written = set()
    for base, data in members():
        destination = output / base
        if not destination.exists() or destination.read_bytes() != data:
            destination.write_bytes(data)
        written.add(base)
    missing = [name for name in SOURCES + NOTICES if name not in written]
    if missing:
        raise ValueError("UnRAR source subset incomplete: " + ", ".join(missing))


def license_notice(destination):
    """The UnRAR license must accompany distributed binaries (its own terms)."""
    for base, data in members():
        if base == "license.txt":
            destination.write_bytes(data)
            return
    raise ValueError("UnRAR license notice missing from the pinned source archive")


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--license":
        license_notice(Path(sys.argv[2]))
    else:
        prepare(Path(sys.argv[1]))
