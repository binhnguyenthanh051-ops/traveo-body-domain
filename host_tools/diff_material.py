#!/usr/bin/env python3
"""Cut a pull request's diff to what fits in an agent's prompt (F-025).

    gh pr diff <n> | python host_tools/diff_material.py --limit 60000

Design documents (ADRs, architecture pages, design notes, CR lists) come first, then requirements, other
documents and code. Drawn figures and generated files come last (F-026). Files that do not fit are left out whole and named, so the agent knows what it has not seen.
The result never exceeds the limit (in bytes, as UTF-8) and ends with a line break.
"""
import argparse
import pathlib
import re
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import dispatcher  # noqa: E402

PAGE = re.compile(r"docs/architecture/[^/]+\.md")
HEADER = re.compile(r"diff --git a/(?P<old>.*) b/(?P<new>.*)")
CUT = "(cut here: the rest of this file does not fit)\n"


def _size(text):
    return len(text.encode("utf-8"))


def _path(part):
    match = HEADER.match(part.split("\n", 1)[0])
    return match["new"] if match else "?"


def _rank(path):
    if path == "docs/traceability.md" or path.endswith(".svg"):      # generated
        return 4
    if dispatcher.DESIGN_DOC.fullmatch(path) or PAGE.fullmatch(path):
        return 0
    if path.startswith("docs/requirements/"):
        return 1
    return 2 if path.startswith("docs/") else 3


def _note(names, room):
    """The list of files left out, shortened to fit in `room` bytes."""
    for shown in range(len(names), -1, -1):
        more = f" and {len(names) - shown} more" if shown < len(names) else ""
        note = f"\n{len(names)} changed file(s) left out for size: {', '.join(names[:shown])}{more}\n"
        if _size(note) <= room:
            return note
    return ""


def select(diff, limit):
    if not diff.strip():
        return "(the diff is empty)\n"
    parts = [p if p.endswith("\n") else p + "\n"
             for p in re.split(r"^(?=diff --git )", diff, flags=re.M) if p]
    parts.sort(key=lambda p: _rank(_path(p)))      # stable: GitHub's order within a rank
    if sum(map(_size, parts)) <= limit:
        return "".join(parts)

    reserve = min(limit // 4, 2_000)               # for the note
    kept, left_out, room = [], [], limit - reserve
    for part in parts:
        if _size(part) <= room:
            kept.append(part)
            room -= _size(part)
        elif not kept:                             # the first file alone is too large: cut it
            lines, used = [], _size(CUT)
            for line in part.splitlines(keepends=True):
                if used + _size(line) > room:
                    break
                lines.append(line)
                used += _size(line)
            kept.append("".join(lines) + CUT)
            room = 0
        else:
            left_out.append(_path(part))
    text = "".join(kept)
    return text + (_note(left_out, limit - _size(text)) if left_out else "")


def main(argv=None, stdin=None, stdout=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--limit", type=int, required=True, help="bytes")
    args = parser.parse_args(argv)
    diff = (stdin or sys.stdin.buffer).read().decode("utf-8", errors="replace")
    (stdout or sys.stdout.buffer).write(select(diff, args.limit).encode("utf-8"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
