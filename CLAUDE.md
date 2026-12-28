# CLAUDE.md — context for Claude Code

This file gives Claude Code the standing context for this repo. Keep it short, factual,
and current — update it when an architectural decision changes.

## What this project is

A portfolio project: a 2-node automotive body-domain network on Infineon TRAVEO™ T2G,
written to demonstrate architecture-level embedded thinking for a Medium series. Not
production software. Prefer clarity and explainability over cleverness — the code is
read by humans (and quoted in blog posts) as much as it is run.

## Hardware facts (do not guess these)

The two nodes are **different TRAVEO™ T2G parts** — do not assume Node B == Node A.

**Node A — Gateway:**
- Board: `CYTVII-B-E-1M-SK`, MCU `CYT2B7` (TRAVEO™ T2G Body Entry).
- Cores: 160 MHz Arm Cortex-M4F (primary) + 100 MHz Arm Cortex-M0+ (peripheral/security).
  This is **asymmetric** dual-core, NOT symmetric multicore.
- Memory: 1 MB code flash, 96 KB work flash, 128 KB SRAM.
- No data/instruction cache on these cores (cache discussion is design-essay only).

**Node B — Actuator (from M5):**
- Board: `KIT_T2G-B-H_LITE` (TRAVEO™ T2G Body High Lite), MCU **CYT4BF** (**Body High**):
  **8 MB code flash, 1 MB SRAM** (much larger than Node A). *(Exact orderable part suffix:
  confirm from the kit BSP at bring-up.)*
- App core: Arm **Cortex-M7** (CM7_0; CM7_1 unused) + 100 MHz Cortex-M0+ (security).
- **CM7 has L1 I+D cache** — unlike Node A's M4. The cross-core IPC mailbox is therefore NOT
  automatically coherent; it lives in an **MPU non-cacheable region** (ADR-0018 **D6**). Cache is a
  *real* concern on Node B, not a design-essay aside.
- Application only — **no FBL, no app secure boot** in M5.

**Both nodes:** each core has an MPU; IPC uses hardware semaphores; both have CANFD + MXCRYPTO.
Toolchain: Infineon ModusToolbox for firmware. GCC for host-side tests.

## System structure (read `docs/architecture/overview.md` for the full picture)

- Two axes: **node** (A gateway, B actuator) × **image** (bootloader, app).
- `shared/` modules are compiled into images with a **per-variant config** — prefer config
  data over `#ifdef`. (ADR-0004)
- The **application runs on FreeRTOS**. The `scheduler/` module is a **standalone deep-dive**,
  NOT the app kernel and NOT linked into any image. (ADR-0005)
- Node A has `bootloader/` (deliberately minimal — super-loop, small attack surface) and
  `app/`. The FBL verifies the app image before a VTOR/MSP jump; a `.noinit` shared RAM
  region carries the boot handshake across resets. (overview §3)
- Security: **no hand-rolled crypto** — `shared/crypto` wraps vetted primitives (HW crypto /
  M0+). Secure boot is ROM-root-of-trust + FBL-verifies-app. (ADR-0006)

## Architectural rules (enforce these in suggestions)

1. Hardware-independent logic (`scheduler` core, `shared/eeprom_emu`, `shared/messages`,
   `shared/secoc`, `shared/crypto` wrapper) must NOT include vendor/ModusToolbox headers.
   It talks to hardware only through interfaces in `shared/hal/include`.
2. Anything in those modules must compile and unit-test on the host with plain GCC.
3. Target-only code (context-switch assembly, flash drivers, key storage) lives in the
   node apps or behind a HAL interface with a host "fake" implementation for tests.
4. Every non-trivial design choice gets a short ADR in `docs/architecture/decisions`.
   A new module gets its architecture page **first** (parts, interfaces, figures, failures, updates, sources):
   `docs/rules/ArchitectureDocs.md`; `docs/architecture/nvm.md` is the example. Its binding sentences have an
   `ARC-*` ID, and code and tests are tagged with it.
