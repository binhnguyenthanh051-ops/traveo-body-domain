"""Tests for the queue without waiting (ADR-0026 D13): one CR at a time, only on a green main."""
import json
import pathlib
import sys

import pytest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
import cr_queue  # noqa: E402
import dispatcher  # noqa: E402
from test_cr_list import item, root  # noqa: E402,F401  (root is a fixture)

OWNER = "owner"
ACTIONS = "github-actions[bot]"
GREEN = {"status": "completed", "conclusion": "success"}


def issue(number, *labels):
    return {"number": number, "title": f"CR {number}", "body": "", "user": {"login": OWNER},
            "created_at": f"2026-12-{number:02d}T00:00:00Z", "labels": [{"name": n} for n in labels]}


class FakeGh:
    def __init__(self, issues, main=GREEN, ready_by=OWNER):
        self.issues, self.main, self.ready_by, self.calls = issues, main, ready_by, []

    def __call__(self, args, stdin=None):
        self.calls.append(args)
        path = args[-1] if args[:2] != ["api", "graphql"] else "graphql"
        if path == "graphql":
            return json.dumps({"data": {"repository": {"issue": {"userContentEdits": {"nodes": []}}}}})
        if "/actions/workflows/ci.yml/runs" in path:
            return json.dumps({"workflow_runs": [self.main] if self.main else []})
        if "/timeline" in path:
            return json.dumps([{"event": "labeled", "label": {"name": "ready"},
                                "actor": {"login": self.ready_by}, "created_at": "2026-12-01T00:00:00Z"}])
        if "labels=ready" in path:
            return json.dumps([i for i in self.issues if {"name": "ready"} in i["labels"]])
        return json.dumps(self.issues)


def next_cr(gh, where=pathlib.Path(".")):
    return cr_queue.next_cr(gh, OWNER, where)


def test_the_oldest_ready_cr_is_next():
    assert next_cr(FakeGh([issue(9, "cr", "ready"), issue(4, "cr", "ready")]))[0] == 4


# @test ADR-0026 D13 : one CR at a time, a stuck one included
@pytest.mark.parametrize("state", ["building", "review", "rework", "needs-bench",
                                   "awaiting-merge", "waiting-for-me"])
def test_nothing_starts_while_a_cr_is_running(state):
    number, why = next_cr(FakeGh([issue(3, "cr", state), issue(4, "cr", "ready")]))
    assert number is None and "#3" in why and state in why


@pytest.mark.parametrize("state", ["draft", "done"])
def test_a_draft_or_done_cr_blocks_nothing(state):
    assert next_cr(FakeGh([issue(3, "cr", state), issue(4, "cr", "ready")]))[0] == 4


# @test ADR-0026 D13 : no new CR on a main that is not green
@pytest.mark.parametrize("main", [
    {"status": "completed", "conclusion": "failure"},
    {"status": "in_progress", "conclusion": None}, None])
def test_nothing_starts_until_main_is_green(main):
    number, why = next_cr(FakeGh([issue(4, "cr", "ready")], main=main))
    assert number is None and "main" in why


def test_a_cr_from_the_list_is_taken_with_ready_from_the_dispatcher(root):  # noqa: F811
    cr = {**item(root), "created_at": "2026-12-26T00:00:00Z"}
    assert next_cr(FakeGh([cr], ready_by=ACTIONS), root)[0] == 90


def as_the_builder_sees_it(cr, taken_by=ACTIONS):
    """GitHub after the Dispatcher's own decision was applied: `ready` is gone, `building` is there."""
    def event(kind, name, who, at):
        return {"event": kind, "label": {"name": name}, "actor": {"login": who}, "created_at": at}
    events = [event("labeled", "ready", ACTIONS, "2026-12-28T13:14:07Z"),
              event("unlabeled", "ready", taken_by, "2026-12-28T13:14:44Z"),
              event("labeled", "building", ACTIONS, "2026-12-28T13:14:44Z")]
    labels = [l for l in cr["labels"] if l["name"] != "ready"] + [{"name": "building"}]
    return {**cr, "labels": labels}, lambda args, stdin=None: json.dumps(events)


# @test ADR-0026 D12 : the picker and the Builder job agree on the same CR (F-027, first live run)
def test_a_cr_the_dispatcher_started_passes_the_builders_own_check(root):  # noqa: F811
    cr = {**item(root), "created_at": "2026-12-26T00:00:00Z"}
    assert next_cr(FakeGh([cr], ready_by=ACTIONS), root)[0] == cr["number"]
    started, gh = as_the_builder_sees_it(cr)
    assert cr_queue.refusal(gh, started, OWNER, root) is None


def test_a_started_cr_that_was_edited_or_withdrawn_is_still_refused(root):  # noqa: F811
    started, gh = as_the_builder_sees_it(item(root))
    assert "differs" in cr_queue.refusal(gh, {**started, "title": "something else"}, OWNER, root)
    started, gh = as_the_builder_sees_it(item(root), taken_by="builder-app[bot]")
    assert "ready was set by None" in cr_queue.refusal(gh, started, OWNER, root)


