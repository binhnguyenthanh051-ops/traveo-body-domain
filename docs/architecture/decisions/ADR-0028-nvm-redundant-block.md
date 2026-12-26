# ADR-0028: NVM — one redundant block in work flash, after AUTOSAR Fee and NvM (Phase 2, step 1a)

**Status:** accepted (owner, 2026-12-26) · **Date:** 2026-12-26 · revised the same day after the Challenger's two reports on #81

> Owns the design of the NVM in `shared/eeprom_emu`: what a copy looks like in flash, how a write
> survives a power loss, what a read reports, and how the work is split into steps. It covers **one**
> redundant block. Many blocks, wear levelling and layout changes are step 1c; moving the freshness
> store (ADR-0024) in is step 1d. Requirements: `docs/requirements/nvm.md` (REQ-NVM-001..011).

## Context

- **Reference:** AUTOSAR Classic R22-11, *Flash EEPROM Emulation* (document 286) and *NVRAM Manager*
  (document 33). They fix the behaviour. They leave the flash layout to the implementer, so most of
  this ADR is about what they don't say.
- **Work flash** (ADR-0024): programmed in 32-bit words, no reprogramming without an erase. Reading an
  erased or half-written word on the CPU can fault, so reads go through `read_checked` (DMA).
- **The HAL calls block.** Erase and program run in the SROM on the CM0+ and return when done.
- **`read_checked` takes at most 32 bytes per call** in today's port (`wflash_port_shared_t.rd`).
- **Room:** Node A has 24 KB of small sectors at `0x1401_2000` (`cyt2b7*.h`). The freshness store uses
  two sectors, at +0 and +2 KB. Node B has 64 KB at `0x1403_0000` (`cyt4bf8cds.h`), used the same way.

## Decisions

### D1. Two layers in one package

| Layer | File | Knows about | AUTOSAR counterpart |
|---|---|---|---|
| **Copy** | `nvm_copy.c` | one copy in one sector: read and check it, write it step by step | Fee |
| **Block** | `nvm.c` | the job, the two copies, repair, the default value | NvM |

*Table 1 — The two layers.*

The application sees only `nvm.h`. Flash is reached only from the copy layer, through
`hal_flash_if_t`. Everything that differs between the nodes is in one configuration struct (ADR-0004), generated from the
node's layout file (D9): the flash interface, the two sector addresses, the block's ID and length, the
optional default, the record buffer (D5) and the largest read or program size per step.

### D2. One copy: header, data, checksum, and a mark written last

| Word | Content |
|---|---|
| 0 | block ID (u16, low half), data length in bytes (u16, high half) |
| 1 | `seq` (u32): sequence number of this value, D3 |
| 2 … n+1 | the data, padded with zeros to a full word |
| n+2 | CRC-32 (IEEE 802.3) over all words before it |
| n+3 | the mark `0x4E56_4D31`, programmed **last** |

*Table 2 — The record. Four words of overhead; one record per sector, so at most 112 bytes of data in a
128-byte sector.*

A copy is **good** when the mark is programmed and correct, the whole record can be read, ID and length
match the configuration, and the CRC is right. Anything else is **damaged**, including an erased copy.
The mark is blank-checked first; if it is blank, nothing else in the copy is read.

Erasing the sector is the first step of a write. That is what marks the copy as damaged *in flash*
from the start of the write until its end (REQ-NVM-004), with no separate flag.

### D3. A sequence number decides which copy is current

**Owner decision (2026-12-26):** an addition to the AUTOSAR behaviour. The other difference is in D4,
step 3.

AUTOSAR reads the first copy and uses the second only when the first is damaged. That is not enough for
REQ-NVM-002:

| Case | Without `seq` | With `seq` |
|---|---|---|
| Copy B gets the new value, then erasing copy A fails and leaves its old record intact; the job says *ok*. Then a reset. | A is read: **an old value after "saved"** | B is newer: B is read, A is repaired |
| Power is lost between the two copies: A old, B new, both good. | A is read, and the difference is never noticed | B is read, A is repaired |

*Table 3 — Why both copies are checked.*

So the **first job after a reset, read or write, checks both copies** before anything else, and every later
read checks both again. The good copy with the higher `seq` is **current**; with the same `seq`, copy 0 is.

**A `seq` is never used twice.** A write uses one more than the highest `seq` seen in either copy or used
since the reset, also by a write that failed; the very first one is 1. Otherwise a failed write could leave a
good-looking record in one sector, and the next write could put the same `seq` with other data into the other.
After a reset nothing would tell the two apart. A u32 cannot wrap in practice: the flash is worn out after
250 000 erases.

**Kept in RAM between jobs:**

