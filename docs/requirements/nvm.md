# NVM requirements — `REQ-NVM-001..019`

**Status:** accepted by the owner with ADR-0028 (2026-12-28). Scope: **Phase 2, storage.**
Slice 1 (Fee) is step 1a, slice 2 (NvM) is step 1c (`docs/project/phase-2.md`).

Normative requirements for the NVM in `shared/eeprom_emu`, the common package both nodes use. "shall" is normative. The design is
in `docs/architecture/nvm.md`, the reasons are in ADR-0028. "Rule" and "decision" below mean `phase-2.md` section 7.

**On silicon** and **Observed by** follow the rules in `secoc.md`. Slice 1 is scored on the host. The bench evidence and the
contract event come with the integration into both nodes.

## Reference: AUTOSAR Fee and NvM

The behaviour follows two AUTOSAR Classic Platform documents, release R22-11 (owner, 2026-12-26): *Specification of Flash EEPROM
Emulation* (document 286) and *Specification of NVRAM Manager* (document 33). Where this file, ADR-0028 and the architecture page
are silent, the two documents decide.

We differ on purpose: an interrupted save leaves the old value readable (D4), each block has its own version (D12), and *no data* and
*lost* are two results. This is a small subset, written from scratch with our own names. It is **not** an AUTOSAR implementation and
shall not be called one.

**Words used here**

| Word | Meaning |
|---|---|
| **block** | one value with an ID, saved and read as a whole |
| **bank** | half of the area; one is active, the other is empty or being filled |
| **saved** | the save finished with the result *ok* |
| **lost** | it was saved once, and is damaged now |
| **interrupted** | power was lost, or the node was reset, before the job had a result |

## Coverage matrix