def two_crs(root, **change):  # noqa: F811
    """The list's first CR (changed), then its second, created in the same second."""
    same = {"created_at": "2026-12-26T00:00:00Z"}
    return [{**item(root, "write"), **same, "number": 91}, {**item(root, **change), **same}]


def test_crs_created_in_the_same_second_keep_the_list_order(root):  # noqa: F811
    assert next_cr(FakeGh(two_crs(root), ready_by=ACTIONS), root)[0] == 90


# @test ADR-0026 D12 : a refused CR stops the queue, because a later one may build on it
@pytest.mark.parametrize("change", [{"title": "something else"}, {"body": "the marker is gone"}])
def test_an_edited_cr_from_the_list_stops_the_queue(root, capsys, change):  # noqa: F811
    gh = FakeGh(two_crs(root, **change), ready_by=ACTIONS)
    dispatcher.main(["next", "--owner", OWNER, "--root", str(root)], gh=gh)
    d = json.loads(capsys.readouterr().out)
    assert (d["issue"], d["start"]) == (90, None)
    assert (d["add"], d["remove"]) == (["waiting-for-me"], ["ready"])
    assert d["comment"]["issue"] == 90 and "Not built" in d["comment"]["body"]


def test_the_dispatchers_ready_does_not_count_on_an_issue_that_is_not_from_a_list():
    number, _ = next_cr(FakeGh([issue(4, "cr", "ready")], ready_by=ACTIONS))
    assert number is None


# --- the Dispatcher's side ------------------------------------------------------------

def route(event, labels=(), paused=False):
    return dispatcher.route(event, set(labels), OWNER, paused)


@pytest.mark.parametrize("event", [
    {"kind": "tick"},
    {"kind": "label", "issue": 43, "label": "ready", "actor": OWNER},
    {"kind": "main_ci", "conclusion": "success", "push": True, "same_repo": True},
])
def test_rows_1_12_and_23_look_for_the_next_cr(event):
    d = route(event)
    assert (d.start, d.add, d.remove) == ("next-cr", [], [])
    assert route(event, paused=True).start is None


@pytest.mark.parametrize("change", [{"push": False}, {"same_repo": False}])
def test_row_23_only_for_a_push_to_our_own_main(change):
    event = {"kind": "main_ci", "conclusion": "success", "push": True, "same_repo": True, **change}
    assert route(event).start is None


def test_row_24_a_red_main_starts_nothing_and_is_commented():
    d = route({"kind": "main_ci", "conclusion": "failure", "push": True, "same_repo": True,
               "pr": 91, "url": "https://run"})
    assert d.start is None
    assert d.comment["issue"] == 91 and "https://run" in d.comment["body"]


MERGED = {"kind": "merged_pr", "issue": 81, "merged_by": OWNER, "same_repo": True,
          "lists": ["docs/crs/ADR-0028.toml"]}


def test_row_22_the_owners_merge_of_a_cr_list_creates_the_crs():
    d = route(MERGED)
    assert (d.issue, d.start) == (81, "create-crs")


def test_row_22_someone_elses_merge_creates_nothing_and_is_commented():
    d = route({**MERGED, "merged_by": "builder-github-app[bot]"})
    assert d.start is None and d.comment["issue"] == 81


@pytest.mark.parametrize("change", [{"lists": []}, {"same_repo": False}])
def test_row_22_other_merges_create_nothing(change):
    d = route({**MERGED, **change})
    assert d.start is None and d.comment is None


def test_the_next_command_takes_the_cr_to_building(tmp_path, capsys):
    gh = FakeGh([issue(4, "cr", "ready", "level:host")])
    dispatcher.main(["next", "--owner", OWNER, "--root", str(tmp_path)], gh=gh)
    d = json.loads(capsys.readouterr().out)
    assert (d["issue"], d["start"], d["add"], d["remove"]) == (4, "build", ["building"], ["ready"])


def test_the_next_command_while_paused_reads_nothing(capsys):
    gh = FakeGh([issue(4, "cr", "ready")])
    dispatcher.main(["next", "--owner", OWNER, "--paused"], gh=gh)
    assert json.loads(capsys.readouterr().out)["start"] is None and gh.calls == []


REPO = {"full_name": "o/r"}


def test_facts_host_ci_on_main():
    run = {"head_branch": "main", "conclusion": "success", "event": "push", "head_sha": "abc",
           "html_url": "u", "head_repository": REPO}
    assert dispatcher.facts("workflow_run", {"workflow_run": run, "repository": REPO}) == {
        "kind": "main_ci", "conclusion": "success", "push": True, "same_repo": True,
        "sha": "abc", "url": "u"}


def test_facts_a_merged_pull_request_that_is_no_cr():
    pr = {"merged": True, "merged_by": {"login": OWNER}, "head": {"ref": "docs/adr", "repo": REPO}}
    payload = {"action": "closed", "number": 81, "pull_request": pr, "repository": REPO}
    assert dispatcher.facts("pull_request", payload) == {
        "kind": "merged_pr", "issue": 81, "merged_by": OWNER, "same_repo": True}
