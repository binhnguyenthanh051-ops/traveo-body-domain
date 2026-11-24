# ADR-0027: TARA of the agent pipeline and its path to the ECUs

**Status:** draft · 2026-11-24 · build step 12 of [the agent pipeline](../../design/agent-pipeline.md)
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
| Damage scenarios + impact rating | 4 | Claude Code · owner reviews | filled, ratings proposed |
| Threat scenarios (STRIDE) | 5 | Claude Code · owner reviews | filled, to review |
| Attack paths + feasibility → risk value | 6 | Claude Code · owner reviews | filled, to review |
| Risk treatment + cybersecurity goals | 7–8 | Claude Code · owner reviews | open |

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
| GitHub (including its hosted runners) and Anthropic as platforms | not under the owner's control | **trusted** (owner, 2026-11-24): assumption A-7. Third-party actions and npm/PyPI packages are not: threat TS-11 |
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
| AS-03 | The owner's routing signals: `ready`, `protected-change-approved`, CR text pinned at `ready` | issues and labels | I, Au | the agents act only on these (ADR-0026 D5) |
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

The harm, not the attack (that is section 5). Ratings are **proposed** by Claude Code; the
owner reviews them. sev = severe, maj = major, mod = moderate, neg = negligible (section 9).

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

How each damage scenario can happen. **S**poofing, **T**ampering, **R**epudiation,
**I**nformation disclosure, **D**enial of service, **E**levation of privilege. Ordered by the
owner's main concerns (DS-01, DS-02) first.

