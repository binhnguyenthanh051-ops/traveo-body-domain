#!/usr/bin/env python3
"""The Dispatcher: the agent pipeline's one router (docs/design/agent-pipeline.md section 3).

Deterministic, not an agent. It reads labels, events and who acted, never issue or comment
text. For each event it checks the pause switch, the author rule and the rework round, maps
the CR's state to the next step (section 6), says which agent to start, and writes one
status line, also when it does nothing.

    python host_tools/dispatcher.py decide --event-name <name> --event-path <file> --owner <login> [--paused]
    python host_tools/dispatcher.py next --owner <login> [--paused]
    python host_tools/dispatcher.py settle --issue <n> --owner <login> (--builder <result> | --inspector <verdict>) [--paused]

Both print the decision as JSON: {"issue", "add", "remove", "start", "line", "comment"}. The workflow
applies the label changes and starts the agent job named in "start" (build, rework, inspect).
"""
import argparse
import dataclasses
import json
import pathlib
import re
import subprocess
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import cr_numbers  # noqa: E402
import cr_queue  # noqa: E402

STATES = ("draft", "ready", "building", "review", "rework", "needs-bench",
          "awaiting-merge", "waiting-for-me", "done")
CAP = 2                 # rework rounds before the owner referees
REFEREE_ROUND = CAP + 1  # the one extra round after the owner's answer
CR_BRANCH = re.compile(r"cr/(\d+)")
# Row 21: the documents the Challenger reviews when the owner opens a pull request.
DESIGN_DOC = re.compile(r"docs/architecture/decisions/ADR-\d{4}[^/]*\.md|docs/design/.+\.md"
                        r"|docs/crs/ADR-\d{4}\.toml")


@dataclasses.dataclass
class Decision:
    issue: int | None
    add: list
    remove: list
    start: str | None    # "build" | "rework" | "inspect" | "request-approval" | ... | None
    line: str
    comment: dict | None = None      # {"issue", "body"}: said where the owner looks

    def as_dict(self):
        return dataclasses.asdict(self)


def _state(labels):
    found = [s for s in STATES if s in labels]
    return found[0] if len(found) == 1 else None


def _round(labels):
    rounds = [int(l.split(":")[1]) for l in labels if re.fullmatch(r"round:\d+", l)]
    return max(rounds, default=0)


def _decide(issue, labels, add=(), remove=(), start=None, line=""):
    add, remove = set(add), set(remove) - set(add)
    return Decision(issue, sorted(add - set(labels)), sorted(remove & set(labels)), start,
                    f"#{issue}: {line}" if issue else line)


def _nothing(issue, line, comment=None):
    return Decision(issue, [], [], None, f"#{issue}: {line}" if issue else line, comment)


def _next(line):
    """Look for the next CR. A job of its own picks it (`next`), one at a time."""
    return Decision(None, [], [], "next-cr", line)


def _failed(issue, labels, state, why):
    """A failed CI run, review or bench: rework, or the owner, or back to draft."""
    r = _round(labels)
    rounds = {l for l in labels if l.startswith("round:")}
    if r >= REFEREE_ROUND:
        return _decide(issue, labels, add={"draft"}, remove={state} | rounds,
                       line=f"{why} in the referee round: back to draft")
    if r >= CAP:
        return _decide(issue, labels, add={"waiting-for-me"}, remove={state},
                       line=f"{why}, rework cap ({CAP}) reached: waiting for the owner")
    return _decide(issue, labels, add={"rework", f"round:{r + 1}"}, remove={state} | rounds,
                   start="rework", line=f"{why}: rework round {r + 1} of {CAP}")