| State | Set | Used for |
|---|---|---|
| highest `seq` | by every check and every write | the next write's `seq` |
| per copy: *failed in this boot* | when a write to it fails; cleared when one succeeds | a read ignores that copy even if its record looks good, so the last saved value stays the answer until the reset |
| *repair tried* | by the first repair | one repair per boot (D5) |
| redundancy state, result | by every job | D6 |

*Table 4 — RAM state. Which copy is current is not in it: each job finds that in the flash.*

### D4. Write: the other copy first, then the current one

```mermaid
sequenceDiagram
    participant App
    participant NVM as nvm (block)
    participant F as flash
    App->>NVM: nvm_write(new value)
    NVM-->>App: accepted (value copied to the NVM's buffer)
    Note over App,F: nvm_main() is called regularly, one step per call
    NVM->>F: copy B (not current): erase, program, mark, read back
    Note over F: power loss here: A still holds the last saved value
    NVM->>F: copy A: erase, program, mark, read back
    Note over F: power loss here: B already holds the new value
    App->>NVM: nvm_result()
    NVM-->>App: ok
```

*Figure 1 — A write, with copy A current at the start.*

1. The first copy written is the one that is **not** current. AUTOSAR says "the one not read"
   (SWS_NvM_00761); D3 makes that defined right after a reset too. If both are damaged, start with
   copy 0.
2. Each copy: erase, program the record without the mark, program the mark, read everything back and
   compare.
3. **If the first copy fails and the other one is good, the job stops** and ends with *failed*. The only
   good copy is never erased. If there was no good copy to protect, the job goes on with the second.
4. Then the second copy. If only one of the two was written, the job ends with *ok* and *redundancy lost*.

**Step 3 is an owner decision (2026-12-26) and differs from AUTOSAR,** which goes on with the second copy
(SWS_NvM_00760, 00284). Going on would erase the only good copy while the new value is nowhere yet: a power
loss at that moment loses both. The price: with one sector broken for good, every later save fails, and
says so. Each of them erases the broken sector once more. That is accepted: it is already lost, and a sector
that only failed once gets another chance.

After a *failed* write the old value is still current. If the new value reached the flash after all (only its
check failed), a read after the next reset may return it: old or new, never a mix.

`nvm_write()` copies the caller's value into the record buffer (D5) before it returns. The caller may
change its variable at once, and a value can't change halfway through a write (REQ-NVM-001).

### D5. Read: check, repair, and fall back to the default

| Copies found | Result | Value | Then |
|---|---|---|---|
| both good, same `seq` | ok | current copy | — |
| both good, different `seq` | ok + redundancy lost | the newer one | repair the older |
| one good | ok + redundancy lost | the good one | repair the damaged |
| none good, default configured | default restored | the default | flash is not changed |
| none good, no default | integrity failed | none | flash is not changed |

*Table 5 — What a read does.*

- **The repair is part of the read job.** The result stays *pending* until it is finished, so no
  background work can collide with the next request. A failed repair does not change the *ok*.
- **At most one repair attempt per boot,** so a dying sector is not erased at every read. After a failed
  repair the state stays *lost* until the next reset. A write in between starts with the damaged copy anyway
  (D4), so a successful write restores the redundancy.
- **Where the data is held:** in one **record buffer**, a full record long. The two copies are first checked
  step by step with a running checksum, without keeping their data. Then the current copy is read into the
  record buffer and **checked there once more**. The caller's value and the repair both come from the buffer,
  so what was checked is what is used. A write builds its record in the same buffer; only one job runs at a
  time.
- **The caller's `dst` must stay valid until the result is no longer *pending*.**
- The redundancy state is one of *intact*, *repaired* or *lost*.
- The caller's buffer is written once, when the job ends with a value. Otherwise it is not touched.

### D6. The interface

```c
nvm_status_t     nvm_init(const nvm_cfg_t *cfg);   /* once, before the first job; no flash access */
bool             nvm_read(uint8_t *dst);           /* true = accepted */
bool             nvm_write(const uint8_t *src);    /* true = accepted, not yet saved */
void             nvm_main(void);                   /* one step of the running job */
nvm_result_t     nvm_result(void);                 /* PENDING, OK, FAILED, DEFAULT, INTEGRITY */
nvm_redundancy_t nvm_redundancy(void);             /* INTACT, REPAIRED, LOST */
```

One call of `nvm_main()` does **at most one** of these: one erase, one program or one read of up to the
configured step size (32 bytes on both nodes), or one blank check. A full 128-byte record then takes
about 10 steps per copy, 20 per write.

`nvm_init()` is called once, before the first job. A second call is refused and changes nothing, also while
a job is pending.

