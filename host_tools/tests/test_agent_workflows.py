"""Tests for the agent workflows' claude-code-action steps (ADR-0026).

claude-code-action refuses a run whose triggering actor is a bot. In this pipeline the
Dispatcher reacts to CI runs that the Builder app's push started, so the Builder and the
Inspector must allow exactly that one app: never '*', which would let any bot start an agent.
Found on 2026-11-13: the first Inspector run failed with "Workflow initiated by non-human
actor: builder-github-app"."""
import pathlib
import re

import pytest

WORKFLOWS = pathlib.Path(__file__).resolve().parents[2] / ".github" / "workflows"
ACTION = "anthropics/claude-code-action@"


def action_steps(name):
    text = (WORKFLOWS / name).read_text(encoding="utf-8")
    # Each step that uses the action, up to the next step.
    return [m.group(0) for m in re.finditer(
        r"uses: " + re.escape(ACTION) + r"[0-9a-f]{40}.*?(?=\n      - |\Z)", text, re.S)]


@pytest.mark.parametrize("name", ["builder.yml", "inspector.yml", "challenger.yml"])
def test_the_agent_step_allows_only_the_builder_app(name):
    (step,) = action_steps(name)
    allowed = re.search(r"allowed_bots:\s*['\"]?([^'\"\n]+)", step)
    assert allowed, "allowed_bots missing"
    assert allowed.group(1).strip() == "builder-github-app"


def job_needs(job):
    """The `needs:` of one top-level job in dispatcher.yml, as a list."""
    text = (WORKFLOWS / "dispatcher.yml").read_text(encoding="utf-8").replace("\r\n", "\n")
    text = text[text.index("\njobs:\n"):]      # `status:` is also a trigger name under `on:`
    block = re.search(r"^  " + re.escape(job) + r":\n(.*?)(?=^  \S|\Z)", text, re.M | re.S)
    assert block, f"no job {job}"
    needs = re.search(r"^    needs: (.+)$", block.group(1), re.M).group(1).strip()
    return [n.strip() for n in needs.strip("[]").split(",")]


def test_the_design_challenge_starts_right_after_route():
    # Row 18 is decided by route alone: it sits beside the other agents, not behind settle.
    assert job_needs("challenger-design") == ["route"]


def dispatcher_concurrency():
    """The workflow-level `concurrency:` block of dispatcher.yml (before `jobs:`)."""
    text = (WORKFLOWS / "dispatcher.yml").read_text(encoding="utf-8").replace("\r\n", "\n")
    head = text[:text.index("\njobs:\n")]
    block = re.search(r"^concurrency:\n((?:  .*\n)+)", head, re.M)
    assert block, "no workflow-level concurrency in dispatcher.yml"
    return block.group(1)


def test_ticks_run_one_at_a_time_so_two_cannot_pick_the_same_cr():
    # Challenger finding on #52: a nightly tick and a button press at the same moment could
    # both see the same `ready` CR. Only ticks pick, so only ticks share one group.
    block = dispatcher_concurrency()
    group = re.search(r"group: (.+)", block).group(1)
    assert "github.event_name == 'schedule'" in group
    assert "github.event_name == 'workflow_dispatch'" in group
    assert "'dispatcher-tick'" in group


def test_every_other_event_gets_its_own_group_so_none_is_dropped():
    # GitHub keeps one pending run per group: a shared group would drop label and CI events.
    group = re.search(r"group: (.+)", dispatcher_concurrency()).group(1)
    assert "github.run_id" in group


def test_a_waiting_tick_never_cancels_the_running_one():
    assert re.search(r"cancel-in-progress: false", dispatcher_concurrency())


def job_text(job):
    text = (WORKFLOWS / "dispatcher.yml").read_text(encoding="utf-8").replace("\r\n", "\n")
    text = text[text.index("\njobs:\n"):]
    return re.search(r"^  " + re.escape(job) + r":\n(.*?)(?=^  \S|\Z)", text, re.M | re.S).group(1)


def test_row7_an_inspector_changes_verdict_starts_the_builder_rework():
    # Found live on #50 (2026-11-14): settle decided `start: rework`, but no job read it,
    # so the CR stalled in `rework`. Row 7 is decided by settle.
    assert job_needs("builder-rework") == ["route", "settle"]
    block = job_text("builder-rework")
    assert "needs.settle.outputs.start == 'rework'" in block
    assert "uses: ./.github/workflows/builder.yml" in block
    assert "mode: rework" in block


def test_row10_the_rework_builders_result_is_routed_too():
    # A blocked or failed rework goes to the owner (row 10), like a first build.
    assert job_needs("settle-rework") == ["route", "builder-rework"]
    block = job_text("settle-rework")
    assert "needs.builder-rework.result != 'skipped'" in block
    assert "dispatcher.py settle" in block and "--builder" in block


def test_status_reports_the_rework_round():
    needs = job_needs("status")
    assert "builder-rework" in needs and "settle-rework" in needs
    assert "needs.settle-rework.outputs.line" in job_text("status")


def test_every_dispatcher_call_reads_the_pause_switch():
    # Build step 10: PIPELINE_PAUSED stops routing in both route and settle, so a job that
    # was already running when the owner paused changes no label when it finishes.
    text = (WORKFLOWS / "dispatcher.yml").read_text(encoding="utf-8").replace("\r\n", "\n")
    joined = text.replace("\\\n", " ")       # one shell command per line
    calls = re.findall(r"python host_tools/dispatcher\.py (?:decide|next|settle)[^\n]*", joined)
    assert len(calls) == 4                     # route, pick, settle, settle-rework
    for call in calls:
        assert "$PAUSED" in call
    assert text.count("PAUSED: ${{ vars.PIPELINE_PAUSED == 'true' && '--paused' || '' }}") == 4


