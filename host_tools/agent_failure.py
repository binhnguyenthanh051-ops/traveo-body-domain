#!/usr/bin/env python3
"""Comment every agent failure on the pull request or issue it belongs to (F-023).

    NEEDS='<toJSON(needs)>' python host_tools/agent_failure.py \\
        --event-name <name> --event-path <file> --run-url <url>

Run by the Dispatcher's `report-failure` job, so a failure shows up where the owner looks and
not only as a line on the status issue. Deterministic: it reads job results and event
metadata, never issue or comment text. It writes one comment per run and changes no label.
"""
import argparse
import json
import os
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import dispatcher  # noqa: E402

NAMES = {
    "route": "The Dispatcher (routing)", "settle": "The Dispatcher (routing a result)",
    "settle-rework": "The Dispatcher (routing a result)", "builder": "The Builder",
    "builder-rework": "The Builder (rework)", "inspector": "The Inspector",
    "pick": "The Dispatcher (picking the next CR)", "create-crs": "Creating the CRs",
    "challenger-design": "The Challenger",
    "approval": "The request for your approval"}
# builder.yml's publish job comments on its own failure, with the run link.
REPORTS_ITSELF = {"builder", "builder-rework"}
AGAIN = {
    "challenger-design": "To run it again, add the label `challenge`.",
    "approval": "The CR is reviewed; approve its pull request and merge it by hand.",
    "create-crs": "Open the run and use \"Re-run failed jobs\"; CRs that exist are not made twice.",
    "route": "Nothing was started. Open the run and use \"Re-run failed jobs\"."}
AGAIN_DEFAULT = "The run has the log; the issue's label shows the next step."


# @impl ADR-0026 D1 : the one router also reports what went wrong
def failures(needs):
    """The jobs that failed: crashed, timed out, or green with a `failed` result."""
    found = []
    for name in NAMES:
        job = needs.get(name) or {}
        outputs = job.get("outputs") or {}
        # A waiting `pick` is cancelled when a newer one arrives, and that one picks instead.
        crashed = job.get("result") in (("failure",) if name == "pick" else ("failure", "cancelled"))
        said_so = "failed" in (outputs.get("result"), outputs.get("verdict"))
        if crashed or (said_so and name not in REPORTS_ITSELF):
            found.append(name)
    return found


def target(needs, event_name, payload):
    """The issue or pull request to comment on: the route's, else the event's own."""
    for job in ("pick", "route"):
        routed = ((needs.get(job) or {}).get("outputs") or {}).get("issue")
        if routed:
            return int(routed)
    if event_name == "pull_request":
        return payload.get("number")
    if event_name in ("issues", "issue_comment"):
        return payload["issue"]["number"]
    if event_name in ("workflow_run", "status"):
        return (dispatcher.facts(event_name, payload) or {}).get("issue")
    return None


def comment(failed, run_url):
    lines = ["## Pipeline failure", ""]
    for name in failed:
        lines.append(f"- **{NAMES[name]}** did not finish. {AGAIN.get(name, AGAIN_DEFAULT)}")
    return "\n".join([*lines, "", f"[Open the run]({run_url})", ""])


def main(argv=None, env=None, gh=dispatcher.run_gh):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--event-name", required=True)
    parser.add_argument("--event-path", required=True)
    parser.add_argument("--run-url", required=True)
    args = parser.parse_args(argv)
    needs = json.loads((os.environ if env is None else env)["NEEDS"])
    payload = json.loads(pathlib.Path(args.event_path).read_text(encoding="utf-8"))

    failed = failures(needs)
    number = target(needs, args.event_name, payload) if failed else None
    if number is None:
        print(f"nothing to comment: failed jobs {failed}, no issue or pull request")
        return 0
    gh(["issue", "comment", str(number), "--body-file", "-"], stdin=comment(failed, args.run_url))
    print(f"commented on #{number}: {', '.join(failed)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