| ID | Requirement (short) | Traces | Verified by | On silicon | Observed by |
|---|---|---|---|---|---|
| REQ-NVM-001 | A read gives bytes from exactly one save, never a mix | ADR-0028 D2, D4 | ⏳ slice 1 | deferred — integration into both nodes, after slice 1 is scored | n/a — host-only in slice 1; at the integration `NVM_JOB` in the first job after the reset (ADR-0028 D7) |
| REQ-NVM-002 | *Saved* is reported only when the value is durable and checked | ADR-0028 D4 | ⏳ slice 1 | deferred — integration into both nodes, after slice 1 is scored | n/a — host-only in slice 1; at the integration `NVM_JOB` in the first job after the reset (ADR-0028 D7) |
| REQ-NVM-003 | The old value stays until the new one is complete | ADR-0028 D4, D5 | ⏳ slice 1 | deferred — integration into both nodes, after slice 1 is scored | n/a — host-only in slice 1; at the integration `NVM_JOB` in the first job after the reset (ADR-0028 D7) |
| REQ-NVM-004 | Every read reports a result; damaged data is never handed out as good | ADR-0028 D3, D6 | ⏳ slice 1 | deferred — integration into both nodes, after slice 1 is scored | n/a — host-only in slice 1; at the integration `NVM_JOB` in the first job after the reset (ADR-0028 D7) |
| REQ-NVM-005 | Chosen blocks are kept in two copies | ADR-0028 D13 | ⏳ slice 2 | deferred — slice 2 | n/a — slice 2 |
| REQ-NVM-006 | No content of the flash can fault the CPU | ADR-0028 D6 | ⏳ slice 1 | deferred — integration into both nodes, after slice 1 is scored | n/a — host-only in slice 1; at the integration `NVM_JOB` in the first job after the reset (ADR-0028 D7) |
| REQ-NVM-007 | One hardware-independent package; it touches only its own area | ADR-0028 D1, D6, D14 | ⏳ slice 1 | deferred — integration into both nodes, after slice 1 is scored | structural — flash only through `hal_flash_if_t`, addresses only from the config; the host fake sees every access |
| REQ-NVM-008 | Nothing usable: the default value, if configured, and the result says so | ADR-0028 D12 | ⏳ slice 2 | deferred — slice 2 | n/a — slice 2 |
| REQ-NVM-009 | Reads and saves are jobs, one at a time per area | ADR-0028 D6 | ⏳ slice 1 | deferred — integration into both nodes, after slice 1 is scored | n/a — host-only in slice 1; at the integration `NVM_JOB` in the first job after the reset (ADR-0028 D7) |
| REQ-NVM-010 | Each node's layout is one TOML file; a tool checks it and generates the C config | ADR-0028 D9 | ⏳ slice 2 | n/a — a host tool, not target behaviour | structural — the generator refuses a bad layout, and its `--check` runs in CI |
| REQ-NVM-011 | A failed save is reported, and the last saved value stays the answer | ADR-0028 D4 | ⏳ slice 1 | deferred — integration into both nodes, after slice 1 is scored | n/a — host-only in slice 1; at the integration `NVM_JOB` with the result *failed* (ADR-0028 D7) |
| REQ-NVM-012 | A bank switch loses no block, also one this software does not know | ADR-0028 D5 | ⏳ slice 1 | deferred — integration into both nodes, after slice 1 is scored | n/a — host-only in slice 1; at the integration `NVM_JOB` in the first job after the reset (ADR-0028 D7) |
| REQ-NVM-013 | After a power loss, every start gives the same answer | ADR-0028 D10 | ⏳ slice 1 | deferred — integration into both nodes, after slice 1 is scored | n/a — host-only in slice 1; at the integration `NVM_JOB` in the first job after the reset (ADR-0028 D7) |
| REQ-NVM-014 | The flash format is frozen with the first release | ADR-0028 D2, D11 | ⏳ slice 1, the bootloader's reader in slice 3 | deferred — integration into both nodes, after slice 1 is scored | structural — a test compares the bytes with a fixed image |
| REQ-NVM-015 | Data of another version is recognised, and converted if possible | ADR-0028 D12 | ⏳ slice 2 | deferred — slice 2 | n/a — slice 2 |
| REQ-NVM-016 | In read-only mode the flash is never changed | ADR-0028 D6, D11 | ⏳ slice 1 | deferred — integration into both nodes, after slice 1 is scored | structural — the host fake counts every erase and program call |
| REQ-NVM-017 | Erases run only when the application allows them | ADR-0028 D6 | ⏳ slice 1 | deferred — integration into both nodes, after slice 1 is scored | n/a — host-only in slice 1; at the integration `NVM_JOB` in the first job after the reset (ADR-0028 D7) |
| REQ-NVM-018 | The bootloader treats shared values as untrusted input | ADR-0028 D11 | ⏳ slice 3 | deferred — slice 3 | n/a — slice 3 |
| REQ-NVM-019 | A broken area can be cleared, but only on request | ADR-0028 D15 | ⏳ slice 1 | deferred — integration into both nodes, after slice 1 is scored | n/a — host-only in slice 1; at the integration `NVM_JOB` with the kind *clear* (ADR-0028 D7) |

## Requirements

### REQ-NVM-001 — never a mix
The bytes a successful read gives shall all come from **one** save of that block. This shall hold when power is lost at any
erase or program step. *(Rule 1.)*

### REQ-NVM-002 — "saved" means durable
A save shall end with *ok* only after the whole new value is in flash **and** has been read back and checked. From then on no
read shall return an earlier value, also after a reset, a power loss or **one** flash fault. If that fault damages the value
itself, the read shall report *lost*. *(Rules 2 and 3; SWS_NvM_00284.)*

### REQ-NVM-003 — the old value stays
A save and a bank switch shall not change or erase the last saved value of any block before its successor is complete and
checked. After a power loss at any step, a read shall return the last saved value or the complete new one.

### REQ-NVM-004 — every read reports a result
A read shall end with one of the results in `docs/architecture/nvm.md`, Table 4. *No data* shall be reported only when the
block was never saved or was invalidated. A value that was saved and is damaged now shall be reported as *lost*, also after
a bank switch. *(Rule 3; SWS_NvM_00199, 00358.)*