@pytest.mark.parametrize("name", ["builder.yml", "inspector.yml", "challenger.yml"])
def test_the_action_is_pinned_to_a_commit(name):
    assert action_steps(name), f"{name}: claude-code-action not pinned to a 40-hex commit"


# --- F-023: the challenge label on a pull request ----------------------------------------

def dispatcher_job(job):
    text = (WORKFLOWS / "dispatcher.yml").read_text(encoding="utf-8").replace("\r\n", "\n")
    text = text[text.index("\njobs:\n"):]
    return re.search(r"^  " + re.escape(job) + r":\n(.*?)(?=^  \S|\Z)", text, re.M | re.S).group(1)


@pytest.mark.parametrize("job", ["route", "report-failure"])
def test_jobs_that_write_on_pull_requests_have_the_permission(job):
    # `issues: write` does not cover a pull request: removing `challenge` from one failed.
    text = dispatcher_job(job)
    assert "      issues: write" in text and "      pull-requests: write" in text
    assert "      contents: read" in text


def test_no_agent_job_gained_a_write_permission():
    for job in ("builder", "inspector", "challenger-design", "builder-rework"):
        assert ": write" not in dispatcher_job(job), job


def test_the_dispatcher_hears_an_opened_pull_request():
    text = (WORKFLOWS / "dispatcher.yml").read_text(encoding="utf-8")
    types = re.search(r"  pull_request:\s+types: \[([^\]]+)\]", text).group(1)
    assert {t.strip() for t in types.split(",")} == {"opened", "ready_for_review", "closed",
                                                     "labeled"}


def test_report_failure_waits_for_every_agent_and_runs_only_on_a_failure():
    assert set(job_needs("report-failure")) == set(job_needs("status"))
    condition = re.search(r"^    if: (.+)$", dispatcher_job("report-failure"), re.M).group(1)
    assert condition.startswith("always()")
    for word in ('"failure"', '"cancelled"', '"failed"'):
        assert word in condition


# --- F-025: the prompt's end marker ------------------------------------------------------

@pytest.mark.parametrize("name", ["builder.yml", "inspector.yml", "challenger.yml"])
def test_the_prompts_end_marker_starts_on_its_own_line(name):
    text = (WORKFLOWS / name).read_text(encoding="utf-8")
    assert re.search(r'cat "\$RUNNER_TEMP/prompt\.md"; echo; echo "\$delim"', text)


def test_no_workflow_cuts_a_diff_by_bytes():
    for path in WORKFLOWS.glob("*.yml"):
        assert "head -c" not in path.read_text(encoding="utf-8"), path.name


@pytest.mark.parametrize("name,source,limit", [("challenger.yml", "gh pr diff", 90000),
                                               ("inspector.yml", "git diff", 60000)])
def test_the_reviewers_get_the_selected_diff(name, source, limit):
    """Linux allows 128 KB for one environment value, and the prompt is one."""
    text = (WORKFLOWS / name).read_text(encoding="utf-8")
    line = next(l for l in text.splitlines() if f"diff_material.py --limit {limit}" in l)
    assert source in line


# F-029: the Builder didn't know its commands, tried others and reported that nothing works.
@pytest.mark.parametrize("name", ["builder", "inspector"])
def test_an_agent_is_told_every_command_it_may_run(name):
    workflow = (WORKFLOWS / f"{name}.yml").read_text(encoding="utf-8")
    allowed = re.search(r'--allowedTools "([^"]*)"', workflow).group(1)
    told = (WORKFLOWS.parents[1] / ".claude" / "agents" / f"{name}.md").read_text(encoding="utf-8")
    commands = [c.removesuffix(":*") for c in re.findall(r"Bash\(([^)]*)\)", allowed)]
    assert commands and [c for c in commands if f"`{c}" not in told] == []


# --- ADR-0026 D13: no waiting -------------------------------------------------------------

def test_only_one_job_picks_a_cr_and_it_runs_alone():
    block = job_text("pick")
    assert "      group: cr-pick\n" in block and "cancel-in-progress: false" in block
    assert "dispatcher.py next" in block
    text = (WORKFLOWS / "dispatcher.yml").read_text(encoding="utf-8")
    assert text.count("python host_tools/dispatcher.py next") == 1


def test_creating_the_crs_shares_no_group_so_it_is_never_dropped():
    assert "concurrency:" not in job_text("create-crs")


def test_the_builder_starts_from_the_pick_or_from_a_rework():
    assert set(job_needs("builder")) == {"route", "pick"}
    condition = re.search(r"^    if: (.+)$", job_text("builder"), re.M).group(1)
    assert condition.startswith("always()")
    assert "needs.pick.outputs.start == 'build'" in condition
    assert "needs.route.outputs.start == 'rework'" in condition


def test_the_planner_is_gone():
    assert not (WORKFLOWS / "planner.yml").exists()
    assert "planner" not in (WORKFLOWS / "dispatcher.yml").read_text(encoding="utf-8").lower()


def test_the_builder_checks_the_approved_text_again():
    assert "cr_queue.py approved" in (WORKFLOWS / "builder.yml").read_text(encoding="utf-8")


def test_the_inspectors_evidence_runs_the_c_tests_too():
    # The NVM is C: pytest alone would show "tests first" for a CR it cannot test.
    text = (WORKFLOWS / "inspector.yml").read_text(encoding="utf-8")
    assert 'bash -c "make test && python -m pytest host_tools -q"' in text
