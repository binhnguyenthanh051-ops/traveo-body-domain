#!/usr/bin/env python3
"""The CR list in the ADR's pull request (ADR-0026 D12).

    python host_tools/cr_list.py check [docs/crs/ADR-NNNN.toml ...]
    python host_tools/cr_list.py publish --pr <n> docs/crs/ADR-NNNN.toml ...

`docs/crs/ADR-NNNN.toml` holds the CRs of one ADR, in build order. The owner's merge of that file is
the approval of every CR in it. `publish` then creates one issue per CR, `ready` and with its test
level. The issues are copies: `mismatch` compares one with the file on main, and the Builder takes a
CR only when they are equal, so an edited issue is never built.

    adr = "ADR-0028"
    milestone = "Phase 2 step 1a"
    exam_sha256 = "<64 hex digits>"    # of the hidden exam, or "none: <reason>"

    [[cr]]
    key = "record"                     # unique in the file, never reused
    title = "NVM: record format"
    type = "new"                       # new | change
    what = "What changes, and why."
    decisions = ["D2"]                 # sub-decisions of the ADR
    requirements = ["REQ-NVM-001"]     # or ["none: <reason>"]
    level = "host"                     # host | on-target | both
    criteria = ["One testable statement.", "Another one."]
"""
import argparse
import json
import pathlib
import re
import subprocess
import sys
import tomllib

ROOT = pathlib.Path(__file__).resolve().parents[1]
FOLDER = "docs/crs"
ADRS = "docs/architecture/decisions"
ACTIONS_BOT = "github-actions[bot]"
LEVELS = ("host", "on-target", "both")
FIELDS = {"key": str, "title": str, "type": str, "what": str, "decisions": list,
          "requirements": list, "level": str, "criteria": list}
MARKER = re.compile(r"<!-- cr: (ADR-\d{4})/([a-z0-9][a-z0-9-]*) -->")
LIST_FILE = re.compile(r"docs/crs/(ADR-\d{4})\.toml")


def _adr_text(root, adr):
    found = sorted((pathlib.Path(root) / ADRS).glob(f"{adr}*.md"))
    return (found[0].name, found[0].read_text(encoding="utf-8")) if found else (None, "")


def accepted(root, adr):
    """True when the ADR's status line starts with `accepted`."""
    return bool(re.search(r"^\*\*Status:\*\*\s*accepted\b", _adr_text(root, adr)[1], re.M | re.I))