The package has no lock. All calls come from **one** task: at the integration, one source file per node
includes `nvm.h`, and a host test checks that no other file does.

### D7. Seen on the bench through one contract event

`LOG_EVT_NVM_JOB` (contract, storage range `0x05xx`), once per finished job:

- `arg0` = `seq` of the current copy, 0 if none
- `arg1` = result, redundancy state and whether it was a read or a write

`seq` goes up by one per save, so a capture across power cycles shows what survived. An interrupted write has
no event of its own, because the node is off: it shows in the first job after the reset, as *redundancy lost*
or *repaired* with the old or the new `seq`. The event and its
row in `events.csv` come with the integration into the nodes, not with the host-scored part of step 1a.

### D8. Tested by cutting power at every step

The host fake (`wflash_fake`) already models erased and half-written words and a power loss after any
number of steps. The tests run each write once per possible cut, in both of the fake's modes for a
half-written word, then reset and read. The fake now lives in `shared/hal/tests`, so both stores can use it. It can also break a sector for good: the
erase reports an error and the old record stays, which is the case behind D4, step 3.

**On the bench,** at the integration: a bring-up switch `NVM_CUT_AFTER_STEP=<n>` resets the node after step *n*
of a write, off by default and listed in `docs/hardware/kits.md`. A reset is not a power loss: it never leaves
a half-written word. So a few runs also cut the supply by hand.

### D9. One layout file per node, and a tool that generates the config

**Owner decision (2026-12-26):** the layout lives in a TOML file, and the C config is generated from it.
AUTOSAR projects work the same way, and `events.csv` with `gen_log_events.py` already does here.

```toml
# node_a_gateway/nvm_layout.toml
[flash]
base        = 0x14012000    # small-sector region
size        = 0x6000
sector_size = 128
min_spacing = 0x800         # distance between two sectors in use

[[reserved]]                # not the NVM's, but in the same flash
name    = "secoc_store"     # ADR-0024
sectors = [0x14012000, 0x14012800]

[[block]]
id      = 1                 # never reused, even after the block is removed
name    = "COURTESY_CFG"    # example
length  = 16                # bytes
sectors = [0x14013000, 0x14013800]
default = "zeros"           # leave out: no default
```

- **One file per node, not per image.** The images of a node share the work flash. Only a file that lists
  every user of it can show that two of them claim the same sector.
- **`host_tools/gen_nvm_cfg.py`** writes the node's `nvm_cfg_gen.c` and `.h`. They are committed, so a
  firmware build needs no Python. `--check` fails CI when they are out of date.
- **It refuses a bad layout** and names the rule: a sector outside the region, not aligned, closer than
  `min_spacing` to another one or used twice (reserved sectors included); a duplicate or zero ID; data
  that does not fit in a sector with its four words of overhead; not exactly two sectors; an unknown
  key; a default on a block marked `loss_must_be_noticed = true`.
- **The reserved sectors cannot drift.** Until step 1d the freshness store's addresses are also macros in each
  node's `secoc_app.c`. A host test reads both and fails when the layout and the code differ.
- **Is the list complete?** Checked on 2026-12-26: in our own code only the freshness store uses the work flash,
  on both nodes; the bootloader does not. The same host test fails when another source file starts to.
- **`sector_size` for Node B is still an assumption** (ADR-0024 V1). It only decides whether a record fits. The
  record of the first block is 32 bytes, and `min_spacing` keeps two sectors apart up to 2 KB.
- **Addresses are written by hand, never assigned by the tool.** An assigned address can move when a
  block is added, and a node with saved data would then read the wrong sector after an update. Moving a
  block is a migration (step 1c).

In step 1a a layout has one block. The tool already checks every sector in the file, but more than one
`[[block]]` is refused until step 1c.

## Integration into both nodes

Its CRs are added to `docs/crs/ADR-0028.toml` once the host part is scored: the event (D7), the port's lock (V1),
the erase time (V2), the bench switch (D8) and the check that one file per node includes `nvm.h` (D6).

| | Node A (CM4) | Node B (CM7) |
|---|---|---|
| Sectors | `CY_WFLASH_SM_SBM_BASE` + 4 KB and + 6 KB | same offsets |
| Buffers | plain RAM | plain RAM; the port's scratch stays non-cacheable (ADR-0018 D6) |

*Table 6 — Placement. 2 KB apart, so the unverified sector size of Node B (ADR-0024 V1) doesn't matter.*

**To solve or verify there:**

- **V1 — the port is shared.** The NVM and the freshness store use the same DMA channel and scratch
  buffer. Every port call needs one lock around it. Today only the freshness store's commit is
  serialized (ADR-0024 D5).
