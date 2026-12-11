#!/usr/bin/env python3
"""Fail if RS cites an ADR it does not ship, or if an ADR links somewhere that doesn't exist.

RS source and docs cite 20 distinct ADRs outside the ADR store — 368 occurrences across 51
files, measured 2026-07-09 just before this checker existed. Those ADRs were authored in the
original thermal repo; until that date every citation pointed at a repo this plugin does not contain,
and nothing caught it — a session-7 handoff cursor even claimed ADR-0024 "isn't on disk in
this tree" and no cheap check existed to contradict it.

Three checks, all engine-free, over GIT-TRACKED files only (see _iter_files):
  1. every `ADR-00NN` cited anywhere in the plugin resolves: to `docs/adr/00NN-*.md`, or to a
     testbed pointer line or a retired-number line for 00NN in the ADR index `docs/adr/README.md`
     (below)
  2. every markdown link between ADRs resolves to a real file, or is a retired number's file name exactly
     as its retired-number line gives it
  3. no relative link inside `docs/adr/` escapes that directory (RS must be self-contained;
     companion docs like PLAN.md / NOTES.md stayed behind in the original thermal repo and are cited
     unlinked)

A testbed pointer line says that an ADR RS cites is one of RealisticSensorsTestbed's (a decision
about how RS and its companions fit together lives there, not here). It is a line of the index that
starts, at column 0, with `- testbed ADR-` and has exactly this form:

    - testbed ADR-NNNN — <title> — <status> — RealisticSensorsTestbed `<path in the testbed>`

The path is code, not a link: RS is checked alone, without the testbed, and check 3 keeps every link
inside `docs/adr/`. So the checker does not open the path; it holds the line to its form only. A
line that starts `- testbed ADR-` in any other form fails, as does a number pointed at twice or one
that also has a file here (one number, one home).

A retired-number line says that a number's ADR was folded into another or retired, so that an old
citation of it, and an old link to its file, still resolve once the file is gone (it is kept in the
archive repository, not in the public one; testbed 2.3 step 3). It starts, at column 0, with
`- retired ADR-` and has exactly one of these forms:

    - retired ADR-NNNN — <title> — folded into ADR-NNNN (<YYYY-MM-DD>) — `NNNN-<slug>.md`
    - retired ADR-NNNN — <title> — retired, no successor (<YYYY-MM-DD>) — `NNNN-<slug>.md`

The last field is the retired ADR's file name: a link to it resolves only by that exact name, so a
misspelt link still fails once the file is gone. A line in any other form fails, as does a number
listed twice, a number that is also a testbed pointer, a successor with no file here, a file name
that does not start with the line's number, and one that differs from the file still here. A retired
number may still have its file here: the file stays tracked until the public repository is cut without
it. A missing number resolves ONLY through one of these lines or a pointer; a number named nowhere
still fails.

Usage:  python3 tests/check_adr_references.py
Exit:   0 = green, 1 = a citation or link is dangling
"""
from __future__ import annotations

import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

SCAN_SUFFIXES = {".md", ".py", ".cpp", ".h", ".cs", ".json", ".usf"}
SKIP_PARTS = {"__pycache__", "Binaries", "Intermediate", ".git", "node_modules"}

CITE_RE = re.compile(r"ADR[-\s]?(\d{4})")
POINTER_START = "- testbed ADR-"
POINTER_RE = re.compile(r"^- testbed ADR-(\d{4}) — ([^—]+?) — ([^—]+?) — RealisticSensorsTestbed `([^`]+\.md)`$")
RETIRED_START = "- retired ADR-"
RETIRED_RE = re.compile(r"^- retired ADR-(\d{4}) — ([^—]+?) — "
                        r"(?:folded into ADR-(\d{4})|retired, no successor) \((\d{4}-\d{2}-\d{2})\)"
                        r" — `(\d{4}-[^`/]+\.md)`$")
MD_LINK_RE = re.compile(r"\]\(([^)]+)\)")


def _iter_files(root: Path = ROOT):
    """Scan GIT-TRACKED files only — i.e. what this plugin actually ships.

    Not a filesystem walk. The gitignored Soul stores (witness.md, ideas.md, plans/,
    findings/, .soul/) live at the repo root and would otherwise be swept in by a
    root-level *.md glob: appending a witness entry that cites an ADR silently changed
    this check's file count, and a Soul store citing a retired ADR number would fail the
    build for everyone while being invisible in the repo. Tracked-only makes the result a
    function of the commit, not of whoever's working tree is on disk.
    """
    try:
        out = subprocess.run(["git", "-C", str(root), "ls-files", "-z"],
                             capture_output=True, text=True, check=True).stdout
    except (OSError, subprocess.CalledProcessError) as e:
        print(f"FAIL: cannot list tracked files (is this a git repo?): {e}")
        sys.exit(1)
    for rel in out.split("\0"):
        if not rel:
            continue
        p = root / rel
        if p.suffix in SCAN_SUFFIXES and not SKIP_PARTS.intersection(p.parts) and p.is_file():
            yield p


