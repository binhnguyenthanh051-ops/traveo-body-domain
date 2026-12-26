# Future ideas (parked)

Deliberately *not* in scope for the current Traveo body-domain project. Parked here so they
can be picked up later without re-deriving the reasoning — and so they don't dilute the
current work. Revisit after M1–M6 (and Track S) are done.

## Sitara (Linux + LPDDR + SNAND, possibly edge AI)
**Status:** parked — candidate *next* project after the Traveo portfolio is complete.

**The idea:** a Sitara AM-class SoC project to learn LPDDR (DDR training / memory controller),
external SNAND boot, embedded Linux (Yocto, device tree, drivers), and possibly a small
on-device AI model.

**Why it's parked, not dropped:**
- It starts a *different* portfolio, not an extension of the Traveo one — it pulls toward the
  **Linux / applications-processor** automotive job family, which hires differently from the
  **MCU / AUTOSAR** track this project targets.
- Running both on ~20 hrs/week risks two shallow stories instead of one deep one — the exact
  scope-dilution we've guarded against. A finished solid project beats an unfinished flashy one.
- "Chip count" / "has Linux" is a weaker signal to an automotive architect interviewer than
  depth and judgment on domain problems (secure boot, scheduler, fail-safe) — which the
  current project already demonstrates.

**If/when picked up — scope it honestly as three distinct sub-topics, don't conflate:**
1. **LPDDR + SNAND** — real, deep board/memory bring-up (DDR training, ext-flash boot). Strong
   and architect-relevant, but a standalone effort.
2. **Linux on Sitara** — large domain (Yocto, device trees, boot chain, drivers). Aligns with
   Linux/AP roles specifically.
3. **Edge AI** — only compelling with a concrete task and ideally an NPU-class part; "ran a tiny
   model on CPU" is a crowded, weak demo on its own.

**Decision gate before starting:** confirm the *target job family* first (MCU/AUTOSAR vs
Linux/AP). If staying MCU/AUTOSAR, Sitara is a breadth side-project, not the main signal. If
moving toward Linux/AP, it becomes the primary portfolio and gets scoped like this project did
(roadmap, ADRs, CI, the works).

## Embedded profiling toolkit (static stack analysis + RAM/ROM report)
**Status:** parked — separate repo + blog series. Start after Dec 6.

**The idea:** an ELF-based profiling toolkit every embedded project could use:
- **Static stack analysis**: disassembly-based (works for C and C++, any compiler that emits
  an ELF). Walk each task and ISR entry point to its deepest call path; report estimated and
  suggested stack size.
- **RAM/ROM report**: section/symbol breakdown per module, diff between two builds.

**Why it's worth it:** reusable beyond Traveo, and the Traveo boards give a built-in
validation set: CM4 + CM7 + CM0+, with `-fstack-usage` and the M2 on-silicon high-water
marks as the reference. The story is *static estimate vs. measured high-water, and why they
differ*.

**Blog series seeds:** Thumb-2 prologues (`push`/`sub sp`/`vpush`), AAPCS (R0–R3 args,
R4–R11 callee-saved), LR and `bl`/`blx`, indirect calls and why they need annotations,
ISR stack cost (exception frame 8 / 26 words with FPU, nesting by priority).

**MVP:** GCC Cortex-M, one ELF in → size report + stack tree out. Everything else
(other compilers, annotations for indirect calls, CI integration) comes after.

**Rule:** clean-room. Design from public sources (Arm docs, objdump/ELF), not from
memory of any employer's tool.

## Blog post: how CI/CD works on a solo embedded project
**Status:** idea (2026-11-02) — a post, not code. Slot it in at a Sunday retro.

**The idea:** one post on the gates between "I wrote it" and "it's tagged", and which DoD checks
(plan.md rule 11) a machine can enforce versus which stay on the owner.

