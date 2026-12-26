# Project plan — Sep 2026 → Feb 2027

**Re-planned:** 2026-09-23, after a month-long break. **Updated 2026-09-27 (W39 retro):** M5 closes
in W40, not W48; rules 1 and 5 loosened, rule 10 added. Supersedes the dates in `docs/roadmap.md`
(which still holds the topic inventory and the episode list). **Updated 2026-12-26:** Phase 2 replaces
M6-lite; rules 5 and 7 and the calendar changed (`docs/project/phase-2.md`).

**Why re-plan:** the job search starts **Dec 2026 – Feb 2027**, not June 2027. The remaining
roadmap (M5 + M6 + Track S + extras) was sized for June and does not fit. It does not need to:
M1–M4 are built on silicon, tagged and published — already a strong portfolio.

**The principle:** be **ready to apply by Nov 1** (was Oct 25; moved at the W42 retro for M5B). Everything after that makes the portfolio
stronger, but nothing on the bench is allowed to delay the job search.

---

## Rules

1. **Hardware on the weekend by default; weekday bench is negotiated.** The default is still
   boards on Saturday, with weekdays for code, host tests, firmware *builds*, docs and writing.
   A weekday bench evening is allowed when that week's plan says so, agreed at the Sunday retro
   (e.g. W40, closing M5). Every bench session, weekday or not, runs from a prepared checklist.
2. **Plan every week, day by day.** Each Sunday produces next week's daily plan in
   `docs/project/weeks/YYYY-Www.md`. Only the coming week is planned per day; later weeks stay at
   the level of the calendar below (a daily plan ten weeks out would be fiction).
3. **One small delivery or blog every 1–2 weeks.** A delivery is something someone else could
   see: a published post, a tag, a README, a log capture, a demo trace.
4. **Retrospective every Sunday at 10:00.** 30–45 minutes, template below, written into the week file.
5. **Budget 3–4 h/week for the project, plus one separate job slot** (interview prep and
   applications). The job slot has a fixed day (Monday), comes before project work, and wins a
   conflict. More is a bonus, never planned.
6. **Today's task is done today.** Only sickness or an urgent matter moves it; write the reason
   in the retro. The time box still holds.
7. **One step at a time (Phase 2).** A new idea gets one line in `docs/future-ideas.md`. A
   *finding* (something wrong in existing work) gets a row in `docs/project/findings.md`.
8. **Commit at the end of every session**, even work in progress.
9. **ADR/REQ ceremony only for decisions that will appear in a post.** Glue and bring-up shims
   get a commit message and a cheap test.
10. **Finished early? Offer the next task, don't stop me.** If today's task is done before
   **22:30**, ask whether I want to continue with the next day's task. 22:30 is the hard stop.
   A task pulled forward is marked in the week file, and its original day becomes lighter or free.
11. **Definition of Done (DoD).** *(Added 2026-10-18.)* A milestone is **done**, and gets its tag,
   only when all nine checks hold:
   1. Every requirement it owns traces to a **design** decision (ADR sub-decision).
   2. …is **implemented** (`@impl REQ-…` in code).
   3. …is **tested** (`@test REQ-…` in a host test).
   4. …and, for target behaviour, has **silicon evidence** (a bench step + a capture in `docs/bench/`).
   5. The **traceability report** generated from those tags (`docs/traceability-convention.md` §3)
      shows no unexplained gap and is committed with the tag.
   6. No requirement holds only on a host fake or has an Open finding against it. If one does, close
      it or **defer it explicitly** (reason + target milestone in the requirements file, said plainly
      in the post).
   7. The work is merged to `main` through a **PR with CI green**. The tag is set on `main`, with a
      **GitHub Release** from it (short notes + the traceability report).
   8. The **blog post draft is reviewed**: every hardware or result claim traces to the report or a
      capture. Publishing is *not* part of the DoD; it is rule 3's delivery and follows the tag.
   9. **Review evidence** is in `docs/review/M<n>-review.md`, in three sections: requirements
      (complete, testable, unambiguous), design (each ADR decision covers its REQs, alternatives
      recorded) and tests (each `@test` really checks what its REQ says, fail paths included).
      Each section has a checklist, findings with IDs (`M<n>-R1`…), a verdict and a date. Findings
      are closed, or moved to `findings.md`, before the tag. It's a solo project, so the record
      says so honestly: *owner review, with Claude as adversarial reviewer*, not an independent one.