def route(event, labels, owner, paused):
    """The routing table. `labels` are the CR's labels now; returns a Decision."""
    kind, issue = event["kind"], event.get("issue")
    if paused:
        return _nothing(issue, f"paused (PIPELINE_PAUSED): {kind} event not routed")
    state = _state(labels)

    if kind == "comment":
        return _nothing(issue, f"comment by {event['actor']}: comments never route")

    if kind == "opened":
        if not event.get("same_repo", False):
            return _nothing(issue, "pull request from a fork ignored")
        if event["actor"] != owner:
            return _nothing(issue, f"pull request opened by {event['actor']}: nothing to route")
        if event.get("draft"):
            return _nothing(issue, "draft pull request: the Challenger waits until it is ready")
        if not event.get("design"):
            return _nothing(issue, "pull request opened: no ADR or design note changed")
        return _decide(issue, labels, start="challenge-design",
                       line="pull request with a design change: the Challenger reviews it")

    if kind == "label":
        label, actor = event["label"], event["actor"]
        if actor != owner:
            return _nothing(issue, f"label '{label}' added by {actor} ignored: "
                                   "only the owner's labels route")
        if label == "challenge":
            return _decide(issue, labels, remove={"challenge"}, start="challenge-design",
                           line="challenge: the Challenger reviews the design")
        if label == "rework" and "waiting-for-me" in labels:
            r = _round(labels)
            rounds = {l for l in labels if l.startswith("round:")}
            return _decide(issue, labels, add={"rework", f"round:{r + 1}"},
                           remove={"waiting-for-me"} | rounds, start="rework",
                           line=f"owner answered: one more round (round {r + 1})")
        if label == "ready":
            return _next(f"#{issue}: ready")
        return _nothing(issue, f"label '{label}' by the owner: nothing to route")

    if kind == "tick":
        return _next("tick")

    if kind == "main_ci":
        if not event["push"] or not event["same_repo"]:
            return _nothing(None, "host CI on a branch called main, not our push: ignored")
        if event["conclusion"] == "success":
            return _next("main is green")
        line = f"host CI on main: {event['conclusion']}, no new CR starts"
        body = (f"**Host CI failed on `main` after this merge** ({event['conclusion']}). No new CR "
                f"starts until it is green. [Open the run]({event.get('url')})")
        return _nothing(None, line, {"issue": event["pr"], "body": body} if event.get("pr") else None)

    # @impl ADR-0026 D12 : only the owner's merge of a CR list creates CRs
    if kind == "merged_pr":
        if not event["same_repo"]:
            return _nothing(issue, "merge from a fork ignored")
        if not event.get("lists"):
            return _nothing(issue, "merged, no CR list in it")
        if event["merged_by"] != owner:
            why = f"merged by {event['merged_by']}, not the owner: no CR created from its list"
            return _nothing(issue, why, {"issue": issue, "body": f"This pull request was {why}."})
        return _decide(issue, labels, start="create-crs", line="CR list merged by the owner")

    # @impl ADR-0026 D8 : CI results and merges from a fork never route
    if kind in ("ci", "merged") and not event.get("same_repo", False):
        return _nothing(issue, f"{kind} event from a fork ignored")

    if kind == "ci":
        if state == "review" and event["conclusion"] == "success":
            return _decide(issue, labels, start="inspect",
                           line="host CI green again in review: inspect again")
        if state not in ("building", "rework"):
            return _nothing(issue, f"CI {event['conclusion']} ignored in state {state}")
        if event["conclusion"] == "success":
            return _decide(issue, labels, add={"review"}, remove={state}, start="inspect",
                           line="host CI green: review")
        return _failed(issue, labels, state, f"host CI {event['conclusion']}")

    if kind == "inspector":
        if state != "review":
            return _nothing(issue, f"Inspector verdict ignored in state {state}")
        if event["verdict"] == "failed":
            return _decide(issue, labels, add={"waiting-for-me"}, remove={state},
                           line="Inspector run failed: waiting for the owner")
        if event["verdict"] != "approve":
            return _failed(issue, labels, state, "Inspector findings")
        if "level:host" in labels:
            # @impl ADR-0026 D10 : ask the owner and switch on auto-merge, only from here
            return _decide(issue, labels, add={"awaiting-merge"}, remove={state},
                           start="request-approval",
                           line="approved, host only: waiting for the owner's approval")
        if "level:on-target" in labels or "level:both" in labels:
            return _decide(issue, labels, add={"needs-bench"}, remove={state},
                           line="approved: bench booked")
        return _decide(issue, labels, add={"waiting-for-me"}, remove={state},
                       line="approved, but no level label: waiting for the owner")

    if kind == "bench":
        if state != "needs-bench":
            return _nothing(issue, f"bench result ignored in state {state}")
        if event["conclusion"] == "success":
            return _decide(issue, labels, add={"awaiting-merge"}, remove={state},
                           start="request-approval",
                           line="bench pass: waiting for the owner's approval")
        return _failed(issue, labels, state, "bench fail")

    if kind == "builder":
        if event["result"] == "done":
            return _nothing(issue, "Builder published; host CI routes next")
        return _decide(issue, labels, add={"waiting-for-me"}, remove={state} if state else (),
                       line=f"Builder {event['result']}: waiting for the owner")

    if kind == "merged":
        clear = {s for s in STATES if s in labels} | {l for l in labels if l.startswith("round:")}
        return _decide(issue, labels, add={"done"}, remove=clear, line="merged: done")

    return _nothing(issue, f"{kind} event: nothing to route")


