"""Where the sandbox lives, and where the process helpers it borrows come from."""
from __future__ import annotations

import os
from pathlib import Path
import sys


def dev_root() -> Path:
    """Lists, kept builds and the sandbox player: DOUJIN_SANDBOX_ROOT, or a folder under LOCALAPPDATA."""
    chosen = os.environ.get("DOUJIN_SANDBOX_ROOT")
    return Path(chosen) if chosen else Path(os.environ["LOCALAPPDATA"]) / "foo_doujinstyle-dev"


def player_home() -> Path:
    return dev_root() / "fb2k-helper"


def player_like() -> str:
    """The pattern that matches the sandbox player's processes and no other foobar2000."""
    return "*" + str(Path(dev_root().name) / "fb2k-helper") + "*"


def profile() -> Path:
    return player_home() / "profile"


def data() -> Path:
    return profile() / "DoujinStyle"


def component() -> Path:
    return profile() / "user-components-x64" / "foo_doujinstyle"


def lists() -> Path:
    return dev_root() / "lists"


def builds() -> Path:
    return dev_root() / "builds"


def winreads():
    """fb2k-trace's process and desktop helpers (the owner's separate repository), from FB2K_TRACE_SRC or its usual
    place under LOCALAPPDATA. They are used as they are and not copied here."""
    chosen = os.environ.get("FB2K_TRACE_SRC")
    source = Path(chosen) if chosen else Path(os.environ["LOCALAPPDATA"]) / "dev-toolchains" / "fb2k-trace" / "src"
    if not (source / "fb2k_trace" / "winreads.py").is_file():
        raise RuntimeError("fb2k-trace was not found: set FB2K_TRACE_SRC to its src folder")
    if str(source) not in sys.path:
        sys.path.insert(0, str(source))
    from fb2k_trace import winreads as module  # noqa: PLC0415

    return module