## The weekly rhythm

| Day | Time | What |
|---|---|---|
| Mon–Thu | ~1 h each | Code, host tests, firmware builds, docs, blog writing. No board unless the week's plan says so (rule 1). |
| Fri | — | **Off.** |
| Sat | 3–4 h | **Bench session** (when the week has one), from a checklist prepared Mon–Thu. |
| Before any bench day | — | Both firmware images build clean from the committed tree (F-003). |
| Sun | ~1.5 h | **10:00 — retrospective (45 min)** + plan next week + optional light writing. A scheduled Claude task pre-fills the facts and drafts the plan at 10:00; you add energy/feelings and adjust. |

About 3–4 hours a week for the project (rule 5). The table shows the slots available, not slots to fill.

---

## Calendar to Dec 6

| Week | Dates | Weekday focus | Bench | Delivery |
|---|---|---|---|---|
| **W39** | Sep 23–27 | Commit the M5 pile; plan + roadmap in repo | Smoke test: both kits flash, boot and log after 5 weeks away | **Clean repo + plan** ✓ |
| **W40** | Sep 28–Oct 4 | **Close M5** — Stages 0–6 on silicon, findings into the ADRs | Mon 28 + Sat 3 | **M5 closed, tag `m5-secoc`** ✓ |
| **W41** | Oct 5–11 | ~~*(burst, ~14 h)* README v1 · M5a post · M6 design plan · flash-script fix (F-012/F-013)~~ **Cancelled**; its work moved one week back | — | — |
| **W42** | Oct 12–18 | Publish **M5a post** (restart week, ~8 h) | *(none)* | **M5a post** ✓ |
| **W43** | Oct 19–25 | **M5B — SecOC closure** *(burst ~14 h)*: persistent freshness store (REQ-SECOC-006/007/008), F-010, traceability report, M5 review record (rule 11) | **Sat:** replay-after-reset refused, Stage 7 resync, Stages 5–6 regression | **M5B merged to `main`** (report + review record) |
| **W44** | Oct 26–Nov 1 | M5B post draft reviewed → **tag `m5b-secoc` + GitHub Release** (DoD done) · **README v1** "start here" · F-012/F-013 · F-002, F-005, F-007, F-009 | **Sat:** triage F-006/F-008 | **✅ Ready to apply** (README v1 on `main`) |
| **W45** | Nov 2–8 | **M5B post** → **tag `m5b-secoc` + GitHub Release** (DoD done, Mon) · findings sweep (F-002/005/006/007/009/012/013) · ~~CM7 bring-up post~~ (dropped Thu 5) · series index post · *stretch:* M5 demo post draft | — | **M5B tag + findings sweep** |
| **W46** | Nov 9–15 | *(vacation Mon 9 – Tue 10)* **Stack drill tool**: static worst-case stack per task vs `*_STACK_WORDS`, both nodes, cross-checked against the runtime high-water on the bench, + ADR (owner, 2026-11-05; was the M5 demo post, which moves out with the series index post, re-plan at the W46 retro) | — | **Stack drill** |
| **W47–W49** | Nov 16–Dec 6 | Interview prep: "10 decisions I can defend" cheat-sheet from the ADRs, mock design questions. M6-lite starts early (see below). **W47 also: `stack_bound`'s interrupt stack slice** (REQ-SB-204..206, MSP per core + an MSP high-water on the bench; moved from W46 by the owner, 2026-11-11). Planned week by week at the retros. | — | — |

