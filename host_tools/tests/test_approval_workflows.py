"""Tests for the workflows behind "Approve" and "Merge" (ADR-0026 D9-D11).

Any job that can post a commit status or write to the repository could forge the owner's
approval, so none of them may run code from the pull request it judges (F-024)."""
import pathlib
import re

import pytest

WORKFLOWS = pathlib.Path(__file__).resolve().parents[2] / ".github" / "workflows"


def text(name):
    return (WORKFLOWS / name).read_text(encoding="utf-8").replace("\r\n", "\n")


def jobs(name):
    t = text(name)
    t = t[t.index("\njobs:\n"):]
    return {m.group(1): m.group(2) for m in
            re.finditer(r"^  ([a-z][a-z0-9-]*):\n(.*?)(?=^  \S|\Z)", t, re.M | re.S)}


def writing_jobs():
    """Every runner job with a GITHUB_TOKEN write permission, in any workflow."""
    found = []
    for path in sorted(WORKFLOWS.glob("*.yml")):
        for job, body in jobs(path.name).items():
            permissions = re.search(r"^    permissions:\n((?:      .*\n)+)", body, re.M)
            if "runs-on:" in body and permissions and ": write" in permissions.group(1):
                found.append((path.name, job))
    return found


def test_the_parser_finds_the_jobs_it_must_judge():
    assert ("ci.yml", "bench-gate") in writing_jobs()
    assert ("owner-approval.yml", "post-status") in writing_jobs()


# @test ADR-0026 D9 : no job that can write runs code from the pull request
@pytest.mark.parametrize("name,job", writing_jobs())
def test_a_job_that_can_write_never_runs_the_pull_requests_code(name, job):
    body = jobs(name)[job]
    for step in re.findall(r"^      - uses: actions/checkout@.*?(?=^      - |\Z)", body, re.M | re.S):
        ref = re.search(r"^          ref: (.+)$", step, re.M)
        trusted = {"${{ github.event.repository.default_branch }}",
                   "${{ github.event.pull_request.base.sha }}"}
        on_main_only = name == "release.yml"      # workflow_dispatch from main, checked there
        assert on_main_only or (ref and ref.group(1).split("  #")[0].strip() in trusted), step


def test_owner_approval_runs_on_pushes_and_reviews():
    t = text("owner-approval.yml")
    assert re.search(r"pull_request:\n    types: \[opened, synchronize, reopened, ready_for_review\]", t)
    assert re.search(r"pull_request_review:\n    types: \[submitted, edited, dismissed\]", t)
    assert "pull_request_target" not in t


def test_no_job_is_called_like_the_status_it_posts():
    # GitHub: a check and a status with the same name must both pass.
    names = {job for path in WORKFLOWS.glob("*.yml") for job in jobs(path.name)}
    assert "owner-approval" not in names and "bench" not in names


def test_owner_approval_runs_one_at_a_time_per_pull_request():
    # Two events at once must not let an older answer overwrite a newer one.
    t = text("owner-approval.yml")
    assert "group: owner-approval-${{ github.event.pull_request.number }}" in t


def test_only_one_workflow_posts_the_status():
    hits = [p.name for p in WORKFLOWS.glob("*.yml") if "owner_approval.py" in text(p.name)]
    assert hits == ["owner-approval.yml"]


# @test ADR-0026 D10 : auto-merge by the Builder app, only once the CR awaits the merge
def test_auto_merge_uses_the_builder_app_and_asks_the_owner():
    t = text("approval.yml")
    assert "secrets.BUILDER_APP_PRIVATE_KEY" in t
    assert "requested_reviewers" in t and "--auto --rebase" in t
    assert "github.token" not in t      # a merge by GITHUB_TOKEN starts no workflow


def test_the_dispatcher_starts_approval_from_route_and_from_settle():
    body = jobs("dispatcher.yml")["approval"]
    condition = re.search(r"^    if: (.+)$", body, re.M).group(1)
    assert "needs.route.outputs.start == 'request-approval'" in condition
    assert "needs.settle.outputs.start == 'request-approval'" in condition


def test_a_rework_switches_auto_merge_off_again():
    # Otherwise an early approval of the new commit would merge it before the Inspector looks.
    assert "--disable-auto" in text("builder.yml")


# @test ADR-0026 D11 : a protected path is listed, a workflow change still stops
def test_the_builder_stops_only_for_workflow_files():
    t = text("builder.yml")
    assert "result=protected" not in t
    assert r"^\.github/workflows/" in t


def test_the_path_list_reads_no_label():
    t = text("protected-paths.yml")
    assert "protected-change-approved" not in t and "labeled" not in t


def test_the_live_negative_test_covers_an_app_approval():
    body = jobs("security-check.yml")["app-approval-refused"]
    assert "secrets.BUILDER_APP_PRIVATE_KEY" in body and "secrets.REVIEWER_APP_PRIVATE_KEY" in body
    assert "APPROVE" in body and "owner-approval" in body
