# NVM requirements — `REQ-NVM-001..011`

**Status:** draft for the owner's review (2026-12-26). Scope: **Phase 2 step 1a**, one redundant block
that survives power loss (`docs/project/phase-2.md`).

Normative requirements for the NVM in `shared/eeprom_emu`, the common package both nodes use.
"shall" is normative. The design is ADR-0028 (proposed). "Rule" and "decision" below
mean `phase-2.md` section 7.

**On silicon** and **Observed by** follow the rules in `secoc.md`. Step 1a is scored on the host. The
bench evidence and the contract event come with the integration into both nodes.

## Reference: AUTOSAR Fee and NvM

The behaviour follows two AUTOSAR Classic Platform documents, release R22-11 (owner, 2026-12-26):
*Specification of Flash EEPROM Emulation* (document 286) and *Specification of NVRAM Manager*
(document 33). The split is theirs too: **Fee** stores copies in flash and says whether a copy is
good; **NvM** sits on top, handles the two copies and supplies the default value.

Where this file is silent, the two documents decide. We differ in two
places: a sequence number shows which copy is newer (ADR-0028 D3), and a write never touches the only good
copy when the first one has failed (D4). This is a small subset, written from scratch with
our own names. It is **not** an AUTOSAR implementation and shall not be called one. AUTOSAR leaves the
flash layout to the implementer, so the layout is our design (ADR-0028).

**Words used here**

| Word | Meaning |
|---|---|
| **block** | one value of fixed size, saved and read as a whole |
| **copy** | one of the two places in flash that hold the block |
| **good / damaged copy** | complete and passing its check / anything else: never written, half-written, or gone bad later |
| **saved** | the write job finished with the result *ok* |
| **interrupted** | power was lost, or the node was reset, before the job had a result |

## Coverage matrix

| ID | Requirement (short) | Traces | Verified by | On silicon | Observed by |
|---|---|---|---|---|---|
| REQ-NVM-001 | A read gives bytes from exactly one write, or the default, never a mix | ADR-0028 D2, D4, D5 | ⏳ step 1a | deferred — integration into both nodes, after step 1a is scored | n/a — host-only in step 1a; at the integration `NVM_JOB` in the first job after the reset (ADR-0028 D7) |
| REQ-NVM-002 | "Saved" is reported only when the value is durable and checked | ADR-0028 D3, D4 | ⏳ step 1a | deferred — integration into both nodes, after step 1a is scored | n/a — host-only in step 1a; at the integration `NVM_JOB` in the first job after the reset (ADR-0028 D7) |
| REQ-NVM-003 | The block is redundant: two copies, never both at risk in one write | ADR-0028 D2, D4 | ⏳ step 1a | deferred — integration into both nodes, after step 1a is scored | n/a — host-only in step 1a; at the integration `NVM_JOB` in the first job after the reset (ADR-0028 D7) |
| REQ-NVM-004 | Every read reports a result; damaged data is never handed out as good | ADR-0028 D2, D5 | ⏳ step 1a | deferred — integration into both nodes, after step 1a is scored | n/a — host-only in step 1a; at the integration `NVM_JOB` in the first job after the reset (ADR-0028 D7) |
| REQ-NVM-005 | Losing one copy is reported and repaired | ADR-0028 D3, D5 | ⏳ step 1a | deferred — integration into both nodes, after step 1a is scored | n/a — host-only in step 1a; at the integration `NVM_JOB` in the first job after the reset (ADR-0028 D7) |
| REQ-NVM-006 | No content of the flash can fault the CPU | ADR-0028 D2 | ⏳ step 1a | deferred — integration into both nodes, after step 1a is scored | n/a — host-only in step 1a; at the integration `NVM_JOB` in the first job after the reset (ADR-0028 D7) |
| REQ-NVM-007 | One hardware-independent package; it touches only the sectors in its config | ADR-0028 D1 | ⏳ step 1a | deferred — integration into both nodes, after step 1a is scored | structural — flash only through `hal_flash_if_t`, addresses only from the config; the host fake sees every access |
| REQ-NVM-008 | No good copy: the default value, if configured, and the result says so | ADR-0028 D5 | ⏳ step 1a | deferred — integration into both nodes, after step 1a is scored | n/a — host-only in step 1a; at the integration `NVM_JOB` in the first job after the reset (ADR-0028 D7) |
| REQ-NVM-009 | Reads and writes are jobs, one at a time | ADR-0028 D4, D6 | ⏳ step 1a | deferred — integration into both nodes, after step 1a is scored | n/a — host-only in step 1a; at the integration `NVM_JOB` in the first job after the reset (ADR-0028 D7) |
| REQ-NVM-010 | Each node's layout is one TOML file; a tool checks it and generates the C config | ADR-0028 D9 | ⏳ step 1a | n/a — a host tool, not target behaviour | structural — the generator refuses a bad layout, and its `--check` runs in CI |
| REQ-NVM-011 | A failed write is reported, and the last saved value stays the answer | ADR-0028 D3, D4 | ⏳ step 1a | deferred — integration into both nodes, after step 1a is scored | n/a — host-only in step 1a; at the integration `NVM_JOB` with the result *failed* (ADR-0028 D7) |

