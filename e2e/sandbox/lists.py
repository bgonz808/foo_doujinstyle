"""Saved lists of tracks to play, and the starting state each run of a list is put back to.

A list is albums drawn with a seed, in a random order, with the tracks to start from each. Beside it are kept the
albums' references as the publisher placed them (without the fields a newer build adds) and the catalog that
remembers those placements, so two builds can be given exactly the same files.
"""
from __future__ import annotations

from dataclasses import dataclass
import json
from pathlib import Path
import random
import shutil
import sqlite3
import zipfile

from e2e.sandbox import paths

HEALED_FIELDS = (b"MEMBER_AT=",)


def field(text: str, key: str) -> str:
    return next((line.split("=", 1)[1] for line in text.splitlines() if line.startswith(key + "=")), "")


def release_of(name: str) -> str:
    return name.split("-", 1)[0]


@dataclass
class Album:
    release: str
    play: list[str]


def choose(by_release: dict[str, list[str]], seed: int, count: int) -> list[Album]:
    """`count` albums at random in a random order, each with its first track and one other. `by_release` maps a
    release to its tracks' reference stems in playing order. The same seed and input give the same list."""
    rng = random.Random(seed)
    chosen = rng.sample(sorted(by_release, key=lambda release: (len(release), release)), count)
    albums = []
    for release in chosen:
        order = by_release[release]
        albums.append(Album(release, [order[0]] + ([rng.choice(order[1:])] if len(order) > 1 else [])))
    return albums


def playing_order(texts: dict[str, str]) -> list[str]:
    """Reference stems by disc, then track number, then name."""
    def key(stem: str) -> tuple[str, str, str]:
        text = texts[stem]
        return field(text, "DISCNUMBER").zfill(3), field(text, "TRACKNUMBER").split("/")[0].zfill(4), stem
    return sorted(texts, key=key)


def without_healed_fields(content: bytes) -> bytes:
    return b"\n".join(line for line in content.split(b"\n") if not line.startswith(HEALED_FIELDS))


def backup(source: Path, target: Path) -> None:
    target.unlink(missing_ok=True)
    reading = sqlite3.connect(f"file:{source.as_posix()}?mode=ro", uri=True)
    writing = sqlite3.connect(target)
    try:
        reading.backup(writing)
    finally:
        writing.close()
        reading.close()


def make(name: str, library: Path, catalog: Path, seed: int, count: int) -> Path:
    """A list drawn from a library of published references (read only), with a snapshot of its catalog."""
    by_release: dict[str, dict[str, str]] = {}
    for path in library.rglob("*.djt"):
        by_release.setdefault(release_of(path.name), {})[path.stem] = path.read_text(encoding="utf-8", errors="replace")
    albums = choose({release: playing_order(texts) for release, texts in by_release.items()}, seed, count)
    folder = paths.lists() / name
    folder.mkdir(parents=True, exist_ok=True)
    described = []
    for album in albums:
        texts = by_release[album.release]
        first = texts[album.play[0]]
        url = field(first, "URL")
        described.append({"release": album.release, "album": field(first, "ALBUM"), "tracks": len(texts),
                          "host": "MEGA" if "mega.nz" in url else "MediaFire" if "mediafire" in url else "other",
                          "container": field(first, "ARCHIVE_CONTAINER") or "zip", "codec": field(first, "CODEC"),
                          "play": album.play})
    (folder / "list.json").write_text(json.dumps({"name": name, "seed": seed, "albums": described}, ensure_ascii=False, indent=1),
                                      encoding="utf-8")
    backup(catalog, folder / "catalog.sqlite")
    return folder


def load(name: str) -> dict:
    return json.loads((paths.lists() / name / "list.json").read_text(encoding="utf-8"))


def plays(name: str) -> list[list[str]]:
    return [album["play"] for album in load(name)["albums"]]


def references_of(name: str) -> list[Path]:
    tracks = paths.data() / "Tracks"
    return [path for album in load(name)["albums"] for path in tracks.rglob(f"{album['release']}-*.djt")]


def capture(name: str) -> int:
    """Keeps the list's references as the sandbox's publisher placed them, without the healed fields, and the
    sandbox catalog. Run once after a build has published the list's albums in the sandbox."""
    folder = paths.lists() / name
    out = folder / "published"
    shutil.rmtree(out, ignore_errors=True)
    tracks = paths.data() / "Tracks"
    kept = 0
    for path in references_of(name):
        target = out / path.relative_to(tracks)
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(without_healed_fields(path.read_bytes()))
        kept += 1
    backup(paths.data() / "doujin.sqlite", folder / "catalog-published.sqlite")
    return kept


def restore(name: str) -> None:
    """Puts the captured references and catalog back, so a run starts from the same files as every other."""
    folder = paths.lists() / name
    tracks = paths.data() / "Tracks"
    for path in references_of(name):
        path.unlink()
    for path in (folder / "published").rglob("*.djt"):
        target = tracks / path.relative_to(folder / "published")
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(path, target)
    for extra in ("doujin.sqlite-wal", "doujin.sqlite-shm"):
        (paths.data() / extra).unlink(missing_ok=True)
    shutil.copyfile(folder / "catalog-published.sqlite", paths.data() / "doujin.sqlite")


def healed(name: str) -> tuple[int, int]:
    """How many of the list's references carry a healed field, of how many."""
    references = references_of(name)
    return sum(any(b"\n" + marker in path.read_bytes() for marker in HEALED_FIELDS) for path in references), len(references)


def keep_build(label: str, package: Path | None = None, built: Path | None = None) -> Path:
    """Keeps a build's x64 player files under a label: from a component package, or from a build folder."""
    target = paths.builds() / label
    target.mkdir(parents=True, exist_ok=True)
    if package:
        with zipfile.ZipFile(package) as archive:
            for member in archive.namelist():
                if member.lower().startswith("x64/") and member.lower().endswith((".dll", ".exe")):
                    (target / Path(member).name).write_bytes(archive.read(member))
    elif built:
        for name in ("foo_doujinstyle.dll", "foo_doujinstyle_worker.exe"):
            shutil.copyfile(built / name, target / name)
    return target


def install_build(label: str) -> None:
    for name in ("foo_doujinstyle.dll", "foo_doujinstyle_worker.exe"):
        shutil.copyfile(paths.builds() / label / name, paths.component() / name)
