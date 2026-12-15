# foo_doujinstyle

[foobar2000](https://www.foobar2000.org/) 2.x component (Windows: x86, x64, ARM64EC). Searches DoujinStyle releases and plays tracks directly from the hosted archives by HTTP range, without downloading them. Not affiliated with DoujinStyle.

## What it does

- Search, monthly and all-time charts; artwork, tags and track lists per release.
- Indexes remote archives in place: ZIP (stored and deflated), RAR4/RAR5 (stored members). Hosts: MediaFire, public MEGA links.
- Publishes one small `.djt` reference per track into a Media Library folder. Playing one streams that archive member through the installed decoders, seekable.
- Single-file images with a cue sheet are published as separate tracks.
- Local SQLite catalog; metadata refresh and repair from the context menu.
- Preferences → Tools → DoujinStyle: paths, HTTP versions, per-session latency and cache statistics.

Not handled: compressed, solid, encrypted or multi-volume RAR audio; 7z.

Entry point: **Library → Search DoujinStyle…**

## Status

Pre-release, 0.2.0-dev. No public builds yet.

## Project

- [Issues](https://github.com/bgonz808/foo_doujinstyle/issues)
- [Building](docs/BUILDING.md)
- [Security policy](SECURITY.md)
- [License](LICENSE) (MIT)
