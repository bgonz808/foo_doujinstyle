"""Sanitized, bounded BinSkim BA2024 linked-object diagnostics.

Never emit raw SARIF messages, filenames, source paths or arbitrary strings from
PDB metadata. Only fixed categories and a fixed allowlist of runtime libraries.
"""
from __future__ import annotations

import argparse
from collections import Counter
import json
from pathlib import Path
import re

ARCHES = ("Win32", "x64", "ARM64EC")
PE_NAMES = ("foo_doujinstyle.dll", "foo_doujinstyle_worker.exe")
KNOWN_RUNTIME = ("msvcrt.lib", "msvcrtd.lib", "msvcprt.lib", "msvcprtd.lib",
                 "libcmt.lib", "libcmtd.lib", "libcpmt.lib", "libcpmtd.lib",
                 "libvcruntime.lib", "libucrt.lib", "libconcrt.lib", "oldnames.lib",
                 "vcruntime.lib", "vcruntimed.lib")
TOKEN = re.compile(r"(?i)\b[a-z][a-z0-9_.-]{0,79}\.(?:lib|obj)\b")


def categories(value: str) -> Counter:
    result = Counter()
    for name in TOKEN.findall(value):
        value = name.lower()
        if value in KNOWN_RUNTIME or value.startswith(("vcruntime", "msvcp", "ucrt")):
            result["msvc_runtime"] += 1
        elif value.startswith(("foobar", "pfc", "component_client")):
            result["foobar_sdk"] += 1
        elif value in {"component.obj", "search.obj", "descriptor.obj",
                       "publish_references.obj"}:
            result["first_party"] += 1
        elif value.startswith("sqlite"):
            result["sqlite"] += 1
        elif value.startswith("utf8proc"):
            result["utf8proc"] += 1
        else:
            result["other_linked"] += 1
    return result


# Fixed categories only; never publish raw module names, paths or PDB strings.
SUBREASONS = {
    'missing_compiler_command_line': re.compile(r'rawcommandline.{0,80}missing|command.line.{0,50}missing', re.I | re.S),
    'spectre_switch_not_enabled': re.compile(r'switch was not enabled|not compiled with /qspectre', re.I),
    'spectre_explicitly_disabled': re.compile(r'mitigations? explicitly disabled', re.I),
    'optimization_disabled': re.compile(r'optimizations? disabled|compiled with /od', re.I),
    'masm_present': re.compile(r'masm modules? (?:were |was )?detected', re.I),
}

def cause_categories(text: str) -> list[str]:
    matched = [key for key, pattern in SUBREASONS.items() if pattern.search(text)]
    return matched or ['unclassified']

def inspect_reports(folder: Path) -> dict:
    report = {"schema_version": 1, "rule": "BA2024",
              "targets": {}, "complete_reports": 0}
    for arch in ARCHES:
        for name in PE_NAMES:
            target = f"{arch}/{name}"
            path = folder / f"{arch}-{name}.sarif"
            row = {"present": path.is_file(), "finding_count": 0,
                   "categories": {}, "details_available": False, "causes": {},
                   "known_runtime_libraries": {}}
            if path.is_file():
                try:
                    obj = json.loads(path.read_text(encoding="utf-8"))
                    runs = obj.get("runs", [])
                    if not isinstance(runs, list):
                        raise ValueError("bad runs")
                    count = Counter()
                    reasons = Counter()
                    runtime_libs = Counter()
                    for run in runs:
                        for result in run.get("results", []):
                            # SARIF kind is optional: omission means fail, as in the security gate.
                            kind = result.get("kind", "fail")
                            if result.get("ruleId") != "BA2024" or kind not in ("fail", "review", "open"):
                                continue
                            row["finding_count"] += 1
                            message = result.get("message") or {}
                            texts = [message.get("text", "")] + (message.get("arguments") or [])
                            reasons.update(cause_categories("\n".join(raw for raw in texts if isinstance(raw, str))))
                            for raw in texts:
                                if isinstance(raw, str):
                                    count.update(categories(raw))
                                    runtime_libs.update(token.lower() for token in TOKEN.findall(raw) if token.lower() in KNOWN_RUNTIME)
                                    if raw.strip():
                                        row["details_available"] = True
                    row["categories"] = dict(sorted(count.items()))
                    row["causes"] = dict(sorted(reasons.items()))
                    row["known_runtime_libraries"] = dict(sorted(runtime_libs.items()))
                    # Schema intentionally contains neither raw module names nor message bytes.
                    # A missing message is still a security failure, never a clean claim.
                    report["complete_reports"] += 1
                except (ValueError, TypeError, KeyError, UnicodeError):
                    row["parse_error"] = True
            report["targets"][target] = row
    return report


def main() -> None:
    p = argparse.ArgumentParser()
    p.add_argument("--reports", type=Path, required=True)
    p.add_argument("--output", type=Path, required=True)
    a = p.parse_args()
    result = inspect_reports(a.reports)
    a.output.parent.mkdir(parents=True, exist_ok=True)
    content = json.dumps(result, sort_keys=True, indent=2) + "\n"
    a.output.write_text(content, encoding="utf-8")
    print(content)


if __name__ == "__main__":
    main()