def validate(path, root=ROOT):
    """Return the list's problems; empty when every CR in it can be built."""
    path, root = pathlib.Path(path), pathlib.Path(root)
    try:
        data = tomllib.loads(path.read_text(encoding="utf-8"))
    except (OSError, tomllib.TOMLDecodeError) as error:
        return [f"{path.name}: {error}"]
    problems = []
    adr = data.get("adr")
    if adr != path.stem:
        problems.append(f"adr '{adr}' does not match the file name {path.name}")
    decisions = set(re.findall(r"^#{2,4}\s+(D\d+)\b", _adr_text(root, path.stem)[1], re.M))
    if not decisions:
        problems.append(f"{path.stem} has no ADR file with sub-decisions")
    known = set()
    for file in (root / "docs" / "requirements").glob("*.md"):
        known |= set(re.findall(r"^###\s+(REQ-[A-Z][A-Z0-9]*-\d{3})", file.read_text(encoding="utf-8"), re.M))
    setup = json.loads((root / ".github/pipeline/setup.json").read_text(encoding="utf-8"))
    if data.get("milestone") not in {m["title"] for m in setup["milestones"]}:
        problems.append(f"milestone '{data.get('milestone')}' is not in setup.json")
    # The merge starts the Builder, so the exam must exist before it (phase-2.md section 3).
    if not re.fullmatch(r"[0-9a-f]{64}|none:\s*\S.*", str(data.get("exam_sha256"))):
        problems.append("exam_sha256 must be the hidden exam's SHA-256, or 'none: <reason>'")
    problems += [f"unknown key '{k}'" for k in data
                 if k not in ("adr", "milestone", "exam_sha256", "cr")]

    crs, seen = data.get("cr") or [], set()
    if not crs:
        problems.append("the list has no CR")
    for number, cr in enumerate(crs, 1):
        where = f"CR {number} ({cr.get('key', 'no key')})"
        problems += [f"{where}: unknown field '{k}'" for k in cr if k not in FIELDS]
        for name, kind in FIELDS.items():
            value = cr.get(name)
            items = value if isinstance(value, list) else [value]
            if not isinstance(value, kind) or not items or not all(
                    isinstance(i, str) and i.strip() for i in items):
                problems.append(f"{where}: '{name}' is missing, empty or not a {kind.__name__}")
        if "<!--" in json.dumps(cr):
            problems.append(f"{where}: '<!--' is not allowed in a CR's text")
        key = str(cr.get("key"))
        if not re.fullmatch(r"[a-z0-9][a-z0-9-]*", key):
            problems.append(f"{where}: key must be lower-case letters, digits and '-'")
        if key in seen:
            problems.append(f"{where}: key used twice")
        seen.add(key)
        if cr.get("type") not in ("new", "change"):
            problems.append(f"{where}: type must be new or change")
        if cr.get("level") not in LEVELS:
            problems.append(f"{where}: level must be host, on-target or both")
        for d in cr.get("decisions") or []:
            if d not in decisions:
                problems.append(f"{where}: {path.stem} has no {d}")
        for r in cr.get("requirements") or []:
            if r not in known and not str(r).startswith("none:"):
                problems.append(f"{where}: {r} is not defined in docs/requirements")
    return problems


def render(path):
    """[{key, title, body, labels, milestone}] in list order: exactly what each issue must say."""
    path = pathlib.Path(path)
    data = tomllib.loads(path.read_text(encoding="utf-8"))
    made = []
    for cr in data["cr"]:
        fields = {
            "Type": cr["type"], "What and why": cr["what"].strip(),
            "ADR link": f"{ADRS}/{data['adr']} ({', '.join(cr['decisions'])})",
            "Requirement IDs": ", ".join(cr["requirements"]),
            "Acceptance criteria": "\n".join(f"- [ ] {c.strip()}" for c in cr["criteria"]),
            "Test level": cr["level"], "Milestone": data["milestone"]}
        body = "\n".join(f"### {name}\n\n{value}\n" for name, value in fields.items())
        made.append({"key": cr["key"], "title": cr["title"].strip(), "milestone": data["milestone"],
                     "labels": ["cr", f"level:{cr['level']}", "ready"],
                     "body": f"<!-- cr: {data['adr']}/{cr['key']} -->\n"
                             f"*Created from `{FOLDER}/{path.name}`. Do not edit: an issue that differs "
                             f"from that file is not built.*\n\n{body}"})
    return made


def key_of(body):
    """(adr, key) from the first line of an issue the list created, else None."""
    match = MARKER.fullmatch((body or "").replace("\r\n", "\n").split("\n", 1)[0].strip())
    return (match[1], match[2]) if match else None


def _plain(text):
    return "\n".join(line.rstrip() for line in (text or "").replace("\r\n", "\n").strip().split("\n"))


# @impl ADR-0026 D12 : the merged file is the approval; an issue that differs from it is refused
def mismatch(item, root=ROOT):
    """Why this issue is not the CR the owner merged, or None when it is."""
    found = key_of(item.get("body"))
    if found is None:
        return "not created from a CR list"
    path = pathlib.Path(root) / FOLDER / f"{found[0]}.toml"
    if not path.is_file():
        return f"{FOLDER}/{path.name} is not on main"
    cr = next((c for c in render(path) if c["key"] == found[1]), None)
    if cr is None:
        return f"{FOLDER}/{path.name} has no CR '{found[1]}'"
    if _plain(item["title"]) != _plain(cr["title"]) or _plain(item["body"]) != _plain(cr["body"]):
        return f"its text differs from {FOLDER}/{path.name}"
    levels = {l["name"] for l in item["labels"] if l["name"].startswith("level:")}
    if levels != {l for l in cr["labels"] if l.startswith("level:")}:
        return f"its test level differs from {FOLDER}/{path.name}"
    return None


