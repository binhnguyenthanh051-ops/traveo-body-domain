# ADR-0028: NVM — one redundant block in work flash, after AUTOSAR Fee and NvM (Phase 2, step 1a)

**Status:** proposed · **Date:** 2026-12-26

> Owns the design of the NVM in `shared/eeprom_emu`: what a copy looks like in flash, how a write
> survives a power loss, what a read reports, and how the work is split into steps. It covers **one**
> redundant block. Many blocks, wear levelling and layout changes are step 1c; moving the freshness
> store (ADR-0024) in is step 1d. Requirements: `docs/requirements/nvm.md` (REQ-NVM-001..010).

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
node's layout file (D9):
the flash interface, the two sector addresses, the block's ID and length, the optional default, two
buffers and the largest read or program size per step.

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

**Owner decision (2026-12-26):** this is our one addition to the AUTOSAR behaviour.

AUTOSAR reads the first copy and uses the second only when the first is damaged. That is not enough for
REQ-NVM-002:

| Case | Without `seq` | With `seq` |
|---|---|---|
| Erasing copy A fails and leaves its old record intact; copy B is written; the job says *ok*. Then a reset. | A is read: **an old value after "saved"** | B is newer: B is read, A is repaired |
| Power is lost between the two copies: A old, B new, both good. | A is read, and the difference is never noticed | B is read, A is repaired |

*Table 3 — Why both copies are checked.*

So the first job after a reset checks **both** copies. The good copy with the higher `seq` is
**current**. A write uses `seq + 1`, or 1 when no copy is good. A u32 cannot wrap in practice: the
flash is worn out after 250 000 erases.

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
3. Then the second copy, **also when the first one failed** (SWS_NvM_00760, 00284).
4. *ok* when at least one copy was written and checked. If only one was, *loss of redundancy* is
   reported with it. *failed* when neither was.

`nvm_write()` copies the caller's value into the NVM's own buffer before it returns. The caller may
change its variable at once, and a value can't change halfway through a write (REQ-NVM-001).

### D5. Read: check, repair, and fall back to the default

| Copies found | Result | Value | Then |
|---|---|---|---|
| both good, same `seq` | ok | current copy | — |
| both good, different `seq` | ok + redundancy lost | the newer one | repair the older |
| one good | ok + redundancy lost | the good one | repair the damaged |
| none good, default configured | default restored | the default | flash is not changed |
| none good, no default | integrity failed | none | flash is not changed |

*Table 4 — What a read does.*

- **The repair is part of the read job.** The result stays *pending* until it is finished, so no
  background work can collide with the next request. A failed repair does not change the *ok*.
- **At most one repair attempt per boot,** so a dying sector is not erased at every read.
- The redundancy state is one of *intact*, *repaired* or *lost*.
- The caller's buffer is written once, when the job ends with a value. Otherwise it is not touched.

### D6. The interface

```c
nvm_status_t     nvm_init(const nvm_cfg_t *cfg);   /* checks the config; no flash access */
bool             nvm_read(uint8_t *dst);           /* true = accepted */
bool             nvm_write(const uint8_t *src);    /* true = accepted, not yet saved */
void             nvm_main(void);                   /* one step of the running job */
nvm_result_t     nvm_result(void);                 /* PENDING, OK, FAILED, DEFAULT, INTEGRITY */
nvm_redundancy_t nvm_redundancy(void);             /* INTACT, REPAIRED, LOST */
```

One call of `nvm_main()` does **at most one** of these: one erase, one program or one read of up to the
configured step size (32 bytes on both nodes), or one blank check. A full 128-byte record then takes
about 10 steps per copy, 20 per write.

The package has no lock. All calls come from **one** task, as the node app arranges.

### D7. Seen on the bench through one contract event

`LOG_EVT_NVM_JOB` (contract, storage range `0x05xx`), once per finished job:

- `arg0` = `seq` of the current copy, 0 if none
- `arg1` = result, redundancy state and whether it was a read or a write

`seq` goes up by one per save, so a capture across power cycles shows what survived. The event and its
row in `events.csv` come with the integration into the nodes, not with the host-scored part of step 1a.

### D8. Tested by cutting power at every step

The host fake (`wflash_fake`) already models erased and half-written words and a power loss after any
number of steps. The tests run each write once per possible cut, in both of the fake's modes for a
half-written word, then reset and read. The fake moves out of `shared/secoc_store/tests` first, so both
stores can use it.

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
- **Addresses are written by hand, never assigned by the tool.** An assigned address can move when a
  block is added, and a node with saved data would then read the wrong sector after an update. Moving a
  block is a migration (step 1c).

In step 1a a layout has one block. The tool already checks every sector in the file, but more than one
`[[block]]` is refused until step 1c.

## Integration into both nodes

| | Node A (CM4) | Node B (CM7) |
|---|---|---|
| Sectors | `CY_WFLASH_SM_SBM_BASE` + 4 KB and + 6 KB | same offsets |
| Buffers | plain RAM | plain RAM; the port's scratch stays non-cacheable (ADR-0018 D6) |

*Table 5 — Placement. 2 KB apart, so the unverified sector size of Node B (ADR-0024 V1) doesn't matter.*

**To solve or verify there:**

- **V1 — the port is shared.** The NVM and the freshness store use the same DMA channel and scratch
  buffer. Every port call needs one lock around it. Today only the freshness store's commit is
  serialized (ADR-0024 D5).
- **V2 — an erase may delay SecOC.** The CM0+ runs the flash erase *and* computes the MACs. The
  freshness store erases almost only at boot; the NVM erases while frames are running. The MAC
  timeout is **10 ms** (`CRYPTO_MAC_TIMEOUT_MS`): an erase that holds the CM0+ longer than that makes
  SecOC drop good frames. Measure the erase time on both nodes before choosing when a write may run.

## Consequences

- (+) One power loss can never lose a good block, and the argument fits in Figure 1.
- (+) The caller never waits for a whole write.
- (+) The behaviour has a public reference. We only have to explain the layout and D3.
- (−) Twice the flash and twice the erases of a single copy. One erase per copy and save: with 250 000
  cycles, that is about 68 saves a day for 10 years. More needs step 1c.
- (−) `nvm_main()` still blocks for one whole erase, because the HAL does.
- (−) RAM: one block for the value being written, plus one step buffer.
- (−) **Two faults at once can still lose or age the value:**
  - The first copy fails to write, and power is lost while the second is written: both copies are
    damaged, and the default is used.
  - An erase fails and leaves the old record intact, the repair fails as well, and the newer copy later
    goes bad: the old value is returned, with *redundancy lost*.

  Accepted: each needs a flash fault plus a second event.

## Alternatives considered

- **Reuse the freshness store's scheme** (ADR-0024: two slots, each save goes to the older one). Half
  the erases, and just as safe against a power loss. Not chosen: after a save, the other slot holds the
  *previous* value, so one decayed sector brings an old value back. With two equal copies it doesn't.
- **Plain AUTOSAR read order, no sequence number.** Closer to the text. Rejected: Table 3.
- **Stop after the first copy fails.** The old value stays untouched. Not chosen: one bad sector would
  then block every later save, although the other sector still works. AUTOSAR continues too.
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
  **-005** (D3, D5), **-006** (D2), **-007** (D1), **-008** (D5), **-009** (D4, D6), **-010** (D9).
- Builds on ADR-0024 D3 and D4 (fault-safe read, blank check), ADR-0004 (config over `#ifdef`).