- **V2 — an erase may delay SecOC.** The CM0+ runs the flash erase *and* computes the MACs. The
  freshness store erases almost only at boot; the NVM erases while frames are running. The MAC
  timeout is **10 ms** (`CRYPTO_MAC_TIMEOUT_MS`): an erase that holds the CM0+ longer than that makes
  SecOC drop good frames. Measure the longest erase on both nodes, *T*, with MACs running, before any node
  writes at run time. Then:

  | *T* | Decision |
  |---|---|
  | up to 5 ms | write at any time |
  | 5 to 50 ms | raise `CRYPTO_MAC_TIMEOUT_MS` to *T* + 5 ms, for every frame. This changes ADR-0021 D7, so it needs its own entry there and the SecOC bench regression. Freshness is a counter, not a time, so it is not affected |
  | more than 50 ms | no writes while frames run: save only before a planned reset or shutdown |

  *Table 7 — When a write may run. The limits are a proposal until T is measured: 5 ms is half of today's timeout,
  50 ms half of the frame cycle.* The task that calls `nvm_main()` is blocked for *T* as well. That is its
  worst case, and step 2a's task monitoring must allow for it.

## Consequences

- (+) One power loss can never lose a good block, and the argument fits in Figure 1.
- (+) The caller never waits for a whole write.
- (+) The behaviour has a public reference. We only have to explain the layout and D3.
- (−) Twice the flash and twice the erases of a single copy. One erase per copy and save: with 250 000
  cycles, that is about 68 saves a day for 10 years. More needs step 1c.
- (−) `nvm_main()` still blocks for one whole erase, because the HAL does (Table 7).
- (−) RAM: one record buffer (128 bytes at most) plus one step buffer (32 bytes).
- (−) One broken sector stops all saving (D4, step 3). Each save reports *failed*, and the last good value
  stays readable.
- (−) **Several faults can still age the value.** Erasing the second copy fails and leaves the old record
  intact, its repair fails as well, and the newer copy later goes bad: the old value is returned, with
  *redundancy lost*. Accepted: it takes three separate faults.
- (−) **A copy can go bad silently between two boots.** Both are checked at the first job after each reset, and
  nothing checks them in between. The endurance (250 000 cycles) and retention (10 years) figures are from
  the TRM; whether they hold *together* has to be read in the datasheet.
- (−) **No protection against tampering.** The checksum finds faults, not attackers: whoever can write the
  flash can put back an old record with a valid checksum. Fine for a comfort setting. Step 1d has to add
  something for the SecOC epochs (a MAC over the record, or a counter that only goes up). Until then
  `loss_must_be_noticed` protects against a silent default, not against an old record put back on purpose.

## Alternatives considered

- **Reuse the freshness store's scheme** (ADR-0024: two slots, each save goes to the older one). Half
  the erases, and just as safe against a power loss. Not chosen: after a save, the other slot holds the
  *previous* value, so one decayed sector brings an old value back. With two equal copies it doesn't.
- **Plain AUTOSAR read order, no sequence number.** Closer to the text. Rejected: Table 3.
- **Go on with the second copy after the first one failed,** as AUTOSAR does. Saves keep working with one bad
  sector. Rejected by the owner: D4, step 3.
- **Three sectors, used in turn** (a small log). The old value survives every write, also after a failed one,
  and the wear is spread. Not chosen for 1a: half as much flash again and more to scan at boot. It is the
  natural start for step 1c.
- **A single copy.** Rejected: an interrupted write loses the old value (`phase-2.md` section 7).
- **A synchronous write,** as the freshness store has. Simplest to use. Rejected: the caller would block
  for two erases, and AUTOSAR uses jobs. A caller that must wait can poll the result.
- **Repair in the background after the result.** The first read after a power loss would be faster.
  Rejected for 1a: a request arriving during the repair needs a rule for stopping it.
- **The layout as JSON or XML.** JSON has no comments and no hex numbers, and both matter when a file is
  mostly addresses. XML is closest to AUTOSAR's own format, but long and hard to review. TOML has both,
  is in Python's standard library, and is already used for `stack_bound.toml`.
- **A config struct written by hand.** No tool to build, and enough for one block. Rejected: nothing would
  check it against the freshness store's sectors.
- **Vendor EEPROM-emulation middleware.** Rejected: building this is the point of step 1a.

## Traceability

- Serves **REQ-NVM-001** (D2, D4, D5), **-002** (D3, D4), **-003** (D2, D4), **-004** (D2, D5),
  **-005** (D3, D5), **-006** (D2), **-007** (D1), **-008** (D5), **-009** (D4, D6), **-010** (D9), **-011** (D3, D4).
- Builds on ADR-0024 D3 and D4 (fault-safe read, blank check), ADR-0004 (config over `#ifdef`).
