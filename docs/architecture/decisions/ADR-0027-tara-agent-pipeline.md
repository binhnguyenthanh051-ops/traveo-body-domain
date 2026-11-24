# ADR-0027: TARA of the agent pipeline and its path to the ECUs

**Status:** draft · 2026-11-24 · build step 12 of [the agent pipeline](../../design/agent-pipeline.md)
(section 13, "threat model, written by me")

**Summary.** A threat analysis and risk assessment (TARA) in the shape of ISO/SAE 21434
clause 15, with STRIDE as the threat-identification step. The item is the **agent pipeline**:
the repository, its workflows and agents, and the release. Both nodes, CAN and the boot chain
are in scope only as **where a compromised build does its damage**. The headline question:
*can text or code that the owner did not write reach a running ECU?*

**How this draft is split (owner, 2026-11-24).** Claude Code fills in the facts, taken from the
code and the ADRs: the item, the boundary, the assets, the threats and the attack paths. The
**owner fills in the judgement**: impact ratings, attack feasibility, risk treatment and the
cybersecurity goals. Every judgement cell is marked `__`. Rating scales are in section 9.

| Step (ISO 21434 clause 15) | Section | Filled by | State |
|---|---|---|---|
| Item definition and operational environment | 1–2 | Claude Code | filled |
| Asset identification | 3 | Claude Code | filled |
| Damage scenarios + impact rating | 4 | facts: Claude Code · rating: **owner** | scenarios filled, ratings open |
| Threat scenarios (STRIDE) | 5 | Claude Code | open |
| Attack paths + feasibility → risk value | 6 | paths: Claude Code · feasibility: **owner** | open |
| Risk treatment + cybersecurity goals | 7–8 | **owner** | open |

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
| GitHub, Anthropic, StepSecurity, npm/PyPI as platforms | not under the owner's control | trusted; their compromise is an accepted residual risk (section 8) |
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
| AS-03 | The owner's routing signals: `ready`, `protected-change-approved`, CR text pinned at `ready` | issues and labels | I, Au | the agents act only on these (ADR-0026 D5) |
| AS-04 | Release tags and GitHub Releases | GitHub, `Tags_owner_only` | I, Au | a tag says "this commit is the milestone" |
| AS-05 | Evidence the DoD trusts: `docs/bench/`, traceability report, review records | GitHub | I | a release is judged on it (plan.md rule 11) |
| AS-06 | `CLAUDE_CODE_OAUTH_TOKEN` | repo secret → each agent job | C, A | model use on the owner's subscription |
| AS-07 | Builder and Reviewer App private keys | repo secrets → token-minting steps | C | mint new App tokens: the crown jewel (ADR-0026 §3) |
| AS-08 | `RELEASE_DEPLOY_KEY` | `release` environment | C | push any tag |
| AS-09 | Bench token (`traveo-bench`) | owner's PC | C | post commit statuses |
| AS-10 | Firmware signing private key (ECDSA P-256) | owner's PC (A-5) | C | sign any image Node A will boot |
| AS-11 | The owner's PC and accounts (`gh` login, SSH key, browser) | owner's PC | C, I | holds AS-09, AS-10, and the owner's merge rights |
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

A damage scenario is the **harm**, not the attack: what goes wrong for someone when an asset
loses a property. How it happens is section 5. Impact categories per ISO 21434: **S**afety,
**F**inancial, **O**perational, **P**rivacy. Under A-3 the road user is the vehicle's driver
and the people around it. The owner rates each cell `__` with the anchors in section 9.

The body functions Node B drives today are doors (lock, unlock, ajar), lights and windows
(`shared/messages`, overview §1). The scenarios name them so the safety rating has something
concrete to judge.

**Harm on the vehicle** (the end of the chain in Figure 1)

| ID | Damage scenario | Asset (property lost) | Who is harmed | S | F | O | P | Impact (max) |
|---|---|---|---|---|---|---|---|---|
| DS-01 | A body function acts without the driver asking: doors unlock while driving or parked, lights go off at night, a window moves | AS-01 (I) | road user | __ | __ | __ | __ | __ |
| DS-02 | A body function stops working when it is needed: doors stay locked after a crash, lights stay off, the gateway stops forwarding | AS-01 (I) | road user | __ | __ | __ | __ | __ |
| DS-03 | A firmware image the owner signed makes an ECU permanently unusable: a life-cycle transition, a blown eFuse, debug access fused off | AS-01, AS-02 (I) | road user, vehicle owner | __ | __ | __ | __ | __ |
| DS-04 | Every ECU built from this source trusts an attacker's signing key or SecOC key, so the attacker can later sign images or forge CAN frames on all of them | AS-02 (I) | road user, vehicle maker | __ | __ | __ | __ | __ |
| DS-05 | Images Node A boots are signed outside the pipeline, with no review at all | AS-10 (C) | road user, vehicle maker | __ | __ | __ | __ | __ |

**Harm through the release and its evidence**

| ID | Damage scenario | Asset (property lost) | Who is harmed | S | F | O | P | Impact (max) |
|---|---|---|---|---|---|---|---|---|
| DS-06 | A release tag points at a commit that did not pass the DoD, and it is flashed as "the milestone" | AS-04 (I, Au), AS-08 (C) | vehicle maker, road user | __ | __ | __ | __ | __ |
| DS-07 | A release is judged on forged evidence (bench results, commit statuses, traceability, review records), so defective firmware ships as verified | AS-05 (I), AS-09 (C) | vehicle maker, road user | __ | __ | __ | __ | __ |

