#!/usr/bin/env python3
"""List the protected paths a change touches (docs/design/agent-pipeline.md section 7).

    python host_tools/protected_paths.py --changed changed.txt [--pr <n>]

`changed.txt` lists the changed files, one per line; for a renamed file, list both names.
With `--pr`, the list is also one comment on that pull request, updated on every push.

It blocks nothing (ADR-0026 D11): the owner's approval covers the listed files.
Exit code: 0 = the list was made; 2 = no changed files were given (the list step broke).

The patterns live in .github/pipeline/protected-paths.txt. The CI job runs this script from
the base branch, so a pull request cannot shorten the list that describes it.
"""
import argparse
import json
import pathlib
import re
import subprocess
import sys

REPO_ROOT = pathlib.Path(__file__).resolve().parents[1]
DEFAULT_PATTERNS = REPO_ROOT / ".github" / "pipeline" / "protected-paths.txt"
MARKER = "<!-- protected-paths -->"
COMMENTS = "repos/{owner}/{repo}/issues"


def load_patterns(path):
    patterns = []
    for line in pathlib.Path(path).read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if line and not line.startswith("#"):
            patterns.append(line)
    return patterns


def _regex(pattern):
    """Turn one pattern into a regex over a repo-relative POSIX path."""
    if pattern.endswith("/"):
        return re.compile(re.escape(pattern) + ".+")
    out = []
    i = 0
    while i < len(pattern):
        if pattern.startswith("**/", i):
            out.append("(?:.*/)?")
            i += 3
        elif pattern[i] == "*":
            out.append("[^/]*")
            i += 1
        else:
            out.append(re.escape(pattern[i]))
            i += 1
    return re.compile("".join(out))


def protected(path, patterns):
    """True when the repo-relative path matches one of the patterns."""
    path = path.strip().replace("\\", "/")
    return any(_regex(p).fullmatch(path) for p in patterns)


def comment_body(touched):
    if not touched:
        return f"{MARKER}\n**Protected paths:** no protected path is touched any more."
    files = "\n".join(f"- `{path}`" for path in touched)
    return (f"{MARKER}\n**Protected paths in this pull request ({len(touched)}).** "
            f"Look at these first; your approval covers them.\n\n{files}")


# @impl ADR-0026 D11 : protected paths are shown on the pull request, not blocked
def post_comment(gh, pr, touched):
    """Create or update this tool's one comment. No comment when there was never anything."""
    comments = json.loads(gh(["api", "--paginate", f"{COMMENTS}/{pr}/comments?per_page=100"]))
    old = next((c["id"] for c in comments if c["user"]["login"] == "github-actions[bot]"
                and c["body"].startswith(MARKER)), None)
    if old is None and not touched:
        return
    method, path = (("POST", f"{COMMENTS}/{pr}/comments") if old is None
                    else ("PATCH", f"{COMMENTS}/comments/{old}"))
    gh(["api", "--method", method, "--input", "-", path],
       stdin=json.dumps({"body": comment_body(touched)}))


def run_gh(args, stdin=None):
    return subprocess.run(["gh", *args], check=True, capture_output=True,
                          text=True, encoding="utf-8", input=stdin).stdout


def main(argv=None, gh=run_gh):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--changed", required=True, help="file with one changed path per line")
    parser.add_argument("--pr", type=int, help="also list them in a comment on this pull request")
    parser.add_argument("--patterns", default=str(DEFAULT_PATTERNS),
                        help="pattern file (default: .github/pipeline/protected-paths.txt)")
    args = parser.parse_args(argv)

    patterns = load_patterns(args.patterns)
    lines = pathlib.Path(args.changed).read_text(encoding="utf-8").splitlines()
    changed = sorted({line.strip() for line in lines if line.strip()})
    if not changed:
        print("error: no changed files were given, so there is nothing to list.")
        return 2

    touched = [path for path in changed if protected(path, patterns)]
    for path in touched:
        print(f"protected: {path}")
    if not touched:
        print(f"OK: no protected path among {len(changed)} changed file(s).")
    if args.pr:
        try:
            post_comment(gh, args.pr, touched)
        except subprocess.CalledProcessError as error:
            # A fork's token can only read. The list above is still in the job log.
            print(f"::warning::the comment was refused: {(error.stderr or '').strip()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
