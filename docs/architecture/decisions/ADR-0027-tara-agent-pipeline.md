# ADR-0027: TARA of the agent pipeline and its path to the ECUs

**Status:** accepted · 2026-12-13 (proposed 2026-12-07, draft 2026-11-24) · build step 12 of [the agent pipeline](../../design/agent-pipeline.md)
(section 13, "threat model, written by me")

**Summary.** A threat analysis and risk assessment (TARA) in the shape of ISO/SAE 21434
clause 15, with STRIDE as the threat-identification step. The item is the **agent pipeline**:
the repository, its workflows and agents, and the release. Both nodes, CAN and the boot chain
are in scope only as **where a compromised build does its damage**. The headline question:
*can text or code that the owner did not write reach a running ECU?* Abbreviations: section 11.

**How this draft is split (owner, revised 2026-11-24).** Claude Code fills in everything,
ratings included, and the **owner reviews and changes** any rating. A rating the owner has not
reviewed yet is *proposed*. Rating scales are in section 9.

| Step (ISO 21434 clause 15) | Section | Filled by | State |
|---|---|---|---|
| Item definition and operational environment | 1–2 | Claude Code | filled |
| Asset identification | 3 | Claude Code | filled |
| Damage scenarios + impact rating | 4 | Claude Code · owner reviews | filled, ratings reviewed by the owner (2026-12-03) |
| Threat scenarios (STRIDE) | 5 | Claude Code · owner reviews | filled, reviewed by the owner (2026-12-13) |
| Attack paths + feasibility → risk value | 6 | Claude Code · owner reviews | filled, ratings reviewed by the owner (2026-12-03) |
| Risk treatment | 7 | Claude Code · owner reviews | filled, reviewed by the owner (2026-12-03) |
| Cybersecurity goals + residual risk | 8 | Claude Code · owner reviews | filled, reviewed by the owner (2026-12-07) |

---

## 1. Item definition

**The item:** the agent pipeline of `traveo-body-domain` and the path its output takes to the
two ECUs on the bench.

```mermaid
flowchart LR
    subgraph GH["GitHub (cloud)"]
        direction TB
        ISS["Issues, labels, comments<br/>(owner's CRs, untrusted text)"]
        DSP["Dispatcher<br/>dispatcher.yml"]
        AG["Agent jobs<br/>Challenger · Planner · Builder · Inspector"]
        PUB["Scripted publish jobs<br/>Builder / Reviewer App tokens"]
        MAIN["main<br/>(rulesets)"]
        REL["release.yml<br/>tag + GitHub Release"]
        ISS --> DSP --> AG --> PUB --> MAIN --> REL
    end
    subgraph PC["Owner's PC (Windows)"]
        direction TB
        BLD["ModusToolbox build<br/>(manual)"]
        SIG["sign_image.py<br/>private key: build host"]
        FL["Flash: KitProg3 / OpenOCD<br/>or UDS flash tool"]
        BR["bench_run.py<br/>bench token"]
        BLD --> SIG --> FL
    end
    subgraph BENCH["Bench"]
        direction TB
        NA["Node A gateway<br/>ROM → M0+ → FBL verifies app"]
        NB["Node B actuator<br/>no app secure boot (M5)"]
        NA <-- "CAN FD + SecOC" --> NB
    end
    MAIN -- "git pull" --> BLD
    FL --> NA
    FL --> NB
    BR -- "commit status" --> GH
```

*Figure 1 — The item and its boundary. GitHub and the owner's PC are the item. The bench is
drawn because that is where damage lands; its own security functions are outside the item
(see "Boundary" below). Arrows are the data flows that the threats in section 5 follow.*

**Functions in scope**

