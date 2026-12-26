# Phase 2: what can AI agents build on an automotive ECU?

- status: direction agreed by the owner on 2026-12-23, stages made bigger on 2026-12-26; review
  changes and the NVM decisions (section 7) added on 2026-12-26
- phase 1 = M0 to M5B plus the agent pipeline (ADR-0026, ADR-0027)
- weekly plans: `docs/project/weeks/`; rules and calendar: `docs/project/plan.md`

---

## 1. Goal

Agents build new features on the two-node Traveo network. I own the requirements, the design and
the gates. Each feature gets a score, so the result is evidence and not an opinion.

The last stage is a **safety checker for motion requests**: the Traveo decides whether a speed or
steering request from an outside computer is safe to carry out.

**Not the goal**

- Perfect agents. Where they fail is a result too, and it gets published.
- Me writing the code, or reviewing it line by line.

**What I still read before every merge:** the tests, the public interface, and anything that touches
flash, keys or build scripts. My review at merge is the last control before agent code runs on my PC
(ADR-0027 section 7), and I have to be able to defend the result in an interview.

---

## 2. Stages

Three big stages, built in small steps, one step at a time. A step starts only when the one before
it has a score. Every stage, and step 1a, ends with a short post.

| Stage | What it covers | What it tests in the agents |
|---|---|---|
| **1. Storage** | NVM with data blocks that survive power loss; later wear levelling, data migration and fault memory (DTCs) | a whole module, then a feature on top of agent-built code |
| **2. Supervision** | task monitoring, a safe state and a stored reset reason | timing and real hardware |
| **3. Safety checker** | speed and steering requests checked before they are carried out | a feature that is new to me as well |

**Main path, in this order**

| Step | Content |
|---|---|
| **1a** First block | one redundant block in `shared/eeprom_emu` that survives power loss, one common package for both nodes. Scored on the host, then integrated into both nodes at the same time, in one bench session |
| **1b** Prover | a new agent writes proofs for 1a, and a tool (CBMC) checks them |
| **2a** Task monitoring | each task is alive, on time and in the right order; the watchdog is served only then |
| **2b** Safe state + Attacker | safe state, reset reason stored in an NVM block from 1a; a new agent tries to break what is built so far |
| **3** Safety checker | split into steps in its own ADR |

**Storage extensions, after the main path or when a step needs them**

| Step | Content |
|---|---|
| **1c** Full NVM | many blocks, wear levelling, migration when a software update changes the data layout. Needs Node B's real work-flash sector size (Body High TRM) |
| **1d** Freshness into NVM | the SecOC freshness store (ADR-0024) moves into the NVM (section 7) |
| **1e** Fault memory | DTCs stored in NVM |

**Why supervision comes before the full NVM:** at 3 to 4 hours a week only a few steps fit into the
job-search window. Supervision and the safety checker say more about architecture than a bigger NVM.

**Why 1a before 1b:** score the first block without the Prover, then add it. The difference is what
the Prover is worth (rules in section 4).

**Stage 3, first idea:** a PC or a Raspberry Pi sends speed and steering requests over CAN. The
Traveo checks each one against limits, notices late or missing messages, and blocks the request or
makes a safe stop. Scope is decided in its own ADR.

**Optional, not planned:** OTA with A/B banks, CAN intrusion detection.

---

## 3. How a feature step runs

This applies to every step that builds a feature: all of them except 1b.

1. I write the requirements, the ADR and the **CR list** (`docs/crs/ADR-NNNN.toml`) with Claude Code, in one
   pull request. The Challenger attacks all of it. When I have accepted the ADR I do **not** merge yet.
2. I write the **hidden exam**: about 10 hard scenarios, before the build starts. It stays out of
   the repo, the issues and the pull requests until the step is merged, because the agents can read
   all of those. Its **SHA-256 goes into the CR list** (`exam_sha256`), so a reader can check that the
   exam came first. Without it, CI refuses the list.
3. I merge that pull request. This approves the design and every CR, and the Builder starts at once.
4. The Builder and the Inspector run, one CR after the other. I approve each pull request (gate 2).
5. After the last merge, the exam is turned into tests and run on that commit.
6. I record the score. After 1a, and at the end of each stage, I publish a short post.

**The first CR of 1a is tiny:** the block's record format, encode and check, with its tests. The
pipeline has finished three small fixes so far and has had no work since 2026-11-14, so this CR shows
that it still runs before anything big depends on it. The layout tool is a good second one: Python only,
and one bad layout per rule to test.

New agents (Prover, Attacker) change protected paths, so I build them with Claude Code. The
Builder does not build them.

---

## 4. Score

| Measure | Source |
|---|---|
| Rework rounds per CR | `host_tools/cr_numbers.py` |
| Ready to merge, per CR | `host_tools/cr_numbers.py` |
| Referee calls per CR | `host_tools/cr_numbers.py` |
| Exam failures, out of the number of scenarios | the hidden exam |
| Problems found by the Prover (from 1b) or the Attacker (from 2b) | their reports |
| My own hours for the step | the week files |

**Rules**