**Material, all already in the repo:**
- **Local gate:** the Claude Code Stop hook runs `make test && make lint` whenever a turn changes
  C, headers, Makefiles or tests — the AI can't hand back red code.
- **PR gate:** `.github/workflows/ci.yml` — host Unity tests, cppcheck (MISRA-oriented), Python
  tools, `gen_log_events.py --check` (stale generated table = confidently wrong log names), and
  `trace_report.py --check --gate` (stale report or a gap in a tagged area fails the PR). A
  `main` ruleset (set up 2026-11-02) greys out Merge until all three jobs pass.
- **Release button:** `.github/workflows/release.yml` — `workflow_dispatch` on `main`, re-runs
  `ci.yml` via `workflow_call`, checks the tag scheme / tag not taken / notes committed at
  `docs/releases/<tag>.md` / gate area exists, then tags and creates the Release with the
  traceability report attached. Nothing is tagged unless every check passes.
- **What stays manual, and why:** firmware builds (ModusToolbox isn't on hosted runners),
  flashing, silicon evidence in `docs/bench/`, the reviewed post, the review record (DoD checks
  5, 8, 9). Link to the parked HIL CI idea below as the way to automate check 5.

**Story beats:** the gotcha found while writing it — `trace_report.py --gate` passes silently on
an unknown prefix, so a typo would have let a release through; the release workflow checks the
area exists. Tradeoff to explain: release button (checks before the tag exists, bot-created tag)
vs tag-push trigger (your own tag, but a failed check leaves a public bad tag).

## Runtime log verbosity, DLT-style (parked 2026-11-05)

Today, extra bench output means a different build: a compile-time switch (CLAUDE.md rule 7,
`docs/hardware/kits.md` "Bring-up switches"). The automotive answer is AUTOSAR **DLT**: one image,
with per-module log levels a diagnostic tester changes at runtime. Here that would be a CAN or
UDS command that raises a module from contract-only to diagnostic.

- **For:** the image under test is always the shipped one; no rebuild to see more; a good blog
  section ("why a log level is a security decision").
- **Against, for now:** a frame that changes node behaviour is attack surface. It must be
  SecOC-authenticated or limited to an unlocked UDS session (EP.20 territory), plus code in every
  module. A mini-milestone, not a rule.
- **Owner decision 2026-11-05:** compile-time switches are fine for now.

## Other parked ideas
- **Parked: main (interrupt) stack bound + MSP high-water.** Built and host-tested; the bench check is
  open. Branches `feat/msp-high-water` here and `feat/main-stack` in `stack_bound`. Decide at the
  2027-01-31 checkpoint: finish or drop.
- OTA with A/B banks (optional in Phase 2, not planned).
- CAN intrusion detection (test it with `host_tools/secoc_attack`; optional in Phase 2, not planned).
- Body High (Cortex-M7) board — unlocks cache + symmetric multicore hands-on (already noted in
  the roadmap's open items).
- Hardware-in-the-loop CI (auto-flash + on-target tests).
- AUTOSAR-flavored layer on the app — only if year-1 content lands well.
- **Stack drill — static worst-case stack usage before flashing** (idea 2026-09-28, W40 Stage 3). **Scheduled: W46** (`docs/project/weeks/2026-W46.md`).
  A host tool that reads each image's `.elf` (objdump call graph: `push`/`vpush`/`sub sp` per
  function, followed along `bl` edges; or GCC `-fstack-usage` + `-fcallgraph-info`) and prints the
  worst-case depth per task entry next to its `*_STACK_WORDS`, failing the gate when margin < X%.
  Why: Node B's `can` task overflowed on the first `crypto_mac()` (556 B frame). A 30-line
  prototype found the 856 B worst case vs a 768 B stack in seconds, with no debugger. Limits to
  state honestly: indirect calls (function pointers such as the IPC port) and ISR/exception frames
  (up to 104 B with FPU lazy stacking) must be added by hand or annotated. Good interview story:
  "verify stack budgets at build time, not in a hook at runtime."