def _cr_number(branch):
    m = CR_BRANCH.fullmatch(branch or "")
    return int(m.group(1)) if m else None


def facts(event_name, payload):
    """GitHub event payload -> route() event, from metadata only. None: not ours."""
    if event_name in ("schedule", "workflow_dispatch"):
        return {"kind": "tick"}
    if event_name == "issues" and payload.get("action", "labeled") == "labeled":
        return {"kind": "label", "issue": payload["issue"]["number"],
                "label": payload["label"]["name"], "actor": payload["sender"]["login"]}
    if event_name == "issue_comment":
        return {"kind": "comment", "issue": payload["issue"]["number"],
                "actor": payload["sender"]["login"]}
    repo = payload.get("repository", {}).get("full_name")
    if event_name == "workflow_run":
        run = payload["workflow_run"]
        if run.get("head_branch") == "main":
            return {"kind": "main_ci", "conclusion": run["conclusion"],
                    "push": run.get("event") == "push", "sha": run.get("head_sha"),
                    "same_repo": (run.get("head_repository") or {}).get("full_name") == repo,
                    "url": run.get("html_url")}
        issue = _cr_number(run.get("head_branch"))
        if issue is None:
            return None
        return {"kind": "ci", "issue": issue, "conclusion": run["conclusion"],
                "same_repo": (run.get("head_repository") or {}).get("full_name") == repo}
    if event_name == "pull_request" and payload.get("action") == "labeled":
        return {"kind": "label", "issue": payload["number"],
                "label": payload["label"]["name"], "actor": payload["sender"]["login"]}
    if event_name == "pull_request" and payload.get("action") in ("opened", "ready_for_review"):
        pr = payload["pull_request"]
        return {"kind": "opened", "issue": payload["number"],
                "actor": payload["sender"]["login"], "draft": bool(pr.get("draft")),
                "same_repo": (pr["head"].get("repo") or {}).get("full_name") == repo}
    if event_name == "pull_request":
        pr = payload["pull_request"]
        issue = _cr_number(pr["head"]["ref"])
        if not pr.get("merged"):
            return None
        if issue is None:
            return {"kind": "merged_pr", "issue": payload.get("number"),
                    "merged_by": (pr.get("merged_by") or {}).get("login"),
                    "same_repo": (pr["head"].get("repo") or {}).get("full_name") == repo}
        return {"kind": "merged", "issue": issue,
                "same_repo": (pr["head"].get("repo") or {}).get("full_name") == repo,
                "merged_at": pr.get("merged_at")}
    if event_name == "status":
        if payload.get("context") != "bench" or payload.get("state") not in ("success", "failure", "error"):
            return None
        issues = [n for b in payload.get("branches", []) if (n := _cr_number(b["name"]))]
        if not issues:
            return None
        return {"kind": "bench", "issue": issues[0],
                "conclusion": "success" if payload["state"] == "success" else "failure"}
    return None


def issue_labels(gh, number):
    return {l["name"] for l in json.loads(
        gh(["api", f"repos/{{owner}}/{{repo}}/issues/{number}/labels"]))}


def changes_design(files):
    """True when a pull request adds or changes an ADR or a design note (row 21)."""
    return any(f.get("status") != "removed" and DESIGN_DOC.fullmatch(f["filename"])
               for f in files)


def pull_files(gh, number):
    return json.loads(gh(["api", "--paginate",
                          f"repos/{{owner}}/{{repo}}/pulls/{number}/files?per_page=100"]))