**Harm to the pipeline's own guardrails** (no direct harm, but every later change is checked
less)

| ID | Damage scenario | Asset (property lost) | Who is harmed | S | F | O | P | Impact (max) |
|---|---|---|---|---|---|---|---|---|
| DS-08 | The pipeline's rules are weakened (a workflow, an agent's settings or prompt, the protected-paths list, the egress list), so later bad changes pass unseen | AS-02 (I) | owner, then road user | __ | __ | __ | __ | __ |
| DS-09 | The agents do work the owner never asked for: a forged `ready` or approval label, or CR text changed after `ready` | AS-03 (I, Au) | owner | __ | __ | __ | __ | __ |
| DS-10 | Someone else acts as the Builder or Reviewer for as long as they like: branches, PRs, comments and labels in the agents' name | AS-07 (C) | owner | __ | __ | __ | __ | __ |

**Harm to people and their machines**

| ID | Damage scenario | Asset (property lost) | Who is harmed | S | F | O | P | Impact (max) |
|---|---|---|---|---|---|---|---|---|
| DS-11 | The owner's PC or accounts are taken over: everything the owner can do (merge, tag, sign, flash) is done by someone else, and the owner's personal data is exposed | AS-11 (C, I) | owner | __ | __ | __ | __ | __ |
| DS-12 | Someone who clones the repo runs a hook, script or `.claude/` setting that harms their machine, or bricks their own board | AS-12 (I) | cloner | __ | __ | __ | __ | __ |
| DS-13 | The owner's Claude subscription is used by someone else, or used up | AS-06 (C, A) | owner | __ | __ | __ | __ | __ |
| DS-14 | The pipeline stops: the schedule is disabled or the quota is gone, so no CRs run and an incident fix is slower | AS-13 (A) | owner | __ | __ | __ | __ | __ |

**Coverage check.** Every asset in section 3 appears at least once: AS-01 (DS-01–03),
AS-02 (DS-03, 04, 08), AS-03 (DS-09), AS-04 (DS-06), AS-05 (DS-07), AS-06 (DS-13),
AS-07 (DS-10), AS-08 (DS-06), AS-09 (DS-07), AS-10 (DS-05), AS-11 (DS-11), AS-12 (DS-12),
AS-13 (DS-14).

**Left out on purpose.** Disclosure of the SecOC key from the source: the repository is
public and the keys are development keys (A-4), so there is nothing secret to lose here. In a
real fleet the keys never enter the repository; that belongs to the ECU TARA.

## 5. Threat scenarios (STRIDE)

| ID | STRIDE | Threat scenario | Asset | Leads to |
|---|---|---|---|---|
| TS-01 | *(to fill)* | | | DS-__ |

## 6. Attack paths, feasibility and risk

Feasibility by attack potential (elapsed time, expertise, knowledge of the item, window of
opportunity, equipment). Risk value from the matrix in section 9.

| ID | Attack path (steps) | Threat | Feasibility | Impact | Risk |
|---|---|---|---|---|---|
| AP-01 | *(to fill)* | TS-__ | __ | __ | __ |

## 7. Risk treatment

| Risk | Treatment (avoid / reduce / share / retain) | Existing controls | New control (→ CR) |
|---|---|---|---|
| AP-01 | __ | | |

## 8. Cybersecurity goals and residual risk

Goals become `REQ-SEC-*` rows with an "Observed by" cell (CLAUDE.md rule 7).

| Goal | From | REQ | Observed by |
|---|---|---|---|
| CG-01 | | REQ-SEC-__ | |

**Residual risks accepted** (seeded from section 1 and ADR-0026 §3):

- Compromise of GitHub, Anthropic or StepSecurity themselves.
- Data sent out through an allowlisted host with an attacker's own credentials (ADR-0026 §3).
- A release on an existing tag (Contents write allows it; the release check flags it).
- Fork pull requests: the D8 check is unit-tested but not yet run live.
- Physical and bus attacks on the bench, and the ECUs' own assets: the later TARA of the ECUs.

## 9. Rating scales

**Impact (ISO 21434 Annex F):** severe · major · moderate · negligible, per category S, F, O, P.
Anchors to rate against (a summary of Annex F, in this ADR's words):

| Rating | Safety (S), from the ISO 26262 severity classes | Financial (F) | Operational (O) | Privacy (P) |
|---|---|---|---|---|
| severe | S3: life-threatening or fatal injuries | the harmed party cannot recover from the loss | the vehicle (or the pipeline) cannot work at all | highly sensitive data, easily linked to a person, with serious harm |
| major | S2: severe injuries, survival probable | substantial loss, but they can recover | an important function is lost | sensitive data, or data easily linked to a person |
| moderate | S1: light or moderate injuries | inconvenient loss, recoverable with limited means | a function works partly or worse | some data linked to a person, limited harm |
| negligible | S0: no injuries | no or a trivial loss | no noticeable effect | no or trivial harm |

Rate each category on its own, then take the highest as "Impact (max)". A category that does
not apply is `negligible`, not blank.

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
- **Claude Code rates everything, the owner reviews.** Faster, but the judgement would not be
  the owner's, and the design note says the owner writes this ADR.