### REQ-NVM-005 — two copies of chosen blocks
A block marked as redundant in the layout shall be kept in two copies in different sectors. When a read finds only one good
copy, it shall use it, report *loss of redundancy*, and write the other one again. *(SWS_NvM_00531, 00546.)*

### REQ-NVM-006 — no flash content faults the CPU
Erased, half-written or decayed flash shall never cause a CPU fault. The NVM shall read flash only through the interface's
fault-safe read, after a blank check. *(ADR-0024 D3, D4.)*

### REQ-NVM-007 — one package, its own sectors
The NVM shall be one hardware-independent package for both nodes. It shall reach flash only through `hal_flash_if_t` and
include no vendor header. It shall never access flash outside its configured area. A configuration that cannot work shall be
refused before any flash access. *(Decision 1, ADR-0001, ADR-0004.)*

### REQ-NVM-008 — default value
A block may have a default value. It shall be used only when the block has no data or is lost, and the result shall say so.
Returning it shall not change the flash. **A block whose loss must be noticed shall have no default,** for example the SecOC
epochs: a default epoch would let old messages be replayed (ADR-0024 D3). *(Decision 4; SWS_NvM_00657, 00172.)*

### REQ-NVM-009 — reads and saves are jobs
A request shall return at once with *accepted* or *not accepted*. The work shall be done in steps by a function the application
calls regularly; one call shall make at most one erase or program call. While a job is pending, every other request shall not be
accepted and shall change nothing. *(SWS_Fee_00022, 00025, 00174.)*

*Accepted* is not *saved*: only the result says so (REQ-NVM-002).

### REQ-NVM-010 — the layout file and its generator
Each node shall have exactly one layout file. It shall list every user of the work flash and every block. The generator shall
refuse a layout that breaks a rule of the architecture page (ARC-NVM-103, 104), name the rule and the entry, and write nothing. The same layout shall always
give the same files. CI shall fail when the committed files do not match. *(Decision 5; ADR-0004.)*

### REQ-NVM-011 — a failed save
A save that cannot be completed shall end with *failed*, after one more try in a fresh bank. Reads shall then return the last
saved value until the next successful save, also after a reset. *(Rules 1 and 2.)*

### REQ-NVM-012 — a switch loses no block
After a bank switch, every block that had data before shall have the same value, version and length, whether this software knows
its ID or not. If there are more IDs than the index can hold, the NVM shall report it and shall not switch.

### REQ-NVM-013 — the same answer at every start
After **one** power loss at any step, a value read after the next start shall be read after every later start too, until the
next save. This shall hold for flash words that read differently from start to start.

### REQ-NVM-014 — the format is frozen
The bytes in flash shall be exactly as in `docs/architecture/nvm.md`, section 4. From the first release on, every later software
shall read and write the same format, and the Fee code of every released bootloader shall read what the newest application
wrote.

### REQ-NVM-015 — versions and conversion
Every saved value shall carry the version of its data. When a block is found in another version, it shall be converted by the
block's own function. Without one, the read shall report *other version*, shall not use the default, and shall not change the
flash. Blocks that did not change shall keep their values in an update.

### REQ-NVM-016 — read-only mode
In read-only mode the NVM shall never erase or program, whatever it finds. It shall return the current value of every block, also
when the last bank switch or save was interrupted.

### REQ-NVM-017 — erases only when allowed
The NVM shall not start an erase while the application does not allow it. A save that needs one then shall end with a result that says
so, and the last saved value shall stay the answer. Reads shall not depend on the permission, except in the first start after a
power loss that left a decision open (ADR-0028 D10).

### REQ-NVM-018 — shared values are untrusted
The bootloader shall treat every value it reads from the application's area as untrusted input. It shall check the range and have a
safe value of its own. No such value shall influence which software may run.

### REQ-NVM-019 — clearing a broken area
The NVM shall offer a function that erases its whole area and makes it usable again, also when no active bank is found or the format is
unknown. It shall never do so by itself. The function shall not touch flash outside the area.

## Not planned now

A spare bank for a bad sector, cancelling a job, blocks that are written only once, and reading or writing all blocks with one call.
Space reserved for urgent saves comes with slice 4.
