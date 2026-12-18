"""The sandbox player: started hidden and silent, handed tracks, probed, and asked to exit."""
from __future__ import annotations

import ctypes
from dataclasses import dataclass, field
from pathlib import Path
import sqlite3
import sys
import threading
import time

from e2e.sandbox import paths

MAIN_WINDOW_CLASS = "{97E27FAA-C0B3-4b8e-A693-ED7881E99FC1}"
# foobar2000's identifier of its shared-mode output (a fixed, public value).
SHARED_OUTPUT = "D41D2423-FBB0-4635-B233-7054F79814AB"
DEFAULT_DEVICE = "00000000-0000-0000-0000-000000000000"
SYNCHRONIZE = 0x00100000
WM_NULL = 0
SMTO_BLOCK = 0x0001


def set_checkbox(name: str, on: bool) -> None:
    """One of the component's Advanced checkboxes, in the sandbox's own configuration (player closed)."""
    config = sqlite3.connect(paths.profile() / "config.sqlite")
    with config:
        config.execute("insert or replace into configInts(name,value) values(?,?)", (name, int(on)))
    config.close()


def silence() -> None:
    """An ordinary output at no volume, so nothing is heard and the player still plays in real time."""
    config = sqlite3.connect(paths.profile() / "config.sqlite")
    with config:
        for name, text in {"core.output.mode": SHARED_OUTPUT, "core.output.device": DEFAULT_DEVICE}.items():
            config.execute("insert or replace into configStrings(name,value) values(?,?)", (name, text))
        config.execute("insert or replace into configReals(name,value) values(?,?)",
                       (f"core.output.{SHARED_OUTPUT}.{DEFAULT_DEVICE}.volume", -100.0))
    config.close()


@dataclass
class Probes:
    """How long the player's main window took to answer an empty message, each time it was asked."""
    seconds: list[float] = field(default_factory=list)
    problem: str = ""

    def line(self) -> str:
        if self.problem or not self.seconds:
            return f"main window not probed: {self.problem or 'no answer recorded'}"
        ordered = sorted(self.seconds)
        nearly_all = ordered[min(len(ordered) - 1, int(len(ordered) * 0.99))]
        return (f"main window: {len(ordered)} probes, median {ordered[len(ordered) // 2] * 1000:.1f} ms, "
                f"99th {nearly_all * 1000:.1f} ms, longest {ordered[-1] * 1000:.0f} ms, "
                f"over 100 ms: {sum(s > 0.1 for s in ordered)}, over 1 s: {sum(s > 1 for s in ordered)}")


def play_sequence(tracks: list[Path], gap: float, tail: float = 25.0) -> Probes:
    """Starts each track `gap` seconds after the last in a new sandbox player; see `drive`."""
    return drive([(f'"{track}"', gap) for track in tracks], tail)


def drive(steps: list[tuple[str, float]], tail: float = 25.0) -> Probes:
    """Hands a new sandbox player each step's command line, waiting the step's seconds after it, probing the main
    window ten times a second throughout, then asks the player to exit. Only processes under the sandbox's folder
    are started or ended."""
    if sys.platform != "win32":
        raise RuntimeError("the sandbox player needs Windows")
    winreads = paths.winreads()
    like = paths.player_like()
    if winreads.find(like) is not None:
        raise RuntimeError("the sandbox player is already running")
    silence()
    executable = paths.player_home() / "foobar2000.exe"
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.OpenProcess.restype = ctypes.c_void_p
    kernel32.WaitForSingleObject.argtypes = [ctypes.c_void_p, ctypes.c_uint32]
    kernel32.CloseHandle.argtypes = [ctypes.c_void_p]
    probes = Probes()
    stop = threading.Event()

    def hand_over(desk, arguments: str) -> None:
        pid = desk.start(executable, arguments)
        handle = kernel32.OpenProcess(SYNCHRONIZE, False, pid)
        if handle:
            kernel32.WaitForSingleObject(handle, 120000)
            kernel32.CloseHandle(handle)

    with winreads.HiddenDesktop("fb2k-doujin-sandbox") as desk:
        desk.start(executable, "")
        if winreads.find(like) is None:
            raise RuntimeError("the sandbox player did not stay up")

        def probing() -> None:
            # A thread of ours joins the hidden desktop and asks the player's main window to answer an empty
            # message: the answer comes only when the player's main thread is taking messages.
            user32 = ctypes.WinDLL("user32", use_last_error=True)
            user32.SetThreadDesktop.argtypes = [ctypes.c_void_p]
            user32.FindWindowW.restype = ctypes.c_void_p
            user32.SendMessageTimeoutW.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_size_t, ctypes.c_ssize_t,
                                                   ctypes.c_uint, ctypes.c_uint, ctypes.POINTER(ctypes.c_size_t)]
            if not user32.SetThreadDesktop(desk.handle):
                probes.problem = "could not join the hidden desktop"
                return
            window = None
            for _ in range(100):
                window = user32.FindWindowW(MAIN_WINDOW_CLASS, None)
                if window:
                    break
                time.sleep(0.1)
            if not window:
                probes.problem = "the player's main window was not found"
                return
            answer = ctypes.c_size_t()
            while not stop.is_set():
                began = time.perf_counter()
                user32.SendMessageTimeoutW(window, WM_NULL, 0, 0, SMTO_BLOCK, 120000, ctypes.byref(answer))
                probes.seconds.append(time.perf_counter() - began)
                stop.wait(0.1)

        thread = threading.Thread(target=probing, daemon=True)
        thread.start()
        began = time.perf_counter()
        for arguments, wait in steps:
            hand_over(desk, arguments)
            time.sleep(wait)
        while time.perf_counter() - began < sum(wait for _, wait in steps) + tail:
            time.sleep(0.5)
        stop.set()
        thread.join(timeout=130)
        desk.start(executable, "/exit")
        left = time.time()
        while time.time() - left < 30 and winreads.find(like) is not None:
            time.sleep(0.25)
        if winreads.find(like) is not None:
            winreads.terminate(like)
    return probes


def newest_session() -> Path:
    return sorted((paths.data() / "Statistics").glob("session-*.tsv"), key=lambda p: p.stat().st_mtime)[-1]