| ID | STRIDE | Threat | Asset | Leads to |
|---|---|---|---|---|
| TS-01 | E | Agent code runs on the owner's PC: the owner pulls a branch and runs `make test` (also run by the Stop hook), `host_tools/`, the MTB build or `bench_run.py`. No sandbox on native Windows (design note §13) | AS-11 | DS-02, DS-04 |
| TS-02 | I | A personal file on the owner's PC (for example `password.txt`) is read and sent out: by agent code run locally (TS-01), or by a local Claude Code session steered by injected text. It leaves as a commit, a PR or comment, or a web request | AS-11 | DS-02 |
| TS-03 | T | Prompt injection: text the owner did not write steers an agent (an issue or comment by a stranger, a file in the repo, the Builder's diff that the Inspector reads) | AS-03 | DS-01 |
| TS-04 | S | A forged owner signal: someone else sets `ready` or `protected-change-approved`, or edits the CR after `ready` | AS-03 | DS-01, DS-07 |
| TS-05 | S, E | The owner's account or PC is taken over from outside the pipeline: phishing, a stolen `gh` token from the keyring, malware | AS-11 | DS-02, DS-04 |
| TS-06 | T | A harmful firmware change hidden in a normal-looking PR (a backdoor in the actuation logic, or a weakened test that keeps CI green), merged by the owner | AS-01 | DS-03 |
| TS-07 | T | Merged code or a flashing script writes SFlash, eFuse or a life-cycle state (design note §13: no script does today, but the flasher would write SFlash data in an image) | AS-01 | DS-03 |
| TS-08 | T | The key files change: an attacker's public key or SecOC key in `crypto_keystore.c` / `crypto_pubkey_dev.h` | AS-02 | DS-04 |
| TS-09 | I | The signing private key leaks from the build host | AS-10 | DS-04 |
| TS-10 | T | The pipeline's own rules change: a workflow, `.claude/`, `protected-paths.txt`, `egress.json` | AS-02 | DS-07 |
| TS-11 | T | A supply-chain change upstream: a third-party action, an npm or PyPI package. Note: `ci.yml` and `release.yml` still use `actions/checkout@v4` and `actions/setup-python@v5` by tag, not by commit | AS-01, AS-02 | DS-03, DS-07, DS-08 |
| TS-12 | I | An App private key or the release deploy key leaks (a log, a misconfigured workflow) | AS-07, AS-08 | DS-08, DS-05 |
| TS-13 | S, R | A release not made by `release.yml`, or a release on an existing tag | AS-04 | DS-05 |
| TS-14 | T, S | Forged evidence: an agent edits `docs/bench/`, traceability or review records, or the bench token posts a false green status | AS-05, AS-09 | DS-06 |
| TS-15 | I, D | The OAuth token leaks from an agent job (environment, log, sent out through an allowed host), or a looping agent uses up the quota | AS-06 | DS-10 |
| TS-16 | T | A cloner runs a hook, script or `.claude/` setting that a harmful change put in the repo | AS-12 | DS-09 |

DS-11 (the pipeline stops) has no threat listed: its impact is negligible (owner, 2026-11-24).

## 6. Attack paths, feasibility and risk

One path per threat, rated **with today's controls**. Feasibility: high · medium · low · very
low (how easy for an attacker: time, skill, knowledge, opportunity, tools). Impact is the
highest DS the threat leads to. Risk from the matrix in section 9. All **proposed**; the owner
reviews.

| ID | Threat | Attack path | Feasibility | Impact | Risk | Why this feasibility |
|---|---|---|---|---|---|---|
| AP-01 | TS-01 | steer the Builder → payload in a test → owner pulls and runs `make test` | medium | sev | **4** | a payload in a test is easy to hide; the owner runs branches before reading every line |
| AP-02 | TS-02 | AP-01, or injected text in a local Claude Code session → read `password.txt` → push, comment or web request | medium | sev | **4** | no OS sandbox on the PC; any file the owner can read is reachable |
| AP-03 | TS-03 | a stranger writes an issue or comment → an agent follows it | low | maj | 2 | agents act only on owner text pinned at `ready` (ADR-0026 D5); repo files and diffs are still read |
| AP-04 | TS-04 | an app or another account sets `ready` → the Builder takes the CR | very low | maj | 1 | `cr_queue.py` accepts only the owner as the last to set it |
| AP-05 | TS-05 | phishing or malware → the owner's `gh` token or browser session | medium | sev | **4** | a common attack, outside every pipeline control |
| AP-06 | TS-06 | backdoor in a normal PR → Inspector misses it → owner approves | medium | sev | **4** | one reviewer, two or more PRs a week; small logic changes are easy to miss |
| AP-07 | TS-07 | merged code writes eFuse or SFlash → the board is flashed | low | sev | 3 | no script calls those APIs today; it needs a merge and a flash |
| AP-08 | TS-08 | a PR swaps a key in `crypto_keystore.c` → merged → built | low | sev | 3 | a protected path: needs the owner's approval label; the diff is small and visible |
| AP-09 | TS-09 | PC compromised (AP-01, AP-05) → find and copy the signing key | low | sev | 3 | needs a PC compromise first |
| AP-10 | TS-10 | a PR changes a workflow or `.claude/` → merged | very low | maj | 1 | the Builder app has no Workflows permission; protected paths need the owner's label |
| AP-11 | TS-11 | an upstream action or package is replaced → the next run uses it | low | sev | 3 | most actions are pinned to a commit; `ci.yml` and `release.yml` are not; packages are not pinned by hash |
| AP-12 | TS-12 | a key printed in a log → copied | very low | maj | 1 | keys exist only in the token-minting step or the approved `release` environment |
| AP-13 | TS-13 | a release made by hand, or on an existing tag | low | maj | 2 | the release check flags any release not made by `release.yml` |
| AP-14 | TS-14 | a PR edits `docs/bench/` or a review record → merged as evidence | medium | maj | 3 | `docs/bench/` and `docs/review/` are **not** protected paths |
| AP-15 | TS-15 | injected text makes an agent send the OAuth token to an allowed host | low | mod | 2 | the token is scrubbed from subprocesses (best effort); the input is owner-only |
| AP-16 | TS-16 | a harmful hook or `.claude/` setting merged → a cloner runs it | low | maj | 2 | `.claude/` is a protected path; hooks are never installed automatically |

**Highest risks (4):** AP-01, AP-02, AP-05, AP-06. Three of the four run through the owner's
PC or the owner's review, not through the cloud.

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