| # | Function | Where | Defined in |
|---|---|---|---|
| F1 | Route triggers (labels, comments, schedule) to agents, only on the owner's actions | `dispatcher.yml`, `host_tools/dispatcher.py` | design note §3, ADR-0026 D5 |
| F2 | Turn the owner's design into CRs, CRs into code, and review it | agent jobs | design note §2 |
| F3 | Publish agent output as branches, PRs and comments, without a write token in the agent's job | `publish`/`post` jobs | ADR-0026 D3 |
| F4 | Gate a change: CI checks, protected paths, the owner's approval and merge | rulesets, `ci.yml`, `protected-paths.yml` | ADR-0026 D4 |
| F5 | Release: release check, tag with the deploy key, GitHub Release | `release.yml` | design note §11 |
| F6 | Build, sign and flash the firmware | owner's PC, by hand | ADR-0019 D5, `docs/hardware/kits.md` |
| F7 | Bench run: flash a commit, capture, judge, post the result | `bench_run.py`, owner's PC | design note §13 |

**Boundary: what is outside, and why**

| Out of scope | Why | Treated as |
|---|---|---|
| GitHub (including its hosted runners) and Anthropic as platforms | not under the owner's control | **trusted** (owner, 2026-11-24): assumption A-7. Third-party actions and npm/PyPI packages are not: threat TS-05 |
| The ECUs' own security functions: secure boot (ADR-0016) and SecOC (ADR-0021) | they are not part of the pipeline, and their own weaknesses belong to a later TARA of the ECUs | **the place where damage lands**, and a control whose source and keys pass through the pipeline (AS-01, AS-02). Not analysed for their own weaknesses |
| The model's own behaviour | not under the owner's control | **untrusted**: an agent may do anything its sandbox allows |
| Physical attacks on the boards, CAN bus intrusion from outside the bench | that belongs to the later TARA of the ECUs | out; listed in section 8 |
| A vehicle | this is a portfolio bench | see assumption A-3 |

## 2. Operational environment and assumptions

