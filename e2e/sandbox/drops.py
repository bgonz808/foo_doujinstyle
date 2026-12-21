"""One site address dropped on the sandbox player by kept builds, from the same starting state.

The address is a list the sandbox catalog has seen before, so its releases are known without asking the site. For each
build the sandbox's data is replaced by a copy with everything about those releases taken out, and the address is
dropped twice: once with the catalog knowing nothing of them, and again straight after. Each pass says when the
releases had their tracks and what was asked of the site. The sandbox's own data is set aside for the run and put
back at the end.
"""
from __future__ import annotations

from dataclasses import dataclass, field
import json
import re
from pathlib import Path
import shutil
import sqlite3
import threading
import time

from e2e.sandbox import lists, paths, player

# A search whose one page lists seven releases, five kept on MediaFire and two on MEGA.
SEVEN_RELEASES = "https://doujinstyle.com/?p=search&source=1&type=blanket&result=hukagyaku&page=0"


def releases_listed(catalog: Path, address: str) -> list[int]:
    """The releases the catalog saw on the list page, in the page's order."""
    db = sqlite3.connect(f"file:{catalog.as_posix()}?mode=ro", uri=True)
    try:
        row = db.execute("SELECT snapshot FROM pages WHERE url=?", (address,)).fetchone()
    finally:
        db.close()
    if not row:
        raise SystemExit(f"the sandbox catalog has not listed {address}; drop it once first")
    return [release["id"] for release in json.loads(row[0])["releases"]]


def take_out(folder: Path, address: str, releases: list[int]) -> int:
    """Removes what a copy of the sandbox's data holds of the releases and of the list page; returns the files removed."""
    db = sqlite3.connect(folder / "doujin.sqlite")
    marks = ",".join("?" * len(releases))
    tables = {row[0] for row in db.execute("SELECT name FROM sqlite_master WHERE type='table'")}
    copies = [row[0] for row in db.execute(f"SELECT DISTINCT copy_id FROM release_copies WHERE release_id IN ({marks})", releases)]
    db.execute(f"DELETE FROM release_copies WHERE release_id IN ({marks})", releases)
    if copies:
        db.execute(f"DELETE FROM copies WHERE id IN ({','.join('?' * len(copies))}) "
                   "AND id NOT IN (SELECT copy_id FROM release_copies)", copies)
    db.execute(f"DELETE FROM releases WHERE id IN ({marks})", releases)
    for table in ("tracklists", "catalog_post_attempts", "catalog_lookup_claims"):
        if table in tables and "release_id" in [row[1] for row in db.execute(f"PRAGMA table_info({table})")]:
            db.execute(f"DELETE FROM {table} WHERE release_id IN ({marks})", releases)
    for release in releases:
        if "published_references" in tables:
            db.execute("DELETE FROM published_references WHERE filename LIKE ?", (f"{release}-%",))
        if "picture_dates" in tables:
            db.execute("DELETE FROM picture_dates WHERE name LIKE ?", (f"{release}.%",))
        if "page_fetches" in tables:
            db.execute("DELETE FROM page_fetches WHERE url LIKE ?", (f"%p=page&type=1&id={release}",))
    db.execute("DELETE FROM pages WHERE url=?", (address,))
    if "page_fetches" in tables:
        db.execute("DELETE FROM page_fetches WHERE url=?", (address,))
    if "site_allowance" in tables:
        db.execute("DELETE FROM site_allowance")
    db.commit()
    db.execute("PRAGMA wal_checkpoint(TRUNCATE)")
    db.close()
    removed = 0
    for release in releases:
        found = list((folder / "Tracks").rglob(f"{release}-*.djt")) if (folder / "Tracks").is_dir() else []
        found += [path for path in (folder / "Artwork").glob(f"{release}*") if path.name[len(str(release)):][:1] in ".-"] \
            if (folder / "Artwork").is_dir() else []
        for path in found:
            path.unlink()
            removed += 1
    (folder / "site-requests.tsv").write_bytes(b"")
    return removed


@dataclass
class Asked:
    """What one pass asked of the site, from its part of the request record."""
    by_kind: dict[str, int] = field(default_factory=dict)
    not_asked: dict[str, int] = field(default_factory=dict)
    refused: int = 0
    connections: int = 0
    not_modified: int = 0
    named_page: int | None = None   # None: the build does not record it
    spread_seconds: float = 0.0

    @property
    def requests(self) -> int:
        return sum(self.by_kind.values())