**Shifted 2026-10-18 (W42 retro), twice:** W41 was cancelled, which pushed everything back one week.
Then the requirements audit found REQ-SECOC-006/007/008 not satisfied on target, so W43 became
**M5B** (close SecOC under the new rule 11) and README v1 moved to W44. The ready-to-apply gate
slips from Oct 25 to **Nov 1**, and interview prep has three weeks, not five.

**Re-scoped 2026-11-01 (W44 retro):** a family week took Mon 26–Thu 29, yet README v1 landed
(**ready to apply** on Nov 1) and every M5B finding closed. Only the M5B post + tag slipped. The
owner judged that a one-day job, so W45 carries it **and** the CM7 post. The calendar stays as
planned, with interview prep keeping its three weeks (W47–W49).

**Changed 2026-11-05 (owner): the CM7 post is dropped.** The published M5 post's "Node B has a
cache" section already makes the point (CM7 L1 D-cache, mailbox in an MPU non-cacheable region,
ADR-0018 D6); a full post doesn't serve the Dec–Feb window.

**Buffer logic:** M5 closed in W40, so the W41–W42 reserve Saturdays weren't needed. The M6 design
plan planned for W41 was never written (there is no `docs/briefs/M6-brief.md` yet).
The cut-off is Wednesday of W40: if Stage 3 has not passed by then, W40 ends at Stages 0–4, and
Stages 5–6 take the W41 Saturday.

## Phase 2, from 2026-12-23

See `docs/project/phase-2.md`. It replaces M6-lite: the watchdog is stage 2, and the threat-model
essay and the capstone retrospective move to the end of the phase.

Outline to the checkpoint. Only the coming week is planned per day (rule 2).

| Week | Dates | Project focus | Delivery |
|---|---|---|---|
| **W50** | Dec 7–13 | TARA closed | **ADR-0027 accepted** ✓ |
| **W51–W52** | Dec 14–27 | On hold, direction agreed | Phase 2 direction ✓ |
| **W53** | Dec 28–Jan 3 | Phase 2 plan on `main` · NVM requirements | **Plan + requirements** |
| **W01** | Jan 4–10 | ADR-0028 (NVM, step 1a) + Challenger | **ADR-0028 accepted** |
| **W02** | Jan 11–17 | Hidden exam · merge the ADR with its CR list · first tiny CR | **First NVM CR merged** |
| **W03** | Jan 18–24 | Builder and Inspector on the rest of 1a · run the exam | **1a scored on the host** |
| **W04** | Jan 25–31 | Post · **checkpoint Sun 31** | **1a post published** |

Every week also has the job slot. The bench session that integrates 1a into both nodes comes after the
checkpoint.

---

## Cut / parked (moved to `docs/future-ideas.md`, nothing deleted)

| Item | Why |
|---|---|
| Track S — S.3/S.4 | Standalone; doesn't serve the Dec window |
| EP.20 — app-side UDS | The roadmap itself says diagnostics isn't the differentiator |
| EP.23 — fault injection | Covered by M4 Seam 6 (dead CM0+) + the M5c forged/replay demo |
| EP.25 — cache essay | Covered by a section of the M5 post ("Node B has a cache"); the standalone CM7 post was dropped 2026-11-05 |
| BVT bench, Pi bridge, checks pipeline | Regression-testing infrastructure; regression testing isn't the blocker |

---

## Sunday retrospective template

Copy into the bottom of the week file.

```markdown
## Retrospective (Sun YYYY-MM-DD)

**Hours:** planned __ / actual __      **Energy (1–5):** __

**Done:**
-

**Not done — and why:**
-

**Delivery this week:** shipped / slipped (→ where it moved)

**What helped:**
-

**What got in the way:**
-

**Findings:** opened __ / resolved __ · any Open past its date? (re-date or reject)

**One change for next week:**
-

**Next week's delivery:**
```
