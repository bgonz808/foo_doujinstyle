# Sandbox end-to-end runs (#194)

A portable foobar2000 with its own profile, started on a hidden desktop with silent output, plays saved lists of
tracks against the real hosts while its main window is probed. It is run by hand on a developer's PC. The player
used for listening is never touched: the runner starts and ends only processes under the sandbox's folder.

`e2e/host` is the other end-to-end lane: an isolated guest with no network. This one exists for what that cannot
show: time to first audio on real links, what a build downloads, and whether the player stays responsive while the
listener skips between releases.

## What it needs

- The sandbox player: a portable foobar2000 under `%LOCALAPPDATA%\foo_doujinstyle-dev\fb2k-helper` (or under
  `DOUJIN_SANDBOX_ROOT`), with this component installed in its profile.
- fb2k-trace's `winreads` module for the hidden desktop and process matching: `FB2K_TRACE_SRC`, or its usual place
  under `%LOCALAPPDATA%\dev-toolchains`. It is imported, not copied.

## A saved list

Albums drawn with a seed, in a random order, with the tracks to start from each (the first, and one other).

    py -3 -m e2e.sandbox make-list NAME --library <published tracks folder> --catalog <catalog file> --seed N --albums N

Both are only read. The list, and a snapshot of the catalog, are written under the sandbox root's `lists\NAME`.

Two builds are only comparable from the same files, and a build may rewrite references as it plays. So once a
build has published the list's albums in the sandbox:

    py -3 -m e2e.sandbox capture NAME

keeps each reference where the publisher placed it, without the fields a newer build adds, and the catalog that
remembers those placements. Every run puts that state back first.

## Running it

    py -3 -m e2e.sandbox keep-build 919 --package <a .fb2k-component>
    py -3 -m e2e.sandbox keep-build 929 --built native\build\x64
    py -3 -m e2e.sandbox run NAME 919 929 929:keep 919
    py -3 -m e2e.sandbox compare NAME 1-919 3-929-keep

Each arm installs that build, restores the starting state (`:keep` leaves the files as the last arm left them: a
second listen), starts each track a fixed gap apart, and reports:

- the main window: how long it took to answer an empty message, asked ten times a second (median, 99th
  percentile, longest, and counts over 100 ms and 1 s);
- starts: how many completed, median and worst time to first audio, the median after link resolution, bands;
- requests and megabytes for the session, and streams;
- how many of the list's references carry a healed field afterwards.

`compare` sets two arms side by side by track, apart for the first track played of an album and those after it.

## Reading the results

- Repeat an arm before believing a difference: the same build differs from itself. The first track of an album is
  steady from run to run; a following track is not (it either finds its beginning already fetched or just misses
  it), so its median says little at this size.
- The gap is the listener skipping. A start the next one overtakes is recorded as cancelled.
- A list drawn from one library covers the hosts and formats of that library. Say what it does not cover.

## What it does not do yet

- Index a release it has never seen (lists come from published references).
- Draw from the site's random page, or take a release number, a search or a link (#216, #164).
- Seek, or check what was played against a reference.