def asked(lines: list[str]) -> Asked:
    out = Asked()
    worker_starts = []
    for line in lines:
        row = line.split("\t")
        if len(row) < 10:
            continue
        if row[4] == "not asked":
            out.not_asked[row[9]] = out.not_asked.get(row[9], 0) + 1
            continue
        if row[4].endswith(" job"):
            continue
        out.by_kind[row[4]] = out.by_kind.get(row[4], 0) + 1
        out.refused += row[6] == "0" and row[7] != "0"
        out.not_modified += row[6] == "304"
        out.connections += len(row) > 10 and row[10] == "1"
        if len(row) > 12:
            out.named_page = (out.named_page or 0) + (row[12] == "1")
        if row[2] == "worker":
            worker_starts.append(int(row[0]))
    if worker_starts:
        out.spread_seconds = (max(worker_starts) - min(worker_starts)) / 1000
    return out


def _published(releases: list[int]) -> int:
    tracks = paths.data() / "Tracks"
    return sum(any(tracks.rglob(f"{release}-*.djt")) for release in releases)


def _on_playlist(releases: list[int]) -> tuple[int, int]:
    """Tracks of the releases the saved playlists hold, and entries still standing for a release."""
    text = "".join(path.read_bytes().decode("utf-8", "replace") for path in (paths.profile() / "playlists-v2.0").glob("*.fplite"))
    tracks = sum(len(set(re.findall(rf"[\\/]({release}-[0-9a-f]{{24}}\.djt)", text))) for release in releases)
    return tracks, len(set(re.findall(r"foo_doujinstyle:https://doujinstyle\.com/\?p=page&type=1&id=(\d+)", text)))


def one_pass(address: str, releases: list[int], seconds: float) -> None:
    record = paths.data() / "site-requests.tsv"
    before = record.stat().st_size if record.exists() else 0
    samples: list[tuple[float, int]] = []
    stop, began = threading.Event(), time.perf_counter()

    def sampling() -> None:
        last = None
        while not stop.is_set():
            now = _published(releases)
            if now != last:
                samples.append((time.perf_counter() - began, now))
                last = now
            stop.wait(0.5)

    threading.Thread(target=sampling, daemon=True).start()
    probes = player.drive([('/command:"Clear"', 1.5), (f'/add "{address}"', 0.2)], seconds)
    stop.set()
    samples.append((time.perf_counter() - began, _published(releases)))
    lines: list[str] = []
    if record.exists():
        with record.open("rb") as handle:
            handle.seek(before)
            lines = handle.read().decode("utf-8", "replace").splitlines()
    told = asked(lines)
    most = max(count for _, count in samples)
    first = next((at for at, count in samples if count > 0), None)
    last = next((at for at, count in samples if count == most), None) if most else None
    print(f"      releases with tracks: {most} of {len(releases)}" +
          (f"; the first at {first:.1f} s, the last at {last:.1f} s" if first is not None and last is not None else ""))
    files = sum(len(list((paths.data() / "Tracks").rglob(f"{release}-*.djt"))) for release in releases)
    tracks, entries = _on_playlist(releases)
    print(f"      tracks on the playlist: {tracks} of the {files} published" + ("" if tracks == files else "  <-- NOT ALL") +
          f"; entries left {entries}")
    print(f"      requests {told.requests}: " + ", ".join(f"{kind} {count}" for kind, count in sorted(told.by_kind.items())))
    print(f"      refused {told.refused}; connections opened {told.connections}; answered not modified {told.not_modified}; "
          f"named their page {'not recorded by this build' if told.named_page is None else told.named_page}; "
          f"the worker's requests spread over {told.spread_seconds:.1f} s")
    if told.not_asked:
        print("      not asked: " + ", ".join(f"{why} {count}" for why, count in sorted(told.not_asked.items())))
    print("      " + probes.line())


def compare(labels: list[str], address: str, seconds: float) -> None:
    data = paths.data()
    if paths.winreads().find(paths.player_like()) is not None:
        raise SystemExit("the sandbox player is running")
    releases = releases_listed(data / "doujin.sqlite", address)
    stamp = time.strftime("%Y%m%d-%H%M%S")
    aside, fixture = data.with_name(f"{data.name}.kept-{stamp}"), data.with_name(f"{data.name}.fixture-{stamp}")
    shutil.copytree(data, fixture)
    removed = take_out(fixture, address, releases)
    print(f"fixture: {len(releases)} releases {releases}; {removed} files taken out")
    data.rename(aside)
    try:
        for label in labels:
            if data.exists():
                shutil.rmtree(data)
            shutil.copytree(fixture, data)
            lists.install_build(label)
            print(f"=== build {label}")
            print("   first pass (the catalog knows nothing of these releases):")
            one_pass(address, releases, seconds)
            print("   second pass (straight after):")
            one_pass(address, releases, min(seconds, 25.0))
    finally:
        if data.exists():
            shutil.rmtree(data)
        aside.rename(data)
        shutil.rmtree(fixture, ignore_errors=True)
        lists.install_build(labels[-1])
        print(f"the sandbox's own data is back in place; build {labels[-1]} is installed")
