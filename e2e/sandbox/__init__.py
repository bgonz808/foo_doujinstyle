"""End-to-end runs in a sandbox foobar2000 on a developer's PC, against real hosts (#194).

A portable player with its own profile, started on a hidden desktop with silent output, is driven through saved
lists of tracks while its main window is probed, and its session statistics are read afterwards. The owner's player
is never touched: every process this package starts or ends is matched by the sandbox's folder.

Unlike `e2e.host` (an isolated guest with no network), this talks to the real sites, so it is run by hand.
"""
