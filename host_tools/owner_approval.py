#!/usr/bin/env python3
"""Post the `owner-approval` commit status on a pull request's head (ADR-0026 D9).

    python host_tools/owner_approval.py --pr <n> --owner <login>

Green means "the owner stands behind this exact commit":
- opened by anyone but the owner: the owner's latest review is an approval of the current head.
  An app's approval never counts;
- opened by the owner: the owner pushed the current head (GitHub's push history, not the commit's
  author, which anyone can write).

Anything else, and anything that cannot be read, is not green. It is a commit status and not a
job's own check, because the latest status per name wins; two checks of the same name from two
events would both have to pass. It reads GitHub's state now, never the event, so the order in
which events arrive does not matter. It reads no comment or review text.
"""
import argparse
import json
import subprocess
import sys

CONTEXT = "owner-approval"
DECISIONS = ("APPROVED", "CHANGES_REQUESTED", "DISMISSED")     # a COMMENTED review decides nothing


def _is_owner(user, owner):
    return bool(user) and user.get("login") == owner and user.get("type") == "User"


# @impl ADR-0026 D9 : only the owner's approval of the current head counts
def decide(pr, reviews, pushes, owner):
    """Return (state, description) for the status. `pushes` is the branch's, newest first."""
    head = pr["head"]["sha"]
    if _is_owner(pr.get("user"), owner):
        head_repo = (pr["head"].get("repo") or {}).get("full_name")
        if head_repo != pr["base"]["repo"]["full_name"]:
            return "pending", "Pull request from a fork: the owner merges it by hand"
        pusher = next(((p.get("actor") or {}).get("login") for p in pushes
                       if p.get("after") == head), None)
        if pusher == owner:
            return "success", "The owner's own pull request, last pushed by the owner"
        return "pending", f"The last push is by {pusher or 'an unknown account'}, not the owner"

    mine = [r for r in reviews if _is_owner(r.get("user"), owner) and r.get("state") in DECISIONS]
    if not mine:
        return "pending", "Waiting for the owner's approval"
    last = mine[-1]
    if last["state"] == "CHANGES_REQUESTED":
        return "failure", "The owner requested changes"
    if last["state"] == "DISMISSED":
        return "pending", "The owner's review was dismissed"
    if last.get("commit_id") != head:
        return "pending", "The owner approved an older commit"
    return "success", "Approved by the owner"


def run_gh(args, stdin=None):
    try:
        return subprocess.run(["gh", *args], check=True, capture_output=True,
                              text=True, encoding="utf-8", input=stdin).stdout
    except subprocess.CalledProcessError as error:
        print(error.stderr or "", file=sys.stderr)
        raise


def main(argv=None, gh=run_gh):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--pr", required=True, type=int)
    parser.add_argument("--owner", required=True)
    args = parser.parse_args(argv)

    repo = "repos/{owner}/{repo}"
    pr = json.loads(gh(["api", f"{repo}/pulls/{args.pr}"]))
    reviews, pushes = [], []
    if _is_owner(pr.get("user"), args.owner):
        pushes = json.loads(gh(["api", f"{repo}/activity?ref=refs/heads/{pr['head']['ref']}"
                                       "&per_page=100"]))
    else:
        reviews = json.loads(gh(["api", "--paginate",
                                 f"{repo}/pulls/{args.pr}/reviews?per_page=100"]))
    state, description = decide(pr, reviews, pushes, args.owner)
    body = {"state": state, "context": CONTEXT, "description": description[:140]}
    gh(["api", "--method", "POST", "--input", "-", f"{repo}/statuses/{pr['head']['sha']}"],
       stdin=json.dumps(body))
    print(f"#{args.pr} {pr['head']['sha'][:7]}: {state} ({description})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
