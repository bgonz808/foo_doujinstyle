# Third-party source inventory (pre-release review)

- foobar2000 SDK: **not vendored**. Build uses an official SDK source archive
  supplied separately, pinned to the 2026-12-03 baseline with SHA-256
  `76c028ca824ef3ffd8f1339ea98c9cceebfce7f47aa5416ae0cdee7277e26150`.
  Its original license applies to SDK headers and compilation units.
- SQLite 3.54.1: `native/sqlite-amalgamation-3540100.zip` is the pinned
  upstream source archive for offline compilation. SQLite is public domain;
  do not confuse its ZIP with a compiled output or incidental cache.
- UnRAR 7.3.2 (decompression subset): `native/unrarsrc-7.3.2.tar.gz` is the pinned
  upstream source archive (SHA-256 `f61a1160d6e2ebbda2ad353c8e82f62ab4312f97fde23c6c2c982d25e0014f99`,
  identical to rarlab.com and Ubuntu's signed `unrar-nonfree_7.3.2.orig.tar.gz`). Rule-based
  vendoring, no patches: `native/unrar_source.py` verifies SHA-256/SHA3-256 and extracts only
  the declaration headers and decompression translation units; the I/O bridge
  (`native/rar_unpack.cpp`) is first-party. Linked into the worker, for bounded
  in-memory decoding of small members (CUE sheets, covers) and of the first bytes of compressed tracks, and into
  the component, which decodes a compressed RAR track while it plays. License: UnRAR license (freeware;
  may not be used to re-create the RAR compression algorithm); its text
  (`native/third_party/unrar/license.txt`, pinned to the archive's `license.txt`) ships in the
  component package as `LICENSE.unrar`. **Not yet in the generated SPDX source inventory**
  (`tools/source_sbom.py`): the host-trace-contract workflow pins exactly four packages, and
  changing a workflow needs owner authorization. PROPOSAL: add `unrar-source` 7.3.2 and pin five.
- nlohmann/json: `native/third_party/json.hpp`, MIT; see
  `native/third_party/LICENSE.nlohmann-json`.
- utf8proc: `native/third_party/utf8proc/`, MIT plus required Unicode-data notices;
  see its `LICENSE.md`.
- zlib: interface headers in `native/zlib/`; the component normally uses
  the host's zlib. Review any separately distributed zlib source or DLL license.

A dependency review is required before promoting any WIP binary to a public
release. The MIT root license covers first-party code, not third-party code or
music/artwork from upstream providers.