def main(root: Path = ROOT) -> int:
    """Run the three checks over the plugin at ``root`` and print the verdict.

    Parameters
    ----------
    root : Path, optional
        The plugin root: its ``docs/adr/`` and its git-tracked files are read (tests pass their own).

    Returns
    -------
    int
        0 when every citation and link resolves, 1 when one does not.
    """
    adr_dir = root / "docs" / "adr"
    if not adr_dir.is_dir():
        print(f"FAIL: no ADR store at {adr_dir.relative_to(root)}")
        return 1

    have = {}
    for p in adr_dir.glob("[0-9][0-9][0-9][0-9]-*.md"):
        have[p.name[:4]] = p
    if not have:
        print(f"FAIL: {adr_dir.relative_to(root)} contains no ADR files")
        return 1

    errors: list[str] = []

    # Testbed pointer lines and retired-number lines in the index (formats in the module docstring).
    pointers: dict[str, int] = {}
    retired: dict[str, int] = {}
    retired_file: dict[str, str] = {}
    successors: list[tuple[int, str, str]] = []
    index = adr_dir / "README.md"
    if index.is_file():
        for n, line in enumerate(index.read_text(encoding="utf-8").splitlines(), start=1):
            if line.startswith(RETIRED_START):
                m = RETIRED_RE.match(line.rstrip())
                if not m:
                    errors.append(f"README.md:{n}: not a retired-number line ('- retired ADR-NNNN — <title> — "
                                  f"folded into ADR-NNNN (<date>) — `<file>`' or '... — retired, no successor "
                                  f"(<date>) — `<file>`')")
                    continue
                num, name = m.group(1), m.group(5)
                if num in retired:
                    errors.append(f"README.md:{n}: ADR-{num} is retired twice (first at line {retired[num]})")
                if not name.startswith(num + "-"):
                    errors.append(f"README.md:{n}: ADR-{num}'s file name `{name}` does not start with {num}-")
                elif num in have and have[num].name != name:
                    errors.append(f"README.md:{n}: ADR-{num} names `{name}`, but the file here is {have[num].name}")
                retired[num] = n
                retired_file[num] = name
                if m.group(3):
                    successors.append((n, num, m.group(3)))
                continue
            if not line.startswith(POINTER_START):
                continue
            m = POINTER_RE.match(line.rstrip())
            if not m:
                errors.append(f"README.md:{n}: not a testbed pointer line "
                              f"('- testbed ADR-NNNN — <title> — <status> — RealisticSensorsTestbed `<path>`')")
                continue
            num = m.group(1)
            if num in pointers:
                errors.append(f"README.md:{n}: ADR-{num} is pointed at twice (first at line {pointers[num]})")
            elif num in have:
                errors.append(f"README.md:{n}: ADR-{num} has a testbed pointer and a file here ({have[num].name})")
            pointers[num] = n
    for num, n in retired.items():
        if num in pointers:
            errors.append(f"README.md:{n}: ADR-{num} is retired and also has a testbed pointer (line {pointers[num]})")
    for n, num, succ in successors:
        if succ not in have or succ in retired:
            errors.append(f"README.md:{n}: ADR-{num} is folded into ADR-{succ}, which has no ADR file here"
                          + (" (it is retired too)" if succ in retired else ""))

    # 1. citations resolve
    cited: dict[str, list[str]] = {}
    for f in _iter_files(root):
        try:
            text = f.read_text(encoding="utf-8", errors="ignore")
        except OSError:
            continue
        for num in set(CITE_RE.findall(text)):
            cited.setdefault(num, []).append(f.relative_to(root).as_posix())
    for num in sorted(cited):
        if num not in have and num not in pointers and num not in retired:
            where = ", ".join(sorted(cited[num])[:3])
            errors.append(f"ADR-{num} is cited ({len(cited[num])} file(s): {where}) "
                          f"but docs/adr/{num}-*.md does not exist and docs/adr/README.md has no testbed pointer "
                          f"or retired-number line for it")

    # 2 + 3. links inside the ADR store resolve, and none escape it
    for p in sorted(adr_dir.glob("*.md")):
        for target in MD_LINK_RE.findall(p.read_text(encoding="utf-8")):
            if target.startswith(("http://", "https://", "#", "mailto:")):
                continue
            clean = target.split("#", 1)[0]
            if not clean:
                continue
            if clean.startswith("../"):
                errors.append(f"{p.name}: link escapes docs/adr/ -> {target}")
                continue
            if not (p.parent / clean).resolve().exists() and retired_file.get(clean[:4]) != clean:
                errors.append(f"{p.name}: dangling link -> {target}")

    if errors:
        print("FAIL: ADR reference check")
        for e in errors:
            print(f"  - {e}")
        return 1

    # Count DISTINCT citing files, not the sum of per-number file lists (a file citing
    # three ADRs is one file, not three).
    citing_files = {f for files in cited.values() for f in files}
    outside = {f for f in citing_files if not f.startswith("docs/adr/")}
    print(f"OK: {len(have)} ADRs on disk, {len(pointers)} testbed pointers, {len(retired)} retired numbers; "
          f"{len(cited)} distinct cited across "
          f"{len(citing_files)} files ({len(outside)} outside docs/adr/); "
          f"all citations and intra-ADR links resolve")
    return 0


if __name__ == "__main__":
    sys.exit(main())
