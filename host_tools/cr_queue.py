#!/usr/bin/env python3
"""The Builder's work queue, and the "is the text still the approved one" check.

    python host_tools/cr_queue.py pick --owner <login>
    python host_tools/cr_queue.py approved --owner <login> --issue <n>

`pick` prints JSON for the workflow: {"issue": <number or null>, "skipped": [[n, reason]]}.
It takes the oldest open issue labelled `ready` that is agent-ready by its metadata
(docs/design/agent-pipeline.md section 3): typed `cr` or `bug`, and approved. An issue the owner
wrote is approved by the owner's `ready`; one created from a CR list, by the merged list itself
(cr_list.py). `next_cr` adds: nothing starts while a CR is running or main is not green.
It only reads GitHub.

`approved` exits 0 when the issue still is what the owner approved, 1 with the reason otherwise.
An app token can add labels, so the presence of `ready` is not the owner's approval; its
timeline is (ADR-0026).

Both talk to GitHub through the `gh` CLI, in the repository of the current directory.
"""
import argparse
import json
import pathlib
import subprocess
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import cr_list  # noqa: E402

ISSUES_API = "repos/{owner}/{repo}/issues"

def _taken(event):
    """The Dispatcher removes `ready` when it starts the Builder. That uses the approval; it does not
    withdraw it, and the Builder job checks it once more after that (F-027)."""
    return (event.get("event") == "unlabeled" and event.get("label", {}).get("name") == "ready"
            and (event.get("actor") or {}).get("login") == cr_list.ACTIONS_BOT)


# @impl ADR-0026 D5 : a label counts only when the owner added it last
def last_labeler(events, label):
    """Who added the label last, or None when someone other than the Dispatcher removed it after that."""
    who = None
    for event in events:
        if event.get("label", {}).get("name") != label or _taken(event):
            continue
        if event.get("event") == "labeled":
            who = event["actor"]["login"]
        elif event.get("event") == "unlabeled":
            who = None
    return who


EDITS_QUERY = """
query($owner: String!, $repo: String!, $number: Int!) {
  repository(owner: $owner, name: $repo) {
    issue(number: $number) { userContentEdits(first: 100) { nodes { editedAt editor { login } } } }
  }
}"""


def ready_time(events, owner):
    """When the owner last added `ready`, or None when `ready` isn't the owner's now."""
    when = None
    for event in events:
        if event.get("label", {}).get("name") != "ready" or _taken(event):
            continue
        if event.get("event") == "labeled":
            when = event.get("created_at") if event["actor"]["login"] == owner else None
        elif event.get("event") == "unlabeled":
            when = None
    return when


def edited_after_ready(events, edits, owner):
    """[(who, "text" | "title")] for every edit by someone other than the owner after the
    owner's last `ready`. Reads who edited and when, never the text (Challenger finding on
    the agent-runtime design, 2026-11-13: an app could change a CR after it was approved)."""
    since = ready_time(events, owner)
    if since is None:
        return []
    found = []
    for edit in edits:
        who = (edit.get("editor") or {}).get("login") or "(deleted user)"
        if edit["editedAt"] > since and who != owner:
            found.append((who, "text"))
    for event in events:
        who = (event.get("actor") or {}).get("login") or "(deleted user)"
        if event.get("event") == "renamed" and event.get("created_at", "") > since and who != owner:
            found.append((who, "title"))
    return found


def content_edits(gh, number):
    """The issue's body edits: who and when (GitHub keeps them; REST does not show them)."""
    data = json.loads(gh(["api", "graphql", "-f", f"query={EDITS_QUERY}",
                          "-F", "owner={owner}", "-F", "repo={repo}", "-F", f"number={number}"]))
    return data["data"]["repository"]["issue"]["userContentEdits"]["nodes"]


def timeline(gh, number):
    return json.loads(gh(["api", "--paginate", f"{ISSUES_API}/{number}/timeline?per_page=100"]))


