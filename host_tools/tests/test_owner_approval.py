"""Tests for owner_approval -- the one status that says "the owner approved this commit".

ADR-0026 D9. On an agent's pull request it is green only for the owner's latest review, an
approval, on the current head. An app's approval must never count, whatever else is true."""
import json
import pathlib
import sys

import pytest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
import owner_approval  # noqa: E402

OWNER = "owner"
HEAD, OLD = "a" * 40, "b" * 40
BUILDER = {"login": "builder-github-app[bot]", "type": "Bot"}
REVIEWER = {"login": "reviewer-github-app[bot]", "type": "Bot"}
ME = {"login": OWNER, "type": "User"}


def pr(author=BUILDER, repo="o/r"):
    return {"number": 90, "user": author,
            "head": {"sha": HEAD, "ref": "cr/90", "repo": {"full_name": repo}},
            "base": {"repo": {"full_name": "o/r"}}}


def review(state="APPROVED", who=ME, sha=HEAD):
    return {"state": state, "user": who, "commit_id": sha}


def push(who=OWNER, sha=HEAD):
    return {"after": sha, "actor": {"login": who}}


def state(pull, reviews=(), pushes=()):
    return owner_approval.decide(pull, list(reviews), list(pushes), OWNER)[0]


# --- an agent's pull request --------------------------------------------------------------

# @test ADR-0026 D9 : the owner's approval of the current head turns it green
def test_the_owners_approval_of_the_head_is_green():
    assert state(pr(), [review()]) == "success"


# @test ADR-0026 D9 : an app's approval never counts
@pytest.mark.parametrize("who", [
    BUILDER, REVIEWER, {"login": "github-actions[bot]", "type": "Bot"},
    {"login": "stranger", "type": "User"},
    {"login": OWNER, "type": "Bot"},              # an app that carries the owner's name
    {"login": OWNER + "[bot]", "type": "Bot"},
    None,                                         # a deleted account
])
def test_nobody_elses_approval_counts(who):
    assert state(pr(), [review(who=who)]) == "pending"


def test_an_apps_approval_after_the_owners_request_for_changes_changes_nothing():
    assert state(pr(), [review("CHANGES_REQUESTED"), review(who=REVIEWER)]) == "failure"


def test_no_review_is_pending():
    assert state(pr()) == "pending"


def test_an_approval_of_an_older_commit_is_pending():
    assert state(pr(), [review(sha=OLD)]) == "pending"


@pytest.mark.parametrize("last,expected", [("CHANGES_REQUESTED", "failure"),
                                           ("DISMISSED", "pending")])
def test_the_owners_latest_decision_wins(last, expected):
    assert state(pr(), [review(), review(last)]) == expected


def test_a_plain_comment_does_not_take_an_approval_back():
    assert state(pr(), [review(), review("COMMENTED")]) == "success"


def test_who_pushed_does_not_matter_on_an_agents_pull_request():
    assert state(pr(), [], [push(OWNER)]) == "pending"


# --- the owner's own pull request ---------------------------------------------------------

# @test ADR-0026 D9 : the owner's own pull request needs no review, but the owner's push
def test_the_owners_pull_request_is_green_when_the_owner_pushed_the_head():
    assert state(pr(ME), [], [push(OWNER)]) == "success"


@pytest.mark.parametrize("pushes", [
    [push("builder-github-app[bot]")],
    [push("github-actions[bot]")],
    [push(OWNER, OLD)],                                             # the head's push is unknown
    [push("builder-github-app[bot]"), push(OWNER, OLD)],            # newest first
    [],
])
def test_the_owners_pull_request_waits_when_someone_else_pushed(pushes):
    assert state(pr(ME), [], pushes) == "pending"


def test_an_app_approval_does_not_help_an_app_push_on_the_owners_branch():
    assert state(pr(ME), [review(who=REVIEWER)], [push("builder-github-app[bot]")]) == "pending"


def test_a_fork_is_never_green_by_itself():
    assert state(pr(ME, repo="x/r"), [], [push(OWNER)]) == "pending"
    gone = pr(ME)
    gone["head"]["repo"] = None
    assert state(gone, [], [push(OWNER)]) == "pending"


# --- main: reads GitHub now, not the event, and posts on the head it judged ---------------

def run_main(pull, reviews=(), pushes=()):
    posted = []

    def gh(args, stdin=None):
        path = args[-1]
        if "/reviews" in path:
            return json.dumps(list(reviews))
        if "/activity" in path:
            return json.dumps(list(pushes))
        if "/statuses/" in path:
            posted.append((path, json.loads(stdin)))
            return "{}"
        return json.dumps(pull)
    assert owner_approval.main(["--pr", "90", "--owner", OWNER], gh=gh) == 0
    return posted


def test_main_posts_the_status_on_the_current_head():
    (path, body), = run_main(pr(), [review()])
    assert path.endswith(f"/statuses/{HEAD}")
    assert body["context"] == "owner-approval" and body["state"] == "success"
    assert len(body["description"]) <= 140          # GitHub refuses longer ones


def test_main_posts_pending_for_an_app_approval():
    (_, body), = run_main(pr(), [review(who=REVIEWER)])
    assert body["state"] == "pending"
