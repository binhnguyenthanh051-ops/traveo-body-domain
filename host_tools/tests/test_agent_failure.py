"""Tests for agent_failure -- every agent failure is commented where the owner looks.

Found on 2026-12-26 (F-023): the owner's `challenge` label on a pull request gave no result.
The Dispatcher's route job had failed, and the only trace was one line on the status issue."""
import json
import pathlib
import sys

import pytest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
import agent_failure  # noqa: E402

RUN = "https://github.com/o/r/actions/runs/1"
OK = {"result": "success", "outputs": {}}
SKIPPED = {"result": "skipped", "outputs": {}}


def needs(**jobs):
    base = {"route": {"result": "success", "outputs": {"issue": "60"}}, "settle": SKIPPED,
            "builder": SKIPPED, "inspector": SKIPPED, "pick": SKIPPED,
            "create-crs": SKIPPED,
            "challenger-design": SKIPPED,
            "builder-rework": SKIPPED, "settle-rework": SKIPPED, "approval": SKIPPED}
    base.update({k.replace("_", "-"): v for k, v in jobs.items()})
    return base


def test_a_failed_result_of_a_green_job_is_a_failure():
    # The Challenger's post job succeeds and reports result=failed when the agent wrote nothing.
    n = needs(challenger_design={"result": "success", "outputs": {"result": "failed"}})
    assert agent_failure.failures(n) == ["challenger-design"]


def test_the_inspectors_failed_verdict_is_a_failure():
    n = needs(inspector={"result": "success", "outputs": {"verdict": "failed"}})
    assert agent_failure.failures(n) == ["inspector"]


@pytest.mark.parametrize("result", ["failure", "cancelled"])
@pytest.mark.parametrize("job", ["route", "builder", "inspector", "create-crs", "challenger-design",
                                 "builder-rework", "settle"])
def test_a_job_that_crashed_or_timed_out_is_a_failure(job, result):
    assert agent_failure.failures(needs(**{job: {"result": result, "outputs": {}}})) == [job]


@pytest.mark.parametrize("outputs", [{"result": "done"}, {"result": "blocked"},
                                     {"verdict": "changes"}])
def test_a_normal_result_is_no_failure(outputs):
    assert agent_failure.failures(needs(builder={"result": "success", "outputs": outputs})) == []


def test_a_builder_that_reported_its_own_failure_gets_no_second_comment():
    # builder.yml's publish job already comments with the run link.
    n = needs(builder={"result": "success", "outputs": {"result": "failed"}})
    assert agent_failure.failures(n) == []


def test_a_failed_approval_request_tells_the_owner_to_merge_by_hand():
    n = needs(approval={"result": "failure", "outputs": {}})
    assert agent_failure.failures(n) == ["approval"]
    assert "by hand" in agent_failure.comment(["approval"], RUN)


def test_a_pick_replaced_by_a_newer_one_is_no_failure():
    # GitHub keeps one waiting run per group and cancels the older one; the newer one picks.
    assert agent_failure.failures(needs(pick={"result": "cancelled", "outputs": {}})) == []
    assert agent_failure.failures(needs(pick={"result": "failure", "outputs": {}})) == ["pick"]


def test_a_failed_first_build_is_commented_on_the_cr_that_was_picked():
    n = needs(pick={"result": "success", "outputs": {"issue": "43"}},
              route={"result": "success", "outputs": {"issue": ""}})
    assert agent_failure.target(n, "workflow_run", {"workflow_run": {"head_branch": "main"}}) == 43


def test_the_target_is_the_issue_the_route_named():
    assert agent_failure.target(needs(), "pull_request", {"number": 81}) == 60


def test_the_target_comes_from_the_event_when_route_itself_failed():
    n = needs(route={"result": "failure", "outputs": {}})
    label = {"action": "labeled", "number": 81, "label": {"name": "challenge"},
             "sender": {"login": "x"}, "pull_request": {"number": 81}}
    assert agent_failure.target(n, "pull_request", label) == 81
    assert agent_failure.target(n, "issues", {"issue": {"number": 52}}) == 52


def test_the_target_of_a_failed_ci_route_is_the_cr():
    n = needs(route={"result": "failure", "outputs": {}})
    run = {"workflow_run": {"head_branch": "cr/43", "conclusion": "success"}}
    assert agent_failure.target(n, "workflow_run", run) == 43
    run["workflow_run"]["head_branch"] = "docs/x"
    assert agent_failure.target(n, "workflow_run", run) is None


def test_the_comment_names_the_agent_links_the_run_and_says_how_to_run_it_again():
    text = agent_failure.comment(["challenger-design"], RUN)
    assert "Challenger" in text and RUN in text and "`challenge`" in text


def main(tmp_path, n, event_name, payload):
    calls = []
    event = tmp_path / "event.json"
    event.write_text(json.dumps(payload), encoding="utf-8")
    code = agent_failure.main(
        ["--event-name", event_name, "--event-path", str(event), "--run-url", RUN],
        env={"NEEDS": json.dumps(n)}, gh=lambda args, stdin=None: calls.append((args, stdin)))
    return code, calls


def test_main_posts_one_comment_on_the_pull_request(tmp_path):
    n = needs(route={"result": "failure", "outputs": {}})
    code, calls = main(tmp_path, n, "pull_request", {"number": 81, "pull_request": {}})
    assert code == 0
    (args, body), = calls
    assert args == ["issue", "comment", "81", "--body-file", "-"]
    assert RUN in body


def test_main_without_a_failure_or_a_target_posts_nothing(tmp_path):
    assert main(tmp_path, needs(), "pull_request", {"number": 81}) == (0, [])
    n = needs(route={"result": "failure", "outputs": {}})
    assert main(tmp_path, n, "schedule", {}) == (0, [])