def publish(gh, root, paths, pr):
    """Create the issues of the merged lists; True when every list was published."""
    lines, good = [], True
    listed = json.loads(gh(["api", "--paginate",
                            "repos/{owner}/{repo}/issues?state=all&labels=cr&per_page=100"]))
    have = {key_of(i["body"]): i for i in listed
            if i["user"]["login"] == ACTIONS_BOT and "pull_request" not in i and key_of(i["body"])}
    for name in paths:
        path = pathlib.Path(root) / name
        problems = validate(path, root)
        if not problems and not accepted(root, path.stem):
            problems = [f"{path.stem} is not accepted: its status line must say accepted"]
        if problems:
            good = False
            lines += [f"**`{name}`: no CR created.**", *(f"- {p}" for p in problems), ""]
            continue
        lines.append(f"**`{name}`**")
        for cr in render(path):
            old = have.get((path.stem, cr["key"]))
            if old is None:
                args = ["issue", "create", "--title", cr["title"], "--milestone", cr["milestone"]]
                for label in cr["labels"]:
                    args += ["--label", label]
                url = gh([*args, "--body-file", "-"], stdin=cr["body"])
                number = re.search(r"/issues/(\d+)", url)[1]
                lines.append(f"- #{number} {cr['title']}: created, `ready`")
                continue
            labels = {l["name"] for l in old["labels"]}
            if mismatch(old, root) is None:
                lines.append(f"- #{old['number']} {cr['title']}: unchanged")
            elif old.get("state") == "open" and "ready" in labels:
                args = ["issue", "edit", str(old["number"]), "--title", cr["title"]]
                for label in sorted(l for l in labels if l.startswith("level:") and l not in cr["labels"]):
                    args += ["--remove-label", label]
                for label in sorted(set(cr["labels"]) - labels):
                    args += ["--add-label", label]
                gh([*args, "--body-file", "-"], stdin=cr["body"])
                lines.append(f"- #{old['number']} {cr['title']}: updated")
            else:
                lines.append(f"- #{old['number']} {cr['title']}: **not updated**, the Builder has "
                             "already started it. Change it with a new CR.")
        lines.append("")
    gh(["issue", "comment", str(pr), "--body-file", "-"],
       stdin="## CRs from this pull request\n\n" + "\n".join(lines).strip() + "\n")
    return good


def run_gh(args, stdin=None):
    try:
        return subprocess.run(["gh", *args], check=True, capture_output=True,
                              text=True, encoding="utf-8", input=stdin).stdout
    except subprocess.CalledProcessError as error:
        print(error.stderr or "", file=sys.stderr)
        raise


def main(argv=None, gh=run_gh, root=ROOT):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = parser.add_subparsers(dest="command", required=True)
    p_check = sub.add_parser("check", help="validate the lists")
    p_check.add_argument("paths", nargs="*")
    p_publish = sub.add_parser("publish", help="create the issues of merged lists")
    p_publish.add_argument("--pr", type=int, required=True)
    p_publish.add_argument("paths", nargs="+")
    args = parser.parse_args(argv)

    if args.command == "check":
        paths = args.paths or sorted((pathlib.Path(root) / FOLDER).glob("ADR-*.toml"))
        problems = [f"{pathlib.Path(p).name}: {x}" for p in paths for x in validate(p, root)]
        print("\n".join(problems) or f"OK: {len(paths)} CR list(s).")
        return 1 if problems else 0

    if not all(LIST_FILE.fullmatch(p) for p in args.paths):
        print(f"error: only {FOLDER}/ADR-NNNN.toml files can be published")
        return 1
    print("published" if publish(gh, root, args.paths, args.pr) else "not published: see the comment")
    return 0


if __name__ == "__main__":
    sys.exit(main())