| # | Assumption | Effect if false |
|---|---|---|
| A-1 | One human (the owner) merges, tags, sets `ready`, and builds and flashes firmware | every "only the owner" control in ADR-0026 is void |
| A-2 | The repository is **public**: anyone can read it, open issues and comment, and fork it | — (this is the attacker's main entry) |
| A-3 | Damage is rated **as if this firmware ran in a vehicle**, not as a bench: otherwise every safety impact is "negligible" and the TARA teaches nothing. (Owner, 2026-11-24.) | the safety column of section 4 drops to negligible |
| A-4 | The keys in the repo are development keys: the ECDSA public key and the SecOC shared secret are compiled into each M0+ image from `crypto_keystore.c` / `crypto_pubkey_dev.h` (ADR-0019 D2, ADR-0021 D6) | a real deployment needs per-ECU keys, out of the repo |
| A-5 | The firmware signing private key lives only on the build host, the owner's PC (ADR-0019 D1; `sign_image.py --key`), outside the repository. This ADR does not record where | — |
| A-6 | Firmware is never built in CI. Only host tests run in the cloud; ModusToolbox builds and flashing are manual (CLAUDE.md) | the path in Figure 1 gains a cloud build step |
| A-7 | GitHub, including the isolation of its hosted runners, and Anthropic are trusted (owner, 2026-11-24). A job runs in a fresh VM that is gone afterwards and has no route to the owner's PC | the cloud agents could reach each other's secrets or the network; not analysed here |

**The point this TARA exists to make.** Secure boot (ADR-0016) checks that an image was **signed by
the owner's key**. It does not check that the source was **written or understood by the
owner**. A malicious change that the owner merges, builds and signs passes every check on the
ECU. So for this item the boards' last line of defence is the owner's review at the merge
gate, and the pipeline's controls exist to keep that review meaningful.

## 3. Assets

Security properties: **C** confidentiality, **I** integrity, **A** availability, **Au**
authenticity (who it came from).

| ID | Asset | Where it lives | Properties | Why it matters |
|---|---|---|---|---|
| AS-01 | Source on `main` (firmware C, host tools, tests) | GitHub | I | it becomes the firmware the owner builds and signs (§2 point) |
| AS-02 | Protected paths: workflows, `.claude/`, `.github/pipeline/`, requirements, ADRs, key files | GitHub, `.github/pipeline/protected-paths.txt` | I | they define what the agents and checks are allowed to do. The key files (`crypto_keystore.c`, `crypto_pubkey_dev.h`) also decide whose signature and whose MAC the ECUs will trust (A-4) |
| AS-03 | The owner's routing signals: `ready`, the approving review (`owner-approval`), CR text pinned at `ready` | issues, labels and reviews | I, Au | the agents act only on these (ADR-0026 D5) |
| AS-04 | Release tags and GitHub Releases | GitHub, `Tags_owner_only` | I, Au | a tag says "this commit is the milestone" |
| AS-05 | Evidence the DoD trusts: `docs/bench/`, traceability report, review records | GitHub | I | a release is judged on it (plan.md rule 11) |
| AS-06 | `CLAUDE_CODE_OAUTH_TOKEN` | repo secret → each agent job | C, A | model use on the owner's subscription |
| AS-07 | Builder and Reviewer App private keys | repo secrets → token-minting steps | C | mint new App tokens: the crown jewel (ADR-0026 §3) |
| AS-08 | `RELEASE_DEPLOY_KEY` | `release` environment | C | push any tag |
| AS-09 | Bench token (`traveo-bench`) | owner's PC | C | post commit statuses |
| AS-10 | Firmware signing private key (ECDSA P-256) | owner's PC (A-5) | C | sign any image Node A will boot |
| AS-11 | The owner's PC, accounts and personal files (`gh` login, SSH key, browser, saved passwords) | owner's PC | C, I | holds AS-09, AS-10, and the owner's merge rights |
| AS-12 | Cloners' machines | anyone who runs the repo's hooks, scripts, `.claude/` settings | I | design note §13, "who is protected" |
| AS-13 | Pipeline availability: the schedule, the subscription quota | GitHub, Claude plan | A | CR throughput; incident response (runbook §3–4) |

**Not assets here:**
- The model's prompts and agent definitions are part of AS-02. The egress allowlist is a
  control, not an asset (it appears in section 7).
- **What lives on the ECUs** (owner, 2026-11-24): the boards' life-cycle state, eFuse and
  SFlash; the actuation commands on CAN and their freshness state; the keys once they are in
  M0+ flash. They belong to a later **TARA of the ECUs**. Here they appear only as the
  *consequence* in a damage scenario (section 4), for example "an image the owner signed bricks
  a board" or "Node B actuates on a forged command".
- The signing key (AS-10) stays in: it lives on the build host, and signing is step F6 of
  this item, not an ECU function.

---

## 4. Damage scenarios

The harm, not the attack (that is section 5). Ratings proposed by Claude Code and
accepted by the owner on 2026-12-03. sev = severe, maj = major, mod = moderate, neg = negligible (section 9).

**The owner's main concerns are DS-01 and DS-02** (2026-11-24): the agents acting on text
the owner did not write, and someone else holding the owner's own rights.

| ID | Damage | Asset | S | F | O | P | Max | Why |
|---|---|---|---|---|---|---|---|---|
| DS-01 | Agents do work the owner never asked for | AS-03 | neg | mod | maj | neg | **maj** | inside the sandbox: review time and quota wasted, trust in the agents lost. If the work runs on the owner's PC: DS-02 (TS-01). If merged into firmware: DS-03 |
| DS-02 | The owner's PC or accounts are taken over | AS-11 | neg | maj | sev | maj | **sev** | the owner loses control of the whole project; personal data exposed. Signing from the PC: DS-04 |
| DS-03 | Bad firmware reaches the vehicle: body functions act on their own, fail when needed, or an ECU is bricked | AS-01, 02 | sev | sev | sev | neg | **sev** | doors locked after a crash, lights off at night (S3); a fleet recall |
| DS-04 | The ECUs trust a key that isn't ours: an attacker's key in the source, or our signing key leaked | AS-02, 10 | sev | sev | maj | neg | **sev** | the attacker can boot images or forge commands on every ECU; key rotation means a recall |
| DS-05 | A release tag on a commit that failed the DoD | AS-04, 08 | maj | maj | mod | neg | **maj** | unverified firmware treated as released; a defect is likely, not certain |
| DS-06 | A release judged on forged evidence | AS-05, 09 | maj | maj | mod | neg | **maj** | as DS-05, and harder to notice |
| DS-07 | The pipeline's rules are weakened | AS-02 | neg | neg | maj | neg | **maj** | no harm by itself; every later check is weaker |
| DS-08 | Someone else acts as the Builder or Reviewer app | AS-07 | neg | mod | maj | neg | **maj** | fake PRs, comments and labels until the key is rotated |
| DS-09 | A cloner's machine or board is harmed | AS-12 | neg | mod | mod | maj | **maj** | a bricked kit; data on their machine |
| DS-10 | The Claude subscription is misused or used up | AS-06 | neg | mod | neg | neg | **mod** | cost; the agents stopping is acceptable (as DS-11) |
| DS-11 | The pipeline stops | AS-13 | neg | neg | neg | neg | **neg** | the owner can work by hand; a stop is acceptable (owner, 2026-11-24) |

Not listed: SecOC key disclosure. The keys are development keys in a public repo (A-4).

## 5. Threat scenarios (STRIDE)

Six ways in. Proposed by Claude Code, accepted by the owner on 2026-12-13. STRIDE letters: section 11.

| ID | Way in | Threat | STRIDE | Leads to |
|---|---|---|---|---|
| TS-01 | **Your PC** | agent code or an injected local Claude Code session runs as you, and steals `password.txt`, the `gh` token or the signing key. Phishing gets the same | E, I | DS-02, DS-04 |
| TS-02 | **Your review** | a harmful change gets merged: a backdoor, a swapped key, an eFuse write, forged bench evidence | T | DS-03, DS-04, DS-06 |
| TS-03 | **The agents' input** | text you did not write steers an agent: a stranger's issue, a forged `ready` label | S, T | DS-01, DS-10 |
| TS-04 | **The pipeline's rules** | workflows, `.claude/`, App keys or releases are changed or misused | T, S, R | DS-05, DS-07, DS-08 |
| TS-05 | **Upstream** | a third-party action or package is replaced | T | DS-03, DS-07 |
| TS-06 | **Cloners** | a harmful hook or `.claude/` setting runs on someone else's machine | T | DS-09 |

## 6. Attack paths, feasibility and risk

Rated with today's controls. Proposed by Claude Code, accepted by the owner on 2026-12-03.

| ID | Attack path | Feasibility | Impact | Risk | Why |
|---|---|---|---|---|---|
| AP-01 | steer an agent → payload in a test → you run `make test` | medium | sev | **4** | no sandbox on Windows |
| AP-02 | backdoor in a normal PR → you approve | medium | sev | **4** | one reviewer, many PRs; `docs/bench/` is not a protected path |
| AP-03 | a stranger's comment → an agent follows it | low | maj | 2 | agents read only your text, pinned at `ready` |
| AP-04 | a PR changes a workflow → merged | very low | maj | 1 | the Builder app cannot touch workflows |
| AP-05 | an upstream action is replaced → next run uses it | low | sev | 3 | most actions pinned; `ci.yml` and `release.yml` are not |
| AP-06 | a harmful hook merged → a cloner runs it | low | maj | 2 | `.claude/` is protected; hooks are never auto-installed |

**In one line:** the two big risks are **your PC** and **your review**, not the cloud.

## 7. Risk treatment

Proposed by Claude Code and reviewed by the owner on 2026-12-03. "Target" is the risk value once the
new control is in place (same matrix, section 9). New controls are named `CR-T1`… until each
becomes an issue. Nothing is *shared*: there is no insurer or supplier to share it with, and
the platforms are already trusted (A-7).

| Risk | Treatment | Existing controls | New control (→ CR) | Target |
|---|---|---|---|---|
| **AP-01** (4) | **reduce** | agents run only on cloud runners (ADR-0026 D1); Builder tool allowlist (D6, stops casual misuse only); agents act only on text you pinned at `ready` (D5) | **CR-T1** run `bench_run.py` under a separate non-admin Windows user with its own token, as design note §13 step 2 planned (today it reads the token from *your* profile). **CR-T2** run host tests of an unmerged agent branch only in CI or in WSL2 with the Claude Code sandbox, never in your Windows session. **Owner actions (W49):** move `password.txt` into a password manager; put a passphrase on the signing key (AS-10) | 3 (feasibility → low) before merge; after merge, see below |
| **AP-02** (4) | **reduce** | the required status `owner-approval` (only the owner's review of the last commit; ADR-0026 D9); the other required checks; protected paths, listed for the owner, cover key files, workflows, `.claude/`, linker scripts; Inspector reviews each PR | **CR-T3** add `docs/bench/` to protected paths, so evidence changes need your label. **CR-T4** a CI check that **warns** on dangerous calls in a diff (eFuse and SFlash writes, key-store functions, `crypto_pubkey_dev.h` includes): a warning, not a gate (owner) | 3 (feasibility → low) |
| AP-03 (2) | retain | D5 label check and `ready` pinning in `cr_queue.py`; Reviewer app comments only; egress `block` (D7) | — | 2 |
| AP-04 (1) | retain | Builder app has no Workflows permission (D2); protected-paths check; `security-check.yml` negative tests, 8 of 8 on 2026-11-14 | — | 1 |
| AP-05 (3) | **reduce** | harden-runner and `claude-code-action` pinned to a commit; egress `block` | **CR-T5** pin `actions/checkout` and `actions/setup-python` in `ci.yml` and `release.yml` to a commit, with Dependabot proposing updates | 2 (feasibility → very low) |
| AP-06 (2) | retain | `.claude/` changes are listed and need your approval; hooks are never auto-installed | — | 2 |

**Why AP-01 and AP-02 stay at 3, not lower.** The impact stays *severe* and one human stays the
last gate. CR-T1…T4 make an attack harder, not impossible. The rest goes into section 8 as
accepted residual risk.

**AP-01 after merge depends on AP-02** (owner, 2026-12-03). CR-T1 protects the bench and CR-T2
covers unmerged branches. Once a change is on `main`, you build it and run `make test` in your
own session (the Stop hook does too), so the only control left is your review at merge.

**Decided against (owner, 2026-12-03):** a size cap per Builder PR. It would push the Planner
into splitting CRs for little gain; review fatigue is accepted in section 8 instead. CR-T4 warns
rather than gates, so it stays cheap and doesn't add a second label.

**Options considered for AP-01**

| Option | For | Against |
|---|---|---|
| Separate Windows user for the bench (**CR-T1**, chosen) | keeps the probe and the Vector CAN driver on Windows | a second login to maintain; the key must be copied to that user |
| Everything in WSL2 with the Claude Code sandbox | a real OS sandbox | the Vector CAN interface needs its Windows driver (design note §13) |
| Never run agent code locally | simplest | does not work: after merge, `main` *is* agent code, and you build it |

**Options considered for AP-02**

| Option | For | Against |
|---|---|---|
| Diff checks + protected paths (**CR-T3, T4**, chosen) | cheap; T3 adds to the list you approve (a label gate until 2026-12-26), T4 only warns | a pattern list misses what it does not name; a warning can be clicked past |
| A second human reviewer | the textbook fix | there is no second human on this project |
| A second model review before yours | already half there (Inspector) | the same model family can share a blind spot; it adds trust, not a gate |

## 8. Cybersecurity goals and residual risk

Proposed by Claude Code and approved by the owner on 2026-12-07. Each risk that section 7
**reduces** gets a goal. Each risk it **retains** gets a claim: why the risk is acceptable, and
what must stay true for that.

**Goals**

| Goal | What must hold | From | Protects against |
|---|---|---|---|
| **CG-01** | Code the owner has not merged never runs where it can reach the owner's accounts or personal files. The signing key is left out: accepted risk, see below | AP-01 | DS-02 |
| **CG-02** | No change to the keys, the bench evidence or the chips' irreversible settings is merged without being pointed out to the owner first | AP-02 | DS-03, DS-04, DS-06 |
| **CG-03** | Third-party action code changes only through a commit the owner merged | AP-05 | DS-03, DS-07 |

**Requirements**

| ID | Requirement | Goal | Control | Observed by | Today |
|---|---|---|---|---|---|
| REQ-SEC-001 | The bench run shall run as a separate non-admin Windows user that cannot read the owner's profile | CG-01 | CR-T1 | structural — negative test as the bench user: reading the owner's `gh` login and SSH key is refused; reading its own token works (control) | not built |
| REQ-SEC-002 | Host tests of an unmerged agent branch shall run only in CI or in the WSL2 sandbox | CG-01 | CR-T2 | n/a — a rule the owner follows; nothing enforces it | rule only |
| REQ-SEC-003 | *(revised 2026-12-26)* A pull request that changes a key file or `docs/bench/` shall list that file in a comment, and an agent's shall not merge without the owner's approving review of its last commit | CG-02 | CR-T3 | structural — `test_protected_paths`, `test_owner_approval`, and the live check in `security-check.yml` | key files yes, `docs/bench/` no |
| REQ-SEC-004 | CI shall warn on a pull request whose diff adds a listed dangerous call (eFuse or SFlash write, key-store function, `crypto_pubkey_dev.h` include) | CG-02 | CR-T4 | structural — a host test with one bad diff per listed call and one clean diff (control) | not built |
| REQ-SEC-005 | Every third-party action in every workflow shall be pinned to a full commit hash | CG-03 | CR-T5 | structural — a host test that reads every `uses:` line in `.github/workflows/` | all except `ci.yml` and `release.yml` |

None of these is target behaviour, so no `LOG_EVT_*` can show it. Each row moves to
`docs/requirements/security.md` **with the CR that builds it**, not when this ADR is accepted
(owner, 2026-12-13): an unbuilt row there would show up as a gap in the traceability report.
Until then this table is the list of record.

**Claims for the retained risks**

| Claim | Risk | Acceptable because | Must stay true, checked by |
|---|---|---|---|
| **CC-01** | AP-03 (2) | an agent acts only on text the owner pinned at `ready` | `test_cr_queue` (an app's `ready`, or an app's edit after `ready`, is skipped) |
| **CC-02** | AP-04 (1) | the Builder app cannot push to `main`, tag, or change a workflow | `security-check.yml`, run by hand; last run 2026-11-14, 8 of 8 (`docs/bench/2026-11-14/security-check.md`) |
| **CC-03** | AP-06 (2) | `.claude/` changes are listed and need the owner's approval, and hooks are never installed automatically | `test_protected_paths`, `test_owner_approval`; nothing checks the hooks |

**Two gaps in section 7, found while writing the goals** (2026-12-07)

1. **CR-T1 does not protect the signing key: risk accepted (owner, 2026-12-07).** `bench_run.py`
   checks out the pull request's commit, copies `ec_p256_dev_private.pem` into that clone, then runs
   the clone's own build scripts. So unmerged agent code runs next to the key, whichever Windows
   user runs it.
   - *Why it is acceptable here:* it is a development key (A-4) and signs only bench images.
   - *What it means for the rating:* AP-01's target of 3 does not cover this path. Nothing lowers
     it, so for the signing key (DS-04) it stays at **4**, rated as if in a vehicle (A-3).
   - *Decide again if* the key ever signs an image for anything other than this bench.
   - *Options not taken:* a bench-only key pair for CR runs (Node A would trust the bench key until
     the owner's FBL is flashed again); signing outside the clone with the script from `main` (the
     owner's key would still sign unmerged code).
2. **A passphrase on the signing key breaks signing today.** `sign_image.py` loads the key with
   `password=None`, so an encrypted key raises an error, and `zz_build_gateway_app.sh` fails with it.
   The tool needs a passphrase prompt before the owner action in section 7 (AP-01) can be done. The
   passphrase protects the stored file only, not a bench run, where it would be typed into the
   pull request's own scripts.

**Residual risks accepted** (seeded from section 1 and ADR-0026 §3):

- Compromise of GitHub, Anthropic or StepSecurity themselves.
- Data sent out through an allowlisted host with an attacker's own credentials (ADR-0026 §3).
- A release on an existing tag (Contents write allows it; the release check flags it).
- Fork pull requests: the D8 check is unit-tested but not yet run live.
- Physical and bus attacks on the bench, and the ECUs' own assets: the later TARA of the ECUs.
- AP-01 and AP-02 at risk 3: a harmful change the owner approves still runs on the owner's PC
  and still gets signed. One human reviewer is the last gate (section 7).
- Review fatigue: no size cap per PR (owner, 2026-12-03).
- Dangerous calls in a diff only warn (CR-T4); a call the pattern list does not name passes
  without a warning.
- REQ-SEC-002 is a habit, not a control: one `make test` on an unmerged branch in the owner's
  Windows session breaks CG-01.
- **The signing key during a bench run of an unmerged CR, risk 4** (owner, 2026-12-07): the CR's
  build scripts can read it. Reasons above.
- Until REQ-SEC-001 is built, such a run can also reach the owner's profile.
- TS-04 also names misused App keys and releases, but AP-04 rates only a workflow change. The other
  two have no risk value of their own.
- **An approval now merges by itself** (ADR-0026 D10, 2026-12-26). The owner's login on the PC, which an
  unmerged CR's bench run can reach (AP-01) and which Claude Code uses, is therefore worth more to an
  attacker. REQ-SEC-001 must be built before the first on-target CR runs.
- **No independent review of this TARA** (owner, 2026-12-13). The planned Claude Chat review was
  dropped to close the analysis on time. Every rating is Claude Code's proposal, reviewed by the
  owner alone: one analyst and one reviewer, both close to the design.

## 9. Rating scales

**Impact (ISO 21434 Annex F):** severe · major · moderate · negligible, per category S, F, O, P.

| Rating | S (ISO 26262) | F | O | P |
|---|---|---|---|---|
| severe | S3, life-threatening | can't recover | nothing works | sensitive, serious harm |
| major | S2, severe injuries | big loss, recoverable | key function lost | sensitive or linkable data |
| moderate | S1, light injuries | inconvenient | function degraded | limited harm |
| negligible | S0, none | trivial | no effect | trivial |

Max = the highest of the four. Not applicable = negligible.

**Attack feasibility (attack-potential approach, Annex G):** high · medium · low · very low.

**Risk value (1–5):**

| Impact ↓ / Feasibility → | very low | low | medium | high |
|---|---|---|---|---|
| severe | 2 | 3 | 4 | 5 |
| major | 1 | 2 | 3 | 4 |
| moderate | 1 | 2 | 2 | 3 |
| negligible | 1 | 1 | 1 | 1 |

*The matrix is the common example from 21434 Annex H; the owner may choose another and say
why.*

## 10. Alternatives

- **A STRIDE-only threat model** (design note §13 named `docs/security/threat-model.md`).
  Lighter, but gives no impact or risk value, so no ranked treatment. Rejected on 2026-11-14:
  automotive employers expect 21434 vocabulary.
- **One TARA of the pipeline and the full body network together.** Rejected for W48: two items
  in one analysis do not fit a week. The TARA of the ECUs is a later milestone; this one already
  reaches the ECUs through Figure 1.
- **The owner rates every cell from scratch.** Chosen first, then changed on 2026-11-24: too
  many cells for one week. Now Claude Code proposes and the owner reviews, so the judgement
  that stands is still the owner's.

## 11. Abbreviations

**Standards and methods**

| Term | Meaning |
|---|---|
| TARA | Threat Analysis and Risk Assessment: the method in ISO/SAE 21434 clause 15 |
| ISO/SAE 21434 | The automotive cybersecurity engineering standard |
| ISO 26262 | The automotive functional safety standard; its S0–S3 classes rate injury |
| STRIDE | Six kinds of threat (Microsoft): **S**poofing (pretending to be someone), **T**ampering (changing data or code), **R**epudiation (denying an action, no trace), **I**nformation disclosure (a leak), **D**enial of service (stopping it working), **E**levation of privilege (gaining rights you should not have) |
| S, F, O, P | The four impact categories: Safety, Financial, Operational, Privacy |
| sev, maj, mod, neg | Impact ratings: severe, major, moderate, negligible |
| C, I, A, Au | Security properties: Confidentiality, Integrity, Availability, Authenticity |
| DoD | Definition of Done: the release checks in `docs/project/plan.md` rule 11 |

**IDs in this ADR**

| Prefix | Meaning | Section |
|---|---|---|
| F | Function of the item | 1 |
| A | Assumption | 2 |
| AS | Asset | 3 |
| DS | Damage scenario | 4 |
| TS | Threat scenario | 5 |
| AP | Attack path | 6 |
| CG | Cybersecurity goal | 8 |
| CC | Cybersecurity claim: why a retained risk is acceptable | 8 |
| CR-T | A new control from the risk treatment, until it becomes a CR | 7, 8 |
| REQ-SEC | Security requirement | 8 |
| D1, D2, … | A decision inside another ADR (e.g. ADR-0026 D5) | — |

**Project and tools**

| Term | Meaning |
|---|---|
| ADR | Architecture Decision Record (`docs/architecture/decisions/`) |
| CR | Change Request: one unit of work for the agent pipeline |
| PR | Pull Request on GitHub |
| CI | Continuous Integration: the checks GitHub runs on every PR |
| App | A GitHub App: its own identity with its own permissions (Builder, Reviewer) |
| OAuth token | `CLAUDE_CODE_OAUTH_TOKEN`: lets the agent jobs use the owner's Claude subscription |
| VM | Virtual machine: a GitHub runner is one, created per job |
| MTB | ModusToolbox: Infineon's firmware build tools |
| SSH | Secure Shell: the release deploy key is an SSH key |
| PC | The owner's Windows computer, where firmware is built, signed and flashed |

**ECU side**

| Term | Meaning |
|---|---|
| ECU | Electronic Control Unit: here Node A (gateway) and Node B (actuator) |
| CAN FD | Controller Area Network with Flexible Data rate: the bus between the nodes |
| SecOC | Secure Onboard Communication: a MAC and freshness on each CAN frame (ADR-0021) |
| MAC | Message Authentication Code |
| ECDSA P-256 | The signature algorithm for firmware images (ADR-0019) |
| FBL | Flash Bootloader on Node A: verifies the app image before it runs |
| M0+ | The Cortex-M0+ security core that holds the keys and does the crypto |
| ROM | The chip's built-in boot code, the root of trust |
| UDS | Unified Diagnostic Services: one way to flash the app |
| eFuse | One-time bits in the chip; writing one cannot be undone |
| SFlash | Supervisory flash: the chip's configuration and protection settings |