def refusal(gh, item, owner, root):
    """Why the Builder may not take this `ready` issue, or None. The one approval check: the
    picker and the Builder job both use it."""
    who = last_labeler(events := timeline(gh, item["number"]), "ready")
    if item["user"]["login"] == cr_list.ACTIONS_BOT:
        # @impl ADR-0026 D12 : approved by the owner's merge of the CR list, not by a label
        if who not in (owner, cr_list.ACTIONS_BOT):
            return f"ready was set by {who}, not the owner or the Dispatcher"
        return cr_list.mismatch(item, root)
    if item["user"]["login"] != owner:
        return "not written by the owner or created from a CR list"
    if who != owner:
        return f"ready was set by {who}, not the owner"
    if edits := edited_after_ready(events, content_edits(gh, item["number"]), owner):
        return "edited after the owner's ready: " + ", ".join(f"{what} by {w}" for w, what in edits)
    return None


class Refused(Exception):
    """A CR from a list is not what the owner merged. It stops the queue: the CRs after it in the
    list may build on it."""

    def __init__(self, number, reason):
        super().__init__(f"#{number}: {reason}")
        self.number, self.reason = number, reason


def pick(gh, owner, root=cr_list.ROOT):
    """Return (issue number or None, [(number, reason) for each ready issue skipped]).
    An issue the owner wrote by hand is skipped when it isn't approved; a CR from a list raises."""
    listed = json.loads(gh(["api", f"{ISSUES_API}?state=open&labels=ready"
                                   "&sort=created&direction=asc&per_page=100"]))
    skipped = []
    for item in sorted(listed, key=lambda i: (i["created_at"], i["number"])):
        if "pull_request" in item:
            continue
        number = item["number"]
        names = {label["name"] for label in item["labels"]}
        kinds = [k for k in ("cr", "bug") if k in names]
        if len(kinds) != 1:
            skipped.append((number, "neither cr nor bug" if not kinds else "both cr and bug"))
        elif reason := refusal(gh, item, owner, root):
            if item["user"]["login"] == cr_list.ACTIONS_BOT:      # also when its marker is gone
                raise Refused(number, reason)
            skipped.append((number, reason))
        else:
            return number, skipped
    return None, skipped


RUNNING = ("building", "review", "rework", "needs-bench", "awaiting-merge", "waiting-for-me")
MAIN_CI = "repos/{owner}/{repo}/actions/workflows/ci.yml/runs?branch=main&event=push&per_page=1"


# @impl ADR-0026 D13 : one CR at a time, and only on a green main
def next_cr(gh, owner, root=cr_list.ROOT):
    """Return (issue number, "") for the CR to build now, or (None, why nothing starts)."""
    for item in json.loads(gh(["api", "--paginate", f"{ISSUES_API}?state=open&per_page=100"])):
        state = next((l["name"] for l in item["labels"] if l["name"] in RUNNING), None)
        if state and "pull_request" not in item:
            return None, f"#{item['number']} is {state}: one CR at a time"
    runs = json.loads(gh(["api", MAIN_CI]))["workflow_runs"]
    if not runs or runs[0]["status"] != "completed":
        return None, "host CI on main is not finished yet"
    if runs[0]["conclusion"] != "success":
        return None, f"host CI on main: {runs[0]['conclusion']}, no new CR until it is green"
    number, skipped = pick(gh, owner, root)
    if number is None:
        why = "; ".join(f"#{n} skipped: {reason}" for n, reason in skipped)
        return None, "no ready CR" + (f" ({why})" if why else "")
    return number, ""


def run_gh(args, stdin=None):
    return subprocess.run(["gh", *args], check=True, capture_output=True,
                          text=True, encoding="utf-8", input=stdin).stdout


def main(argv=None, gh=run_gh):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = parser.add_subparsers(dest="command", required=True)
    p_pick = sub.add_parser("pick", help="print the CR the Builder takes next, as JSON")
    p_pick.add_argument("--owner", required=True, help="the owner's GitHub login")
    p_text = sub.add_parser("approved", help="exit 0 if the issue is what the owner approved")
    p_text.add_argument("--owner", required=True)
    p_text.add_argument("--issue", required=True, type=int)
    args = parser.parse_args(argv)

    if args.command == "pick":
        number, skipped = pick(gh, args.owner)
        print(json.dumps({"issue": number, "skipped": [list(s) for s in skipped]}))
        return 0

    item = json.loads(gh(["api", f"{ISSUES_API}/{args.issue}"]))
    reason = refusal(gh, item, args.owner, cr_list.ROOT)
    print(f"FAIL: #{args.issue}: {reason}." if reason else f"OK: #{args.issue} is what the owner approved.")
    return 1 if reason else 0


if __name__ == "__main__":
    sys.exit(main())
