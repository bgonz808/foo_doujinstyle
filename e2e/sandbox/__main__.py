"""python -m e2e.sandbox: saved lists run in the sandbox player on one build or several.

    make-list NAME --library DIR --catalog FILE --seed N --albums N
    keep-build LABEL (--package FILE | --built DIR)
    capture NAME                    after a build has published the list's albums in the sandbox
    run NAME ARM [ARM ...]          ARM is a kept build's label; LABEL:keep leaves the files as the last arm left them
    compare NAME FIRST SECOND       two arms' results, start by start
    compare-drop LABEL [LABEL ...]  one list address dropped by each kept build from the same starting state,
                                    the catalog first knowing nothing of its releases and then again
"""
from __future__ import annotations

import argparse
from pathlib import Path
import shutil

from e2e.sandbox import drops, lists, paths, player, report

REPAIR_ON_PLAY = "doujinstyle.repair_played_release"


def run(name: str, arms: list[str], gap: float) -> None:
    results = paths.lists() / name / "results"
    results.mkdir(parents=True, exist_ok=True)
    tracks_folder = paths.data() / "Tracks"
    for number, arm in enumerate(arms, start=1):
        label, _, keep = arm.partition(":")
        lists.install_build(label)
        if not keep:
            lists.restore(name)
        player.set_checkbox(REPAIR_ON_PLAY, False)
        tracks = [next(tracks_folder.rglob(stem + ".djt")) for album in lists.plays(name) for stem in album]
        print(f"=== arm {number} | build {label} | " + ("files as the last arm left them" if keep else "starting state restored") +
              f" | {len(tracks)} starts, {gap:g} s apart")
        probes = player.play_sequence(tracks, gap)
        session = player.newest_session()
        shutil.copyfile(session, results / f"{number}-{arm.replace(':', '-')}.tsv")
        print("   " + probes.line())
        for line in report.summarise(report.read_rows(session)).lines():
            print("   " + line)
        with_field, of = lists.healed(name)
        print(f"   references of the list carrying a healed field afterwards: {with_field} of {of}")


def compare(name: str, first: str, second: str) -> None:
    results = paths.lists() / name / "results"
    for pairing in report.pair(report.read_rows(results / f"{first}.tsv"), report.read_rows(results / f"{second}.tsv"),
                               lists.plays(name)):
        print(pairing.line())


def main() -> None:
    parser = argparse.ArgumentParser(prog="python -m e2e.sandbox", description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    make = commands.add_parser("make-list")
    make.add_argument("name")
    make.add_argument("--library", type=Path, required=True)
    make.add_argument("--catalog", type=Path, required=True)
    make.add_argument("--seed", type=int, required=True)
    make.add_argument("--albums", type=int, required=True)
    keep = commands.add_parser("keep-build")
    keep.add_argument("label")
    source = keep.add_mutually_exclusive_group(required=True)
    source.add_argument("--package", type=Path)
    source.add_argument("--built", type=Path)
    commands.add_parser("capture").add_argument("name")
    running = commands.add_parser("run")
    running.add_argument("name")
    running.add_argument("arms", nargs="+")
    running.add_argument("--gap", type=float, default=4.0)
    comparing = commands.add_parser("compare")
    comparing.add_argument("name")
    comparing.add_argument("first")
    comparing.add_argument("second")
    dropping = commands.add_parser("compare-drop")
    dropping.add_argument("labels", nargs="+")
    dropping.add_argument("--address", default=drops.SEVEN_RELEASES)
    dropping.add_argument("--seconds", type=float, default=75.0)
    args = parser.parse_args()
    if args.command == "make-list":
        print(lists.make(args.name, args.library, args.catalog, args.seed, args.albums))
    elif args.command == "keep-build":
        print(lists.keep_build(args.label, args.package, args.built))
    elif args.command == "capture":
        print(f"captured {lists.capture(args.name)} references")
    elif args.command == "run":
        run(args.name, args.arms, args.gap)
    elif args.command == "compare-drop":
        drops.compare(args.labels, args.address, args.seconds)
    else:
        compare(args.name, args.first, args.second)


if __name__ == "__main__":
    main()