5. Target/production C is written to **MISRA C:2012** (see `docs/coding-standard.md`).
   When generating C, apply MISRA: fixed-width types only, no implicit conversions, no
   `<stdio.h>` in production code, explicit braces, no hidden side effects. If a clean
   solution must break an advisory rule (e.g. 15.5 single-exit), do it deliberately and
   note it as a deviation rather than contorting the code. Host test harnesses in `*/tests/`
   are exempt and may use `printf`/macros.
6. **Definition of Done** (`docs/project/plan.md` rule 11, 9 checks): requirement → ADR →
   `@impl` → `@test` → silicon evidence in `docs/bench/`, a gap-free traceability report, PR
   merged with CI green + tag and Release on `main`, a reviewed post draft, and a review record
   in `docs/review/`. New code that serves a `REQ-*` carries its tag. Never call a milestone
   "done" or suggest tagging while any check fails.
7. **Bench-testable by design** (agreed 2026-11-05). When designing or reviewing a change:
   - **Observable by default:** behaviour that serves a `REQ-*` is seen from the **normal**
     image, through a *contract* event in `shared/log/events.csv` (not `printf`, not a macro
     build). Where an event can't show it (timing, an absence, hardware state), the requirement
     says how it *is* observed. Every requirements matrix has an **"Observed by"** column, which
     `trace_report.py` checks in CI (`LOG_EVT_*` contract / bus `0xNNN` / `structural —` /
     `debugger —` / `n/a —`, each with a reason).
   - **Bring-up aids behind one named switch, off by default,** passed on the make command line
     and listed in `docs/hardware/kits.md` → "Bring-up switches". No aid without a row there.
   - **Diagnostic events are never evidence** (REQ-LOG-008). New bring-up output starts as
     diagnostic and is promoted to contract only when a test needs it: contract IDs are API.
   - The PR template's "Bench-testable" box asks which event proves it, what triggers it, and
     what `host_tools/bench_summary.py` shows. Challenge a design that has no answer.

## How I want to use you (Claude Code)

- Scaffolding, glue code, test fixtures, Python host tools, README/ADR drafting.
- When proposing an architecture or interface, also list the tradeoffs and at least one
  alternative — I write blog chapters from those discussions, so the reasoning matters
  as much as the result.
- Challenge my decisions when you see a problem; don't just agree.
- When you write code, prefer a matching host test in the module's `tests/` folder.

## Pull requests: the owner's clicks are the owner's

- The owner's only gates are **Approve** (an agent's pull request) and **Merge** (their own). See
  ADR-0026 D9 to D13.
- `gh` on this PC is logged in as the owner, so GitHub cannot tell Claude Code's click from theirs.
  **Never approve or merge a pull request, and never add `ready`, `rework` or `challenge`**, unless the
  owner asks for that one, by number, in chat.

## Quality gate (Stop hook)

- The Stop hook (`tools/hooks/stop_gate.sh`, brief Q1) runs the host gate, `make test && make lint`, whenever a turn changed C, header, Makefile or test files; Claude cannot hand back while it is red (max 3 blocks, then it says so).
- Firmware (ModusToolbox) builds and flashing are **manual** — the gate is host-only.
- **How to flash / bench setup** (one `bash ./zz_build_*.sh program` per image, `bench.env`, probe
  serials, COM ports, log capture): `docs/hardware/kits.md` → "The bench" + "Flashing". Point the
  owner there and keep it current; the owner's terminal is PowerShell.
- **Running a bench session yourself** (flash, reset, capture, record, close findings): allowed since
  2026-11-05 within the bench rule in `docs/workflow.md`; follow the `bench-test` skill
  (`.claude/skills/bench-test/SKILL.md`).

## Conventions

- C17 for host-testable modules; keep them freestanding-friendly (no libc assumptions
  beyond what tests need). Production C follows MISRA C:2012 (see `docs/coding-standard.md`).
- Host unit tests use **Unity** (ThrowTheSwitch, pure C). Test naming: `test_<module>.c`,
  one runner per module, must return non-zero on failure. Test harnesses are exempt from
  MISRA (see `docs/coding-standard.md`). See `docs/workflow.md` for the AI tool split.
- Python: 3.11+, scripts under `host_tools/`, tests runnable with `pytest`.