def merge_numbers(gh, event, owner):
    """Row 13 logs the three numbers per CR (section 8). A timeline that cannot be read
    costs the numbers, never the routing: cr_numbers.py recomputes them later."""
    try:
        timeline = cr_queue.timeline(gh, event["issue"])
        return cr_numbers.line(cr_numbers.numbers(timeline, owner, event.get("merged_at")))
    except (subprocess.CalledProcessError, ValueError, KeyError):
        return "numbers: not available (run cr_numbers.py)"


def run_gh(args, stdin=None):
    try:
        return subprocess.run(["gh", *args], check=True, capture_output=True,
                              text=True, encoding="utf-8", input=stdin).stdout
    except subprocess.CalledProcessError as error:
        print(error.stderr or "", file=sys.stderr)   # GitHub's own reason, for the job log
        raise


def main(argv=None, gh=run_gh):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = parser.add_subparsers(dest="command", required=True)
    p_decide = sub.add_parser("decide", help="route a GitHub event")
    p_decide.add_argument("--event-name", required=True)
    p_decide.add_argument("--event-path", required=True)
    p_settle = sub.add_parser("settle", help="route an agent job's result")
    p_settle.add_argument("--issue", required=True, type=int)
    who = p_settle.add_mutually_exclusive_group(required=True)
    who.add_argument("--builder", choices=["done", "blocked", "failed"])
    who.add_argument("--inspector", choices=["approve", "changes", "failed"])
    p_next = sub.add_parser("next", help="take the next CR, if one may start")
    p_next.add_argument("--root", type=pathlib.Path, default=cr_queue.cr_list.ROOT)
    for p in (p_decide, p_settle, p_next):
        p.add_argument("--owner", required=True)
        p.add_argument("--paused", action="store_true")
    args = parser.parse_args(argv)

    if args.command == "decide":
        payload = json.loads(pathlib.Path(args.event_path).read_text(encoding="utf-8"))
        event = facts(args.event_name, payload)
        if event is None:
            decision = _nothing(None, f"{args.event_name} event: not a pipeline event")
        else:
            if event["kind"] == "merged_pr" and not args.paused and event["same_repo"]:
                event["lists"] = [f["filename"] for f in pull_files(gh, event["issue"])
                                  if f.get("status") != "removed"
                                  and cr_queue.cr_list.LIST_FILE.fullmatch(f["filename"])]
            if (event["kind"] == "main_ci" and event["conclusion"] != "success"
                    and event["push"] and event["same_repo"]):
                pulls = json.loads(gh(["api", f"repos/{{owner}}/{{repo}}/commits/{event['sha']}/pulls"]))
                event["pr"] = pulls[0]["number"] if pulls else None
            if (event["kind"] == "opened" and not args.paused and event["same_repo"]
                    and event["actor"] == args.owner):
                event["design"] = changes_design(pull_files(gh, event["issue"]))
            labels = issue_labels(gh, event["issue"]) if event.get("issue") else set()
            decision = route(event, labels, args.owner, args.paused)
            if event["kind"] == "merged" and "done" in decision.add:
                decision.line += "; " + merge_numbers(gh, event, args.owner)
    elif args.command == "next":
        if args.paused:
            decision = _nothing(None, "paused (PIPELINE_PAUSED): no CR started")
        else:
            try:
                number, why = cr_queue.next_cr(gh, args.owner, args.root)
                decision = (_nothing(None, why) if number is None else
                            _decide(number, {"ready"}, add={"building"}, remove={"ready"},
                                    start="build", line="building"))
            except cr_queue.Refused as refused:
                decision = _decide(refused.number, {"ready"}, add={"waiting-for-me"},
                                   remove={"ready"}, line=f"not built: {refused.reason}")
                decision.comment = {"issue": refused.number, "body": (
                    f"**Not built: {refused.reason}.** The queue stops here, because later CRs may "
                    "build on this one. Undo the edit, or change the list in a pull request; then "
                    "replace `waiting-for-me` with `ready`.")}
    else:
        if args.builder:
            event = {"kind": "builder", "issue": args.issue, "result": args.builder}
        else:
            event = {"kind": "inspector", "issue": args.issue, "verdict": args.inspector}
        decision = route(event, issue_labels(gh, args.issue), args.owner, args.paused)
    print(json.dumps(decision.as_dict()))
    return 0


if __name__ == "__main__":
    sys.exit(main())