- **Every exam failure gets a cause:** *agent* (the requirement was there and the agents missed it)
  or *requirement* (my requirement had a gap).
- **The Prover runs on the merged 1a code before any exam fix.** Otherwise it cannot be compared with
  the exam.
- **Say what the agents could copy from.** For 1a that is `shared/secoc_store`, which already solves
  power loss for one record. 1a is not "from an empty folder".
- No number goes into a post before it is measured. One run per step is a case, not a statistic.

| Step | Rework rounds | Ready to merge | Referee calls | Exam failures (agent / requirement) | Prover / Attacker | My hours |
|---|---|---|---|---|---|---|
| 1a First block | | | | | n/a | |
| 1b Prover | n/a | n/a | n/a | n/a | | |
| 2a Task monitoring | | | | | n/a | |
| 2b Safe state + Attacker | | | | | | |
| 3 Safety checker | | | | | | |
| 1c Full NVM | | | | | | |
| 1d Freshness into NVM | | | | | | |
| 1e Fault memory | | | | | | |

**Baseline from phase 1** (`cr_numbers.py`, 2026-12-26; bug fixes, not features):

| CR | Rework rounds | Ready to merge | Referee calls |
|---|---|---|---|
| #37 | 1 | 19 min | 0 |
| #43 | 0 | 2 h 00 min | 5 |
| #50 | 1 | 15 min | 0 |

---

## 5. Limits

- **3 to 4 hours a week** for the project, plus one separate **job slot** (interview prep and
  applications). The job slot has a fixed day, comes before project work, and wins a conflict.
- New ideas get one line in `docs/future-ideas.md`.
- **Checkpoint Sun 2027-01-31:** step 1a is scored on the host and its post is out. The post says the
  result is host-only if the bench session has not happened yet. Applications sent are counted at the
  same checkpoint. If 1a is not scored, cut its scope; do not start another step.
- Every step can be the last one. If a job starts, the project stops at the last scored step and
  is still complete.
- *Scored* is not *done*: the Definition of Done (`plan.md` rule 11) still asks for silicon evidence.

---

## 6. First steps

| # | Step | Time |
|---|---|---|
| 1 | Commit this file with the `plan.md` edits | 30 min |
| 2 | Before any agent run: move `password.txt` into a password manager (ADR-0027 section 7). No passphrase on the signing key yet: `sign_image.py` cannot open an encrypted key (ADR-0027 section 8) | 30 min |
| 3 | The three rules in section 7 → requirements for step 1a | 1 h |
| 4 | Draft the NVM ADR for step 1a (next free number: ADR-0028), then the Challenger | 1.5 h |
| 5 | Write the hidden exam for step 1a, record its SHA-256 | 1 to 1.5 h |

---

## 7. NVM decisions (owner, 2026-12-26)

1. **One common package, both nodes.** The NVM lives in `shared/eeprom_emu`; the nodes differ only in
   config data (ADR-0004). It is integrated into both nodes at the same time.
   - The fake work flash is in `shared/hal/tests` since 2026-12-26. The flash port still sits inside
     `shared/secoc_store`; it moves with the integration, as glue work with Claude Code.
   - Node B's work-flash sector size is still assumed (ADR-0024 V1). 1a keeps its sectors 2 KB apart,
     as ADR-0024 does, so it does not depend on the answer.
   - The NVM never touches the freshness store's sectors.
2. **The freshness store moves into the NVM later,** as step 1d.
   - The migration must carry the old epochs over. A store that starts empty restarts the epoch and
     lets old messages be replayed.
   - It has no default value (a default epoch would let old messages be replayed) and uses a redundant
     block, so a power loss during a save does not stop SecOC.
   - AUTOSAR does not tell *never written* from *damaged*, and today's store does. So each node must
     have its first epoch written once, at production, before SecOC may start.
   - The replay and power-cycle bench tests are run again after the move.
3. **The step 1a block is a redundant one: two copies.** An interrupted write then leaves the last saved
   value or the complete new one. This replaces the earlier rule "a read returns the old value until the
   new one is written": while a write is running, a read is not accepted, as in AUTOSAR.
   - *Alternative not taken:* a single copy (AUTOSAR's *native* block). Half the flash and half the
     writes, but an interrupted write loses the old value and gives the default.
4. **Follow AUTOSAR Fee and NvM** (R22-11): writes and reads as jobs, results, and a configured default
   value when no copy is good. A small subset with our own names, not an AUTOSAR implementation. Where
   `docs/requirements/nvm.md` is silent, the AUTOSAR documents decide. Two differences: a sequence number, and
   a write that stops when its first copy fails, so the only good copy is never erased (ADR-0028 D3, D4).

5. **One layout file per node, in TOML,** listing every user of the work flash. A tool checks it and
   generates the C config, as in AUTOSAR projects (ADR-0028 D9).

**Three things the NVM must never do** (each one broken is an exam failure)

1. Never return a mix of old and new data.
2. Never report "saved" before the data is durable.
3. Never return older, default or missing data without saying so.

*Allowed:* power fails after the write is complete but before "saved" was reported. After the reset,
the new value may be there.
