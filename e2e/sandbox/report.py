"""What a run's session statistics say: starts, bands, requests, and one run against another start by start."""
from __future__ import annotations

import csv
from collections import Counter
from dataclasses import dataclass
from pathlib import Path
import statistics

START_KINDS = ("Whole file", "CUE track")
BANDS = ((500_000, "<=0.5s"), (1_000_000, "<=1s"), (2_000_000, "<=2s"), (5_000_000, "<=5s"), (float("inf"), ">5s"))
MIB = 1024 * 1024


def read_rows(path: Path) -> list[dict[str, str]]:
    with path.open(encoding="utf-8", errors="replace", newline="") as handle:
        return list(csv.DictReader(handle, delimiter="\t", quoting=csv.QUOTE_NONE))


def band(microseconds: float) -> str:
    return next(label for limit, label in BANDS if microseconds <= limit)


def reference_stem(row: dict[str, str]) -> str:
    return row["reference"].replace("\\", "/").rsplit("/", 1)[-1].rsplit(".", 1)[0]


def link_resolution(row: dict[str, str]) -> int:
    return int(row["stages"].split(",")[0]) if row.get("stages") else 0


@dataclass
class Summary:
    starts: int
    outcomes: dict[str, int]
    median_us: float | None
    worst_us: int | None
    median_after_link_us: float | None
    bands: dict[str, int]
    median_requests: float | None
    requests: int
    megabytes: float
    streams: int

    def lines(self) -> list[str]:
        other = ", ".join(f"{name} {count}" for name, count in self.outcomes.items() if name != "completed")
        out = [f"starts {self.starts}: completed {self.outcomes.get('completed', 0)}" + (f", {other}" if other else "")]
        if self.median_us is not None:
            shown = " ".join(f"{label}:{self.bands[label]}" for _, label in BANDS if self.bands.get(label))
            out.append(f"first audio: median {self.median_us / 1000:.0f} ms, worst {self.worst_us / 1000:.0f} ms | "
                       f"after link resolution: median {self.median_after_link_us / 1000:.0f} ms | {shown}")
            out.append(f"requests per start: median {self.median_requests:g}")
        out.append(f"session: {self.requests} requests, {self.megabytes:.0f} MiB, {self.streams} streams")
        return out


def summarise(rows: list[dict[str, str]]) -> Summary:
    starts = [row for row in rows if row["kind"] in START_KINDS]
    done = [row for row in starts if row["outcome"] == "completed"]
    times = sorted(int(row["value"]) for row in done)
    requests = [row for row in rows if row["kind"] == "Request"]
    return Summary(
        starts=len(starts),
        outcomes=dict(Counter(row["outcome"] for row in starts)),
        median_us=statistics.median(times) if times else None,
        worst_us=times[-1] if times else None,
        median_after_link_us=statistics.median(int(row["value"]) - link_resolution(row) for row in done) if done else None,
        bands=dict(Counter(band(time) for time in times)),
        median_requests=statistics.median(int(row["requests"]) for row in done) if done else None,
        requests=len(requests),
        megabytes=sum(int(row["bytes"]) for row in requests) / MIB,
        streams=sum(row["category"] == "Streamed" for row in requests),
    )


def first_starts(rows: list[dict[str, str]]) -> dict[str, tuple[int, int]]:
    """Each track's first completed start: microseconds after link resolution, and its requests."""
    out: dict[str, tuple[int, int]] = {}
    for row in rows:
        if row["kind"] in START_KINDS and row["outcome"] == "completed":
            out.setdefault(reference_stem(row), (int(row["value"]) - link_resolution(row), int(row["requests"])))
    return out


@dataclass
class Pairing:
    group: str
    count: int
    median_a_us: float
    median_b_us: float
    median_requests_a: float
    median_requests_b: float
    slower: int

    def line(self) -> str:
        return (f"{self.group}: n={self.count}  median {self.median_a_us / 1000:.0f} -> {self.median_b_us / 1000:.0f} ms  "
                f"requests {self.median_requests_a:g} -> {self.median_requests_b:g}  slower in the second: {self.slower}")


def pair(a: list[dict[str, str]], b: list[dict[str, str]], plays: list[list[str]], margin: float = 1.15) -> list[Pairing]:
    """Two runs of one list compared by track, apart for the first track played of an album and those after it.
    `plays` is each album's tracks in the order played. A start counts as slower past `margin` and 30 ms."""
    first, second = first_starts(a), first_starts(b)
    groups: dict[str, list[tuple[int, int, int, int]]] = {"first track of its album": [], "a following track": []}
    for album in plays:
        for position, stem in enumerate(album):
            if stem in first and stem in second:
                key = "first track of its album" if position == 0 else "a following track"
                groups[key].append((*first[stem], *second[stem]))
    out = []
    for name, rows in groups.items():
        if rows:
            out.append(Pairing(name, len(rows), statistics.median(r[0] for r in rows), statistics.median(r[2] for r in rows),
                               statistics.median(r[1] for r in rows), statistics.median(r[3] for r in rows),
                               sum(r[2] > r[0] * margin and r[2] > r[0] + 30_000 for r in rows)))
    return out
