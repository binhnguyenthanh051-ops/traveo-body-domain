# ADR-0026: Agent runtime — GitHub Actions, two GitHub Apps, rules the platform enforces

**Status:** accepted · 2026-11-14 (proposed 2026-11-13) · **amendment D9–D13 accepted 2026-12-26** (D9–D11 built in #83, D12–D13 in PR 3) · build step 4 of [the agent pipeline](../../design/agent-pipeline.md)

**Summary.** The pipeline's agents run as GitHub Actions jobs with `claude-code-action`, and
act on GitHub as two GitHub Apps of their own, never as the owner. That separate identity is
what lets GitHub itself enforce "only the owner merges", "only the owner tags" and "a label
counts only when the owner set it". The agent's own job holds no token that can write to
GitHub.

## 1. Context

The design note says "never merges" is enforced by branch protection, not by a prompt
(section 7), and that agents follow only the owner's issues and comments. Both need GitHub to
tell the owner apart from an agent. The step 3 walkthrough showed the gap: every stage acted
as the owner's account.

## 2. Decisions

### D1. Runtime: GitHub Actions with `claude-code-action`, pinned to a commit

`anthropics/claude-code-action@4d75e5f` (v1.0.275), authenticated with the owner's Claude
subscription (`CLAUDE_CODE_OAUTH_TOKEN`). No agent has a trigger of its own: the Dispatcher
(`dispatcher.yml`, design note section 3, added 2026-11-13) owns every trigger and calls each
agent's workflow as a job.

### D2. Identity: two GitHub Apps owned by the owner

| App | Permissions | Used by |
|---|---|---|
| Builder | Contents RW, Issues RW, Pull requests RW, Metadata R. **No Workflows** | the `publish` job of `builder.yml` |
| Reviewer | Issues RW, Pull requests RW, Contents R, Metadata R | Inspector, Challenger (and the Planner until D12). Posts **comments only, never an approval**: an app approval would satisfy `Owner_approval`, and the Builder app could then merge |

Without the Workflows permission, GitHub refuses any app push that changes
`.github/workflows/`. Tokens are minted per job by `actions/create-github-app-token`, scoped
down again per job, and expire within an hour.

### D3. The agent's job holds no GitHub write token

`builder.yml` has two jobs: `build` (the agent; only a read-only `GITHUB_TOKEN` and the OAuth
token) and `publish` (a scripted push, and the pull request on a first build, with the Builder
App token). The agent's commits reach `publish` as a git bundle artifact. Picking the CR,
moving labels and the status line belong to the Dispatcher.

### D4. Rules GitHub enforces

| Ruleset | Rules | Bypass |
|---|---|---|
| `Protect_main_branch` (existing) | PR required, 5 required checks, no force push, no deletion, linear history | **nobody**: the checks apply to the owner too |
| `Owner_approval` | 1 approving review, stale approvals dismissed, last push approved | owner (admin role), **only through a PR merge** |
| `Tags_owner_only` | create, update and delete of any tag | owner, and deploy keys |

Rulesets stack, so the owner's bypass of `Owner_approval` never skips `Protect_main_branch`.
Applied by `host_tools/pipeline_setup.py --apply`.

**Release tags (revised 2026-11-13).** The first plan let GitHub Actions bypass the tag rule
for `release.yml`. GitHub refused it: the GitHub Actions app can be a bypass actor only on an
organization repo (HTTP 422). So `release.yml` pushes the tag over SSH with a **deploy key**,
stored only in a `release` environment that needs the owner's approval for each run and starts
only from `main`. No agent job names that environment, so none gets the key. The DeployKey
bypass covers every deploy key with write access, so `pipeline_setup.py` fails when more than
one exists. Alternative: the owner pushes the tag by hand and `release.yml` only creates the
Release. It is simpler, but then the tag exists before the checks pass.

### D5. A label counts only when the owner added it

An app token can add `ready` (or, until D11, `protected-change-approved`). So `host_tools/cr_queue.py` reads
the issue timeline: the Builder takes an issue only when the owner added `ready` last, and the
`protected-paths` check accepts the approval label only when the owner added it last.

### D6. Builder tool allowlist

```
Read, Edit, Write, Glob, Grep,
Bash(make test), Bash(make lint), Bash(python -m pytest host_tools:*),
Bash(python host_tools/trace_report.py:*), Bash(python host_tools/gen_log_events.py --check),
Bash(git status), Bash(git diff:*), Bash(git log:*), Bash(git show:*),
Bash(git add:*), Bash(git commit:*)
```

Denied: `WebFetch`, `WebSearch`, and every Bash command not listed (`git push`, `gh`, `curl`,
`pip`). `make` and `pytest` run code the agent writes, so this list stops casual misuse, not a
determined agent: D3 and D7 are the boundary.

### D7. Egress: audited now, blocked after measurement

`step-security/harden-runner@1d88384` (v2.22.4) runs first in every job, in `audit` mode. The
endpoints the first runs reach become the `allowed-endpoints` list, and a follow-up CR
switches to `egress-policy: block` with `disable-sudo-and-containers`. No list is guessed.

*Done 2026-11-14.* The lists were measured from StepSecurity insights of audit runs on
2026-11-13 and live in `.github/pipeline/egress.json`, one per job, each host with its reason.
The Inspector had no insights; its list is derived from the same steps in the Builder. The
Builder's build job needs `sudo apt-get` for cppcheck, so instead of
`disable-sudo-and-containers` it does the same thing itself (truncates
`/etc/sudoers.d/runner`, closes the Docker and containerd sockets) right after its tools step,
before any repository or agent code runs, and fails if sudo or Docker still work.

### D8. Fork pull requests never start an agent

Agent jobs on pull request events (from step 5) start only when
`head_repository.full_name == github.repository`, and never use `pull_request_target`.
`workflow_run`, which runs with secrets even for fork PRs, gets the same check.

## 2b. Amendment: approve instead of labels (accepted 2026-12-26)

**Goal (owner):** my only clicks are **Approve** on an agent's pull request and **Merge** on my own.
D9 to D11 are built in PR 2, D12 and D13 in PR 3. After that the pipeline is frozen until Phase 2
step 1a is scored.

### D9. `owner-approval`: a commit status only the owner's review can turn green

A small workflow computes one commit status, `owner-approval`, on the head commit. It is required on
`main`, and only a status posted by GitHub Actions counts.

| Pull request | Green when |
|---|---|
| opened by anyone but the owner (an agent's app, Dependabot) | the owner's **latest** review is *approve*, and it is on the **current** head commit |
| opened by the owner | the owner also made the last push. An app's push to the owner's branch leaves it pending |

- The reviewer is compared by login and account type. **An app's approval never counts.**
- A new commit has no status yet, so an approval never carries over.
- It runs on `pull_request` and `pull_request_review`. Its code comes from the default branch.
- **Why a status and not a normal check:** those two events would create two checks with the same name
  on one commit, and the old red one can keep blocking after the review. For a status, the latest one
  per name wins. The job that posts it has another name (`post-status`): when a check and a status share
  a name, GitHub wants both to pass.
- **Who pushed** comes from GitHub's push history, not from the commit's author, which anyone can write.
- **No job that can write runs code from the pull request.** CI's `bench-gate` did: it ran the pull
  request's own script with `statuses: write`, so an agent's pull request could have posted a green
  `owner-approval` for itself (F-024). `test_approval_workflows.py` now checks every workflow for this.

**`Owner_approval` (D4) drops to 0 required approvals.** GitHub's rule cannot be met on the
owner's own pull request, which is why each of those needed a bypass, and it does not say whose approval
counts. *(Corrected 2026-12-26: this text said the rule counts an app's approval. In the live check it did
not count the Reviewer app's, which has no write access to the code. The Builder app, which has it, was not
tried.)* Dismissing old approvals on a push stays on: in the live check it was what cancelled the owner's
review, before our own comparison with the head commit had to. The new status replaces it. The rule "comments only, never an approval" for the Reviewer app
stays, as a second layer.

### D10. Agent pull requests merge themselves after the approval

When a CR reaches `awaiting-merge`, a scripted job with the Builder App token asks the owner for a review
and switches on GitHub's auto-merge (rebase). GitHub merges once every required check is green. An early
approval is safe: auto-merge is only on after the Inspector's *approve* and, if needed, the bench. A
rework push switches it off again.

- **Not the `GITHUB_TOKEN`:** a merge made with it starts no workflow, so the CR would never be `done`.
- **"Branch must be up to date" is switched off.** With it on, every merge to `main` in between would
  force a new commit and cost the owner a second approval. Instead, host CI runs on `main` after every
  merge, and no new CR starts while it is red.

### D11. Protected paths are shown, not blocked

- The `protected-paths` check lists the touched paths in one comment, updated on every push. It fails
  only when it cannot make the list.
- The Builder no longer stops for a protected path. The change is reviewed like any other and stands at
  the top of what the owner approves.
- **One hard stop stays:** `.github/workflows/`. The Builder app has no Workflows permission, so GitHub
  refuses the push. Those changes are made by the owner with Claude Code.
- `protected-change-approved` is removed.
- ADR-0027's REQ-SEC-003 changes with it: from "fails until the label is added" to "is listed on the
  pull request, and cannot merge without the owner's approval of that commit".

### D12. The ADR pull request carries the CR list; the owner's merge is `ready`

- The list is `docs/crs/ADR-NNNN.toml`: per CR a title, what and why, requirement IDs, acceptance criteria
  and test level, in build order. CI checks it against the same rules as the issue form.
- The Challenger gets the list together with the ADR, because both are in the pull request.
- When the owner merges it and the ADR's status is *accepted*, the Dispatcher creates one issue per CR,
  with its level and `ready`.
- **This replaces D5 for these CRs.** The owner's approval is the merged file, not a label. The picker
  takes a CR only when its issue text still equals what the file on `main` gives, and the merge was made by
  the owner. An edited issue is refused.
- **A refused CR stops the queue** and goes to `waiting-for-me`, with a comment that says why. It is not
  skipped, because the CRs after it in the list may build on it.
- **The list carries the SHA-256 of the hidden exam** (`exam_sha256`, or `none:` and a reason). The merge
  starts the Builder, so CI refuses a list whose exam does not exist yet.
- **Running it again is safe.** Each CR has a key in the list; an existing issue is kept, updated while it
  waits, or named in the comment when the Builder has already started it.
- *Alternatives not taken:* two merges, first the ADR and then the list: a second look at the CRs, but one
  more click and one more round. And a label per CR: easier to hold one back, but a click for each.
- The Planner is no longer started. Small fixes and docs are done by the owner with Claude Code, without
  a CR.

### D13. No waiting

- `ready` starts the Builder at once if no CR is running and `main` is green. *Running* is every state from `building` to
  `awaiting-merge`, and `waiting-for-me`: the next CR often builds on the stuck one.
- A merged CR starts the next one, once host CI on `main` is green.
- The "ready to merge" time of a CR from a list starts when the Builder first takes it: the whole list gets
  `ready` at once, and the queue is not the CR's time (`cr_numbers.py`).
- The pick runs in one queue, so two events cannot take the same CR. The nightly tick stays as a safety
  net.

### New routing table

**Bold** = new or changed. Rows keep their numbers; 14 to 17 and 19 (Planner) are gone.

| # | Event | Condition | Labels | Starts |
|---|---|---|---|---|
| **1** | nightly tick, button, **or any row that says "next CR"** | no CR running, `main` green, a valid `ready` CR (D12) | `ready` → `building` | Builder (build) |
| 2 | same | otherwise | none | nothing |
| 3 | host CI on `cr/<n>`: success | `building` or `rework` | → `review` | Inspector |
| 3b | same, success | `review` (a CI re-run) | none | Inspector again |
| 4 | same, failure | `building` or `rework` | → `rework`, round +1 | Builder (rework) |
| **5** | Inspector: approve | `level:host` | → `awaiting-merge` | **review request to me + auto-merge on** |
| 6 | Inspector: approve | `level:on-target` or `level:both` | → `needs-bench` | nothing |
| 7 | Inspector: changes | none | → `rework`, round +1 | Builder (rework) |
| **8** | bench: pass | `needs-bench` | → `awaiting-merge` | **review request to me + auto-merge on** |
| 9 | bench: fail | `needs-bench` | → `rework`, round +1 | Builder (rework) |
| **10** | Builder: blocked or failed (**no longer: protected path**) | none | → `waiting-for-me` | nothing |
| 10b | Inspector run failed | `review` | → `waiting-for-me` | nothing |
| 11 | I add `rework` to a `waiting-for-me` CR | my answer is on the CR | → `rework`, round +1 | Builder, one more round |
| **12** | I add `ready` by hand | added by me | as I set it | **next CR** |
| **13** | `cr/<n>` is merged | none | → `done`, round cleared | nothing yet; row 23 follows |
| 18 | I add `challenge` | added by me | label removed | Challenger, again |
| 20 | Challenger: done or failed | none | none | nothing |
| 21 | I open a PR that changes an ADR or design note | mine, not a draft, not a fork | none | Challenger |
| **22** | a PR with `docs/crs/ADR-NNNN.toml` is merged | merged by me, ADR *accepted* | new issues: `cr`, level, `ready` | **next CR** |
| **23** | host CI on `main`: success | none | none | **next CR** |
| **24** | host CI on `main`: failure | none | none | nothing; commented on the merged PR |

Outside the Dispatcher: **my approving review** turns `owner-approval` green (D9), and GitHub merges
(D10).

**Clicks left:** Approve, Merge, and two exceptions: plugging in the bench (row 6), and answering a CR
that is `waiting-for-me` (row 11).

### What this costs, and what stays open

- **Claude Code on the owner's PC uses the owner's login.** GitHub cannot tell its approval from the
  owner's. The only control is a rule: Claude Code never approves or merges a pull request, and never adds
  a gate label, unless the owner asks for that one in chat. It goes into `CLAUDE.md` with PR 2.
- **The same login is within reach of a bench run of unmerged code** (ADR-0027 AP-01). An approval now
  merges by itself, so a stolen login does more harm. CR-T1 (a separate bench user) must be built before
  the first on-target CR runs. Step 1a's scored part is host-only.
- **A leaked Builder App token could merge an open pull request of the owner's** that is already green.
  It could do so before too, by approving first. It cannot add its own code: its push makes D9 pending.
  Row 22 creates CRs only after a merge by the owner, and any other merge is commented.
- **One gate less at the breakdown:** the owner approves the design and the list in one merge.

### Verified live, 2026-12-26

V1, V2 and V3 passed on test pull requests #84 and #85, and the settings were applied after them. #85 then
merged by itself 25 seconds after the owner's approval, and its merge started host CI and the Dispatcher
(V6). **Still open:** V4, V5, and the Builder app switching on auto-merge (`approval.yml`), which needs the
first real CR; on #85 it was switched on by hand.

### The checks


| # | Check | Expected |
|---|---|---|
| V1 | the Reviewer app approves a test pull request opened by the Builder app | `owner-approval` stays pending; not mergeable |
| V2 | the owner approves the same pull request | the status turns green, and GitHub merges it |
| V3 | a push after the approval | pending again |
| V4 | the Builder app pushes to a branch of the owner's | pending |
| V5 | the owner's own docs pull request | green, one click on Merge, no bypass |
| V6 | the merge of V2 | starts the Dispatcher |

V1 and V3 are in `security-check.yml` (job `app-approval-refused`); V4 is a unit test, and is tried live
once. The status is made required, and the other settings of D9 and D10 are applied, only after V1 to V3
have passed (`pipeline_setup.py --apply`). Until then the old one-approval rule still holds.

### Alternatives

- **Keep GitHub's one-approval rule and add CODEOWNERS.** No code of ours, and only the owner's approval
  would count. Rejected: the owner cannot approve their own pull request, so each of those would still need
  a bypass.
- **A normal check instead of a status.** Rejected in D9.
- **The Dispatcher merges by script.** Rejected: GitHub's auto-merge already waits for every required
  check, with no token that can merge at will.
- **CRs as a table in the ADR.** Nice to read. Rejected: a script would have to parse prose.

## 3. Secrets on the runners, and what a leak allows

| Secret | Present in | A leak allows |
|---|---|---|
| `CLAUDE_CODE_OAUTH_TOKEN` | `build` (the agent) | model use on the owner's subscription, until revoked |
| Builder App token | `publish` only, ≤ 1 h | push branches, open PRs, edit issues and labels; no tags, no workflows, no merge to `main` |
| Reviewer App token | reviewer jobs only, ≤ 1 h | comments and labels |
| App private keys | the token-minting step only | minting new tokens: the crown jewel |
| `RELEASE_DEPLOY_KEY` | the `release` environment only, after the owner approves the run | pushing any tag or branch the rulesets allow a deploy key: every tag, but not `main` |
| `GITHUB_TOKEN` | every job | at most `issues: write` and `pull-requests: write`, in the Dispatcher's own jobs (`route`, `report-failure`; revised 2026-12-26, F-023); read-only in every agent job. It cannot approve a pull request: the repository setting "Allow GitHub Actions to create and approve pull requests" is off |

What remains open: a release on an **existing** tag cannot be blocked by permissions
(Contents write allows it). The release check (step 9) flags any release not made by
`release.yml`.

What remains open inside the egress allowlist (D7): the allowed hosts (`github.com`,
`api.github.com`, `pypi.org`, and the others in `.github/pipeline/egress.json`) accept requests
with **any** credentials. An agent steered by injected text could send data there with an
attacker's own token (a gist, an issue in another repository, a package upload), and the
allowlist would let it through. The allowlist only narrows the channel. The real control is
the input: the agents act only on text the owner wrote or approved, pinned at the owner's
`ready` (D5 and `cr_queue.py`: no edit by anyone else after it).

## 4. Alternatives

- **Claude Code cloud scheduled tasks.** Better sandbox: a network allowlist, and credentials
  kept outside the VM. Rejected for now: a session acts as the owner, so "only the owner
  merges", "only the owner's comments" and "only the owner's labels" cannot be enforced.
  Revisit if cloud sessions get an identity of their own.
- **The official Claude GitHub App.** Its permission set includes Workflows write and
  Administration read, and GitHub grants the whole set. Rejected for agents; custom apps keep
  only what each role needs.
- **One app for every agent.** Simpler, but a read-only role would hold push rights.

## 5. Consequences

- (+) The design note's "impossible, not only forbidden" holds for merges, tags, workflow
  changes and labels.
- (−) The owner approves each agent pull request (one click) before merging.
- (−) Setup the owner must do, since it creates identities and secrets: create the two apps,
  set `BUILDER_APP_ID`, `REVIEWER_APP_ID` and `REVIEWER_APP_SLUG` (variables),
  `BUILDER_APP_PRIVATE_KEY`, `REVIEWER_APP_PRIVATE_KEY` and `CLAUDE_CODE_OAUTH_TOKEN`
  (secrets); create one deploy key with write access and store its private half as the
  `release` environment secret `RELEASE_DEPLOY_KEY`. Rotation and revocation of each, and the
  incident steps: `docs/security/agent-pipeline-runbook.md`.
- (−) GitHub disables scheduled workflows after 60 days without repository activity. The
  missing nightly line on #42 is the signal; the runbook (section 3) has the check and the fix.
- (−) The agents share the owner's subscription limit with the owner's own sessions. A hit
  limit fails the agent job and routes it to `waiting-for-me`; runbook section 4.
- How each "impossible" claim is observed (merge, tag, workflow change, label, egress, fork):
  runbook section 5.

## 6. Not verified yet

- ~~The first `builder.yml` run~~: verified on #43 (2026-11-13) and #50 (2026-11-14, under
  egress `block`): `claude-code-action` with a read-only `github_token`, and the bundle
  hand-over between jobs.
- ~~The negative tests of runbook section 5~~: passed 2026-11-14, 8 of 8
  (`security-check.yml`, run 43572295509, `docs/bench/2026-11-14/security-check.md`): the
  Builder app is refused `main`, a tag and a workflow change; egress `block` refuses an
  unlisted host; the release deploy key creates and deletes a tag and is refused `main`.
- `Owner_approval` was applied and read back on 2026-11-13 (admin role `5`, PR-only bypass).
  `Tags_owner_only` (create, update, delete of every tag; bypass: DeployKey and admin) was read
  back active on 2026-11-14, and the deploy-key tag push ran once in the same check.
- Still open: a pull request from a fork (D8), which needs a second GitHub account (future).
- The owner accepts this ADR after the negative tests and one deploy-key tag push have run
  (owner's review of #52, 2026-11-14). Both have now run.