## Requirements

### REQ-NVM-001 — never a mix
The bytes a successful read gives shall all come from **one** write of that block, or all be its default
(REQ-NVM-008). This shall hold when power is lost at any erase or program step. *(Rule 1.)*

### REQ-NVM-002 — "saved" means durable
A write job shall end with *ok* only after the whole new value is in flash in at least one copy **and**
has been read back and checked. From then on no read shall return an earlier value, also after a reset,
a power loss, or **one** flash fault. *(Rule 2; SWS_NvM_00284.)*

### REQ-NVM-003 — two copies
The block shall be kept in two copies in separate flash sectors. The **current** copy is the good one
that was written last. A write shall update both, one after the other, starting with the copy that is **not** current. The second copy shall not be touched before
the work on the first has ended. If the first copy fails while the other is good, the other shall not be
touched at all. *(Decision 3; SWS_NvM_00001, 00760, 00761.)*

So the only good copy is never at risk. A power loss during a write leaves a good copy: a later read returns either the last saved value or the complete new one.

### REQ-NVM-004 — every read reports a result
A copy shall count as damaged from the start of its write until that write has ended successfully. A
read shall end with one of these results:

| Result | When | Value |
|---|---|---|
| **ok** | at least one copy is good | from the current copy |
| **default restored** | both copies are damaged and the block has a default | the default |
| **integrity failed** | both copies are damaged and there is no default | none; the caller shall not use the buffer |

A block that was never written is not a separate case: both copies count as damaged. *(Rule 3;
SWS_Fee_00023, 00153, 00154, SWS_NvM_00199, 00279, 00657, 00358.)*

### REQ-NVM-005 — loss of redundancy
When a read finds only one good copy, or two good copies from different writes, it shall use the
current one, report *loss of redundancy* next to the result *ok*, and write its value
to the other copy, **once per boot**. A failed repair shall be reported
and shall not harm the good copy. *(Decision 3; SWS_NvM_00531, 00546, 00868.)*

### REQ-NVM-006 — no flash content faults the CPU
Erased, half-written or decayed flash shall never cause a CPU fault. The NVM shall read flash only
through the interface's fault-safe read, after a blank check. *(ADR-0024 D3, D4; SWS_Fee_00187.)*

### REQ-NVM-007 — one package, its own sectors
The NVM shall be one hardware-independent package for both nodes. It shall reach flash only through
`hal_flash_if_t` and include no vendor header. What differs per node shall be configuration data. It
shall never erase, program or read a sector outside its configuration; a configuration that cannot
work (missing function, sectors not aligned or not distinct) shall be refused before any flash access.
It shall be initialised once: a second initialisation shall be refused and change nothing, also while a job
is pending.
*(Decision 1, ADR-0001, ADR-0004.)*

### REQ-NVM-008 — default value
A block may have a default value in its configuration. It shall be used as REQ-NVM-004 says. Returning
the default shall not change the flash; it is only stored when the caller writes it. *(Decision 4;
SWS_NvM_00657, 00172.)*

**A block whose loss must be noticed shall have no default.** The SecOC freshness store is one (step
1d): a default epoch would let old messages be replayed (ADR-0024 D3).

### REQ-NVM-009 — reads and writes are jobs
A read or write request shall return at once with *accepted* or *not accepted*. The work shall be done
in steps by a function the application calls regularly. The result shall be *pending* until the job
ends, and readable afterwards. While a job is pending, every other request shall not be accepted and
shall change nothing. *(Decision 4;
SWS_Fee_00022, 00025, 00026, 00172, 00174, SWS_NvM_00213.)*

*Accepted* is not *saved*: only the result says so (REQ-NVM-002). A caller that needs the value to be
durable before it goes on waits for the result.

### REQ-NVM-010 — the layout file and its generator
Each node shall have exactly one layout file. It shall list every user of the work flash, also those that
are not NVM blocks. The node's NVM configuration shall be generated from it and shall not be edited by
hand. The generator shall refuse a layout that breaks a rule in ADR-0028 D9, name the rule and the entry,
and write nothing. The same layout shall always give the same files. CI shall fail when the committed
files do not match the layout. *(Decision 5; ADR-0004.)*

### REQ-NVM-011 — a failed write
A write shall end with *failed* when its first copy failed while the other one was good, or when both copies
failed. After a *failed* write, reads shall return the last saved value until the next reset. After the reset
they shall return the last saved value or the value of the failed write, never a mix. A later successful write
shall win over every earlier one, failed or not, also after a reset. *(Rules 1 and 2; decision 3.)*

## Not in step 1a

More than one block, blocks with a single copy (AUTOSAR's *native* type: an interrupted write loses the
old value and gives the default), wear levelling and a changed data layout (step 1c), the freshness
store's move (step 1d), and these AUTOSAR features: a job queue, write retries, cancelling a job,
invalidating a block, immediate data, datasets, reading or writing all blocks at once.
