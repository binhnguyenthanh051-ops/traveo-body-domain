# NVM software architecture

**Status:** accepted by the owner with ADR-0028 (2026-12-28) · the Fee is built and tested on the host (slice 1, `docs/crs/ADR-0028.toml`), not yet in any image

**Summary.** The NVM saves many small values in work flash. It has two layers, as in AUTOSAR: **NvM** knows what
the data means, **Fee** knows how to store it. Fee appends each save to a **bank**. When the bank is full, it
copies the newest values into a second bank and erases the first. A power loss at any moment leaves the old or
the new value, never a mix. An old bootloader can always read what a new application wrote.

Start here if you are new to the NVM. Sections 1 to 3 are enough to use it, 4 to 7 to change it. Section 8 is about
software updates, section 10 says where each idea comes from.

**Sentences with an ID such as `ARC-NVM-040` are binding.** The requirement they serve stands behind them. Everything else
explains. Which code and test belong to an ID is generated in [traceability.md](../traceability.md). The reasons for the design
are in ADR-0028.

## 1. The parts

![The NVM layers](img/nvm-layers.svg)

**Figure 1.** The layers. Dark bars are the interfaces: a call only crosses the bar below it. A feature sees only `nvm.h`.

**Table 1.** Who does what. The right column is what a reviewer checks.

| Part | Its job | It must not |
|---|---|---|
| **NvM** | default values, versions and conversion, a queue of requests, two copies for important blocks | know banks or addresses |
| **Fee** | save and find records by block ID, switch banks, recover after a power loss | know what a block means, or drop one it doesn't know |
| **fee_format** | turn a header or an entry into words and back, with checksums | call the flash |
| **Flash port** | erase, program, blank check, and a read that cannot fault | know the format |

- **[ARC-NVM-001]** Fee knows block IDs, versions and lengths, but not what a block means. NvM knows no bank and no address.
  (REQ-NVM-007)
- **[ARC-NVM-002]** Fee and NvM reach the flash only through `hal_flash_if_t` and include no vendor header. (REQ-NVM-007)
- **[ARC-NVM-003]** Fee accesses only the two banks of its area. `fee_init` refuses a configuration that can't work before
  it touches the flash. (REQ-NVM-007)

## 2. Interfaces

### 2.1 For a feature: `nvm.h`

```c
bool             nvm_read (nvm_id_t id, void *dst);
bool             nvm_write(nvm_id_t id, const void *src);
nvm_result_t     nvm_result(nvm_id_t id);
void             nvm_main(void);
bool             nvm_flush_done(void);    /* before a planned reset */
bool             nvm_clear(void);         /* erases everything: workshop or factory only */
```

- A request returns at once: `true` means accepted, **not** saved. `nvm_write` copies the value first.
- Each block has its own result, so two features can save at the same time.
- **Before a planned reset,** allow erases first and then wait for `nvm_flush_done()`. Without the permission it may never be true.
- `nvm_main()` is called by one task. The other functions are called from that task too: there is no lock inside.

**Table 2.** Results of a block.

| Result | Meaning | Value |
|---|---|---|
| `NVM_PENDING` | still working | not yet |
| `NVM_OK` | read, or saved and checked | the last saved one |
| `NVM_CONVERTED` | an older version was found and converted | converted |
| `NVM_DEFAULT` | nothing usable, the block has a default | the default |
| `NVM_OTHER_VERSION` | another version, and no conversion for it | none, flash unchanged |
| `NVM_LOST` | it was saved once, but is damaged now, and has no default | none |
| `NVM_NO_DATA` | never saved, and has no default | none |
| `NVM_FAILED` | not saved: the old value is still the answer. For a read: the flash could not be checked, ask again | the old one; none for a read |

- **[ARC-NVM-101]** NvM uses the default only when a block has no data or is lost. The result says so, and the flash is not
  changed. (REQ-NVM-008)
- **[ARC-NVM-102]** A block whose loss must be noticed has no default in the layout. (REQ-NVM-008)
- **[ARC-NVM-109]** NvM keeps a save that ended with `FEE_ERASE_NEEDED` in its queue, goes on with other blocks, and repeats
  it when erases are allowed. (REQ-NVM-017)

### 2.2 Between NvM and Fee: `fee.h`

```c
fee_init_t   fee_init(fee_t *f, const fee_area_t *area, const hal_flash_if_t *flash, fee_mode_t mode);
bool         fee_read (fee_t *f, uint16_t id, uint8_t *dst, uint16_t size);
bool         fee_write(fee_t *f, uint16_t id, uint8_t version, const uint8_t *src, uint16_t length);
bool         fee_invalidate(fee_t *f, uint16_t id);
bool         fee_clear(fee_t *f);          /* erases everything: workshop or factory only */
void         fee_main(fee_t *f);
fee_state_t  fee_state(const fee_t *f);    /* STARTING, IDLE, BUSY, BUSY_INTERNAL, BROKEN */
fee_result_t fee_result(const fee_t *f);   /* Table 4 */
fee_info_t   fee_info(const fee_t *f);     /* version and length found by the last read */
void         fee_allow_erase(fee_t *f, bool allowed);
bool         fee_erase_due(const fee_t *f); /* the other bank is not ready yet */
```

**Table 3.** What a caller must know.

| Topic | Rule |
|---|---|
| Mode | the bootloader uses `FEE_READ_ONLY`, the application the writing mode |
| Erase | right after `fee_init`, erases are not allowed. They may delay the SecOC MACs (section 7) |
| Size | Fee needs no list of blocks: the length comes with each write. 2048 bytes leave room for a certificate. A bank has at most 64 KB, because the place of the data has 16 bits |
| Buffers | `src` and `dst` stay valid and unchanged until the job ends. `dst` counts only with `OK` |

**Table 4.** Results of a Fee job.

| Result | Read | Write, invalidate |
|---|---|---|
| `FEE_NONE` | no job since the start | the same |
| `FEE_PENDING` | still working | still working |
| `FEE_OK` | the current value; `fee_info` has its version and length | saved and checked |
| `FEE_NO_DATA` | never saved, or invalidated | — |
| `FEE_LOST` | saved once, damaged now | — |
| `FEE_TOO_SMALL` | the value is longer than `size`; `fee_info` says how long. `dst` is not written | — |
| `FEE_FAILED` | a blank check failed, so nothing is known about the value. Ask again | not saved: the old value is still the answer |
| `FEE_ERASE_NEEDED` | — | not saved, because it needs an erase and none is allowed now. Try again when it is |

- **[ARC-NVM-010]** Fee runs one job at a time: a read, a save, an invalidation or a clear. A request during a job, or before the
  start has finished, is refused and changes nothing. (REQ-NVM-009)
- **[ARC-NVM-011]** One call of `fee_main` makes at most one erase or program call, or at most 8 reads and blank checks of
  up to 32 bytes each. (REQ-NVM-009)
- **[ARC-NVM-012]** Every job ends with one of the results in Table 4. (REQ-NVM-004)
- **[ARC-NVM-013]** `FEE_READ_ONLY` never erases or programs, whatever it finds. (REQ-NVM-016)
- **[ARC-NVM-014]** Fee starts an erase only while `fee_allow_erase` is on. A save that needs one while it is off ends with
  `FEE_ERASE_NEEDED`, and the last saved value stays the answer. So no job ever waits for the permission, and reads are
  never blocked by it. (REQ-NVM-017)
- **[ARC-NVM-015]** Version and length (1 to 2048 bytes) are stored with every value, and `fee_info` reports them after a
  read. (REQ-NVM-004)
- **[ARC-NVM-016]** `fee_erase_due` is true as long as the bank that is not active is not ready for a switch. (REQ-NVM-017)

### 2.3 Below Fee: `hal_flash_if_t`

It exists today (`shared/hal/include/hal.h`). Reading erased or half-written flash with the CPU can fault, so:

- **[ARC-NVM-020]** Fee reads the flash only with `read_checked`, and only where `blank_check` found it not blank. It never
  uses the plain `read`. (REQ-NVM-006)
- **[ARC-NVM-021]** Words 0 to 3 of an entry also count as damaged when the kind is unknown, the length or place is not
  allowed for the kind, or the data does not lie between the entry and the end of the bank, on a word boundary and below the
  data of all good entries before it. So Fee never reads outside the bank, whatever is in the flash. An entry with *no* in
  `DECIDED` sets no such limit: its data neither damages a later entry nor ends the search. (REQ-NVM-003, REQ-NVM-004,
  REQ-NVM-006, REQ-NVM-007)
- **[ARC-NVM-022]** A `blank_check` that returns an error says nothing about the flash: Fee never takes it for *blank* and never
  skips the place. A read then ends with `FEE_FAILED`, a save has a failed step, and a start ends in `BROKEN` and erases or
  programs nothing more. An error of `read_checked` counts as a damaged word. (REQ-NVM-002, REQ-NVM-004)

**Why a read fails and is not `FEE_LOST`.** The value may be perfectly good. NvM may use the default for a lost block, and would then
replace good data by it. Skipping the place would be worse: the read could return an older value as `FEE_OK`.

## 3. Using it

```c
nvm_write(NVM_ID_LIGHT, &light);          /* accepted: light may change again now */

/* later, in the same task */
if (nvm_result(NVM_ID_LIGHT) == NVM_FAILED) { /* tell someone: it is not saved */ }
```

To add a block, add it to `nvm_layout.toml` and run the generator:

```toml
[area.app]
banks     = [0x14000000, 0x14002000]
bank_size = 0x2000                  # frozen after the first release

[[block]]
id      = 3                         # never used again, even after the block is gone
name    = "LIGHT"
version = 2                         # raise it with every change of the data
length  = 8
default = "zeros"
readers = ["app"]                   # add "fbl" and the block is frozen
```

- **[ARC-NVM-103]** The layout file lists every user of the work flash, also those that are not NVM blocks. The generator
  refuses areas that overlap or are not aligned, an ID used twice and an unknown key. It then names the rule and the entry, and
  writes nothing. The same layout always gives the same files. (REQ-NVM-010)
- **[ARC-NVM-104]** CI compares the layout with the one of the last release: no reused ID, no changed length without a new
  version, no changed frozen block. The blocks of both layouts together are at most 64 and fill at most half a bank, counted as 24 bytes plus the padded length for each.
  (REQ-NVM-010)
- **[ARC-NVM-108]** A block that is no longer needed moves to the list of retired IDs in the layout. NvM invalidates the
  retired IDs at the start. A block the bootloader reads can't be retired. (REQ-NVM-010, REQ-NVM-012)

For a bank of 8 KB, half is 4096 bytes. The header, the empty entry and the largest possible save need 2144 bytes more, so a switch
always fits.

## 4. The flash format

### 4.1 One area, two banks

An **area** is two banks of the same size. One is **active**, the other is empty and ready.

![The work flash, one bank and one entry](img/nvm-flash-map.svg)

**Figure 2.** From the whole flash to one entry. Entries are written from the front, data from the back. Every entry has the
same size, so a damaged one never hides those after it. One empty entry always stays between the two.

**Table 5.** The bank header, 12 words (48 bytes).

| Word | Content |
|---|---|
| 0 – 3 | format `0x4645_4531`, bank number, bank size in bytes, CRC-32 of these three. **The active bank with the higher number wins** |
| 4 – 7 | the same again, so one bad word cannot lose a bank |
| 8 | `READY` = `0x5245_4459`: the erase has finished |
| 9 | `ACTIVE` = `0xAC71_AC71`: every value was copied and checked |
| 10 | `DECIDED`: yes = `0x5E77_1ED0`, no = `0xABA2_D02E` (6.2) |
| 11 | `SETTLED`: the decision of word 10 once more, programmed after it (6.2) |

**Table 6.** One entry, 6 words (24 bytes).

| Word | Content |
|---|---|
| 0 | length in bytes (16 bits, low half; 0 for kinds 2 and 3) · block ID (16) |
| 1 | place of the data (16 bits, low half: bytes from the start of the bank; 0 for kinds 2 and 3) · version (8) · kind (8, top): 1 data, 2 lost, 3 invalidated |
| 2 | CRC-32 of the data, with its padding. 0 when there is no data |
| 3 | CRC-32 of words 0 to 2 |
| 4 | `VALID`: `0xC0DE` in the high half, the block ID in the low half. The data is complete and checked |
| 5 | `DECIDED`: as in the bank header |

`READY`, `ACTIVE`, `VALID`, `DECIDED` and `SETTLED` are programmed later than the words before them, each in its own step (5.1, 5.2). Until then they
are blank (`0xFFFF_FFFF`).

**Example.** The exact bytes in flash, after every step is done. Bank number 7 with 8 KB; block 3 in version 2 with the five bytes `01` to
`05`, as the first data of the bank; block 4 in version 1, lost.

```text
bank header
  0000: 31 45 45 46 07 00 00 00 00 20 00 00 39 F0 D5 B4
  0010: 31 45 45 46 07 00 00 00 00 20 00 00 39 F0 D5 B4
  0020: 59 44 45 52 71 AC 71 AC D0 1E 77 5E D0 1E 77 5E
entry with data
  0030: 05 00 03 00 F8 1F 02 01 82 EA DD 7A A9 69 92 A2
  0040: 03 00 DE C0 D0 1E 77 5E
entry of a lost value
  0048: 00 00 04 00 00 00 01 02 00 00 00 00 D0 E6 A2 C3
  0058: 04 00 DE C0 D0 1E 77 5E
data of block 3
  1FF8: 01 02 03 04 05 00 00 00
```

- **[ARC-NVM-030]** The bank header is stored as in Table 5 and in the example. (REQ-NVM-014)
- **[ARC-NVM-031]** An entry is stored as in Table 6 and in the example. Its data is padded with zeros to full words.
  (REQ-NVM-014)
- **[ARC-NVM-032]** Entries are appended from the front of the bank, data from the back. At least one blank entry stays
  between them. (REQ-NVM-014)
- **[ARC-NVM-033]** All words are little-endian, and all CRCs are CRC-32 (IEEE 802.3). (REQ-NVM-014)
- **[ARC-NVM-034]** An entry is complete when `VALID` or a *yes* in `DECIDED` is good, and `DECIDED` is not *no*. The
  current value of an ID is its newest complete entry in the active bank with the higher number. (REQ-NVM-002)
- **[ARC-NVM-035]** If the current value is damaged, the result is `FEE_LOST`. Fee never returns an older one instead.
  (REQ-NVM-002, REQ-NVM-004)

The order in the bank replaces a sequence number per record. The format is frozen with the first release, because an old
bootloader must be able to read it for years.

### 4.2 Place and size

**Table 7.** The work flash of both nodes. Bank size and place are frozen after the first release.

| | Node A (96 KB) | Node B (256 KB) |
|---|---|---|
| Large sectors, 2 KB each | 72 KB at `0x1400_0000`, unused today | 192 KB at `0x1400_0000`, unused today |
| Small sectors, 128 B each | 24 KB at `0x1401_2000`, SecOC freshness store | 64 KB at `0x1403_0000`, SecOC freshness store |
| **Application area** | 2 banks of 8 KB at `0x1400_0000` | the same |
| **Reserved for the bootloader** | 2 banks of 8 KB at `0x1400_4000` | the same, though Node B has no bootloader today |
| **Reserved for the CM0+ image** | 32 KB at `0x1400_8000` | the same |
| Free | 8 KB from `0x1401_0000` | 128 KB from `0x1401_0000` |

- **[ARC-NVM-036]** The application area is where Table 7 says, on both nodes. Its place and bank size never change after
  the first release. (REQ-NVM-007, REQ-NVM-014)
- **[ARC-NVM-037]** The two reserved areas are used by nobody else, also while they are empty. (REQ-NVM-007)

**Why the CM0+ gets its own area.** It is the security core. Its keys are compiled into its code today, and ADR-0020 D3 already
names a work-flash region of its own as the better place. It differs from the bootloader in two ways:

- **It runs at the same time as the application.** Two cores would then use the flash, so the flash port needs a lock between
  the cores, not only between tasks.
- **Its data may be secret.** The application must not read it (SMPU) or have it erased by the ROM (SWPU). The SWPU keeps its
  address ranges in the chip's own setup flash, so the place has to be known early. Each area starts at a multiple of its own
  size, so it fits one SMPU region.

**Why 32 KB.** Later it may hold certificates or a security log. With two banks of 16 KB, and blocks filling at most half a bank,
that is 8 KB of data at a time: for example four certificates of 1 KB and a log of 60 entries of 64 bytes. It is all that Node A
can give in one piece. When the freshness store has moved (slice 4), 24 KB of small sectors become free as well, for example for
a longer log.

Only the space is reserved. The lock, the protection and the first block come with the first CM0+ data, in their own ADR.

*To check:* the 2 KB sector size is from the TRM for Node A. For Node B it is from the driver's description only.

**What it costs.** A 16-byte block takes 40 bytes per save. With 10 such blocks, a bank holds about 190 saves before a
switch. That is about 95 million saves over 250 000 erases per bank (from the manual of Node A, with 10 years of retention; ADR-0024), against 250 000 in the one-block design.

## 5. How it works

### 5.1 A save

![The steps of a save and the result of a power cut](img/nvm-save.svg)

**Figure 3.** A save, and what a power cut at each step leaves. A save erases nothing.

- **[ARC-NVM-040]** A save programs words 0 to 3 of its entry, the data, `VALID` and `DECIDED`, in this order. Each is read
  back before the next one is programmed. (REQ-NVM-001, REQ-NVM-002)
- **[ARC-NVM-041]** `FEE_OK` is reported only after `VALID` was read back. (REQ-NVM-002)
- **[ARC-NVM-042]** A save programs nothing but its own entry and data, and erases nothing. If they don't fit, Fee switches
  the bank first (5.2). (REQ-NVM-003)
- **[ARC-NVM-043]** If a step fails before `VALID` is good, the entry gets *no* in `DECIDED`. Fee switches the bank and
  tries once more, then reports `FEE_FAILED`. An entry place that is still blank after that is not used up, because a
  search ends there: Fee blank-checks the whole entry, in a step of its own (ARC-NVM-011), and if it is blank, does not count
  it and does not move the limit of the data. If that check fails, the next save switches the bank first (ARC-NVM-022).
  (REQ-NVM-011)
- **[ARC-NVM-044]** New data ends where the lowest data of all good entries begins, also of those with *no* in `DECIDED`. If that
  place is not blank, Fee programs nothing there and switches the bank. (REQ-NVM-003)

### 5.2 A bank switch

![A bank switch in four pictures](img/nvm-bank-switch.svg)

**Figure 4.** Bank A is not touched before bank B is complete and active.

- **[ARC-NVM-050]** A switch copies the newest value of every ID it finds, with its version, whether this software knows the
  ID or not. (REQ-NVM-012)
- **[ARC-NVM-051]** A lost value is copied as an entry of kind *lost*. An invalidated ID is not copied. (REQ-NVM-004,
  REQ-NVM-012)
- **[ARC-NVM-052]** `ACTIVE` is programmed only after every copied entry was read back. Until then, the old bank is neither
  erased nor programmed. (REQ-NVM-003, REQ-NVM-012)
- **[ARC-NVM-053]** The index holds 64 IDs. A read of an ID that is not in it searches the entries of the bank instead. If a
  bank has data of more IDs (an invalidated ID is not counted), Fee starts no switch, and a save that needs one ends with
  `FEE_FAILED`. The same holds for a save whose entry and data would not fit even in an empty bank next to the copy of all
  live values: a switch could not help, and would only use up two erases. (REQ-NVM-012)
- **[ARC-NVM-054]** A bank is used as the target without an erase only if `READY` is good and every other word is blank.
  (REQ-NVM-003)
- **[ARC-NVM-055]** If a step fails in the target bank, Fee erases it and tries once more. If that fails too, the save ends
  with `FEE_FAILED` and the old bank stays active. (REQ-NVM-011)
- **[ARC-NVM-056]** After a switch, and after a start in writing mode that finds the other bank not ready, Fee erases that
  bank in advance, as soon as erases are allowed, then programs `READY`. This is not a job: a request is accepted between two
  sectors and done first. (REQ-NVM-017)
- **[ARC-NVM-057]** If that erase fails, Fee goes on saving in the active bank. It tries the erase again when the next
  switch needs the bank. (REQ-NVM-011)

Erasing in advance means that a later switch finds an empty bank ready. The erase of one sector can't be interrupted, so a request
that comes during it waits for its end.

More than 64 IDs can't happen with a layout that CI accepted (ARC-NVM-104). The rule makes sure that even then nothing is dropped
and everything can be read.

### 5.3 A start

1. Read both headers. The active bank with the higher number wins.
2. Settle what the last power loss left open (6.2).
3. Walk through the entries and note the newest one of each ID in RAM.

- **[ARC-NVM-060]** A bank is active when its header is valid, its decision is not *no*, and `ACTIVE` or a *yes* in `DECIDED` or
  `SETTLED` is good. The decision is what `SETTLED` says. If that is neither *yes* nor *no*, it is what `DECIDED` says. (REQ-NVM-013)
- **[ARC-NVM-068]** Bank 0 is also active if no bank is active by ARC-NVM-060, its header is valid with number 1, its decision is not *no*,
  it has an entry with good words 0 to 3 or a good `VALID`, and bank 1 has none. (REQ-NVM-003, REQ-NVM-013)
- **[ARC-NVM-061]** Without an active bank, Fee looks at every entry place of both banks. If one of them has good words 0 to
  3 or a good `VALID`, there may be data: the state is `BROKEN` and nothing is erased. Otherwise there is none, whatever the
  headers and marks hold. (REQ-NVM-004, REQ-NVM-013)
- **[ARC-NVM-066]** Without another format (ARC-NVM-062), an active bank or data, Fee formats bank 0 with number 1 in writing mode. If bank 0 is
  not blank, it is erased first, and the start waits until erases are allowed. (REQ-NVM-013, REQ-NVM-017)
- **[ARC-NVM-067]** For this erase, Fee first programs *no* into `DECIDED` and `SETTLED` of bank 0, each if it is blank, then erases the
  sectors, the one with the header last. The *no* waits for the permission too, and the erase goes on if programming it fails.
  (REQ-NVM-011, REQ-NVM-013)
- **[ARC-NVM-062]** If the header of either bank has a good CRC but another format, the state is `BROKEN`. In this state
  every request except `fee_clear` is refused, and nothing else erases or programs. This is checked before ARC-NVM-060, 061, 066
  and 068: Fee can't judge the entries of a format it doesn't know. (REQ-NVM-014)
- **[ARC-NVM-063]** Bank numbers go from 1 to `0xFFFF_FFFE`. A header with another number is not valid. In the last bank a
  save that doesn't fit ends with `FEE_FAILED`. (REQ-NVM-013)
- **[ARC-NVM-064]** `fee_clear` erases both banks and formats the area like a new chip. It is accepted in writing mode, in
  the states `IDLE`, `BUSY_INTERNAL` and `BROKEN`. It is a job: if erases are not allowed, it ends with `FEE_ERASE_NEEDED` and changes
  nothing. (REQ-NVM-019)
- **[ARC-NVM-065]** Fee never clears an area by itself, whatever it finds. (REQ-NVM-019)

In read-only mode, Fee never formats: a new chip simply has no data.

**Why the entries decide, and not the marks.** A power cut while a new chip is formatted leaves a half-written header or mark. That is not a
trace of data, and the next start must simply format again. Entries are what data leaves behind, and they stay readable when a header is
damaged.

**Why number 1 needs no mark.** Only a first format and `fee_clear` give the number 1; a switch gives 2 or more. An entry in such a bank was
saved after the format had finished, so it proves what the marks would say. Without this rule, two power cuts during the first format, in
`ACTIVE` and then in `DECIDED`, could make the area `BROKEN` after values were reported as saved.

**Why the header goes last, and the *no* before it.** A cut erase can leave a sector that reads blank but can't be programmed. No start can see
that. With the header still there, the next start knows that the bank is not finished and erases it again. The *no* covers a half-written
`ACTIVE`, which could look good at the next start and hide such a sector in an active bank.

**The way out of `BROKEN`.** All data is given up on purpose, so only a person may decide it: the application calls `nvm_clear()`
from a protected workshop or factory command, never from its normal start. After a power cut during `fee_clear`, the content is
undefined until it is called again and ends with `FEE_OK`. Other areas, and the freshness store, are not touched.

**Why both banks are checked for another format.** After its first switch, a newer software leaves one bank in the new format and
one in the old. An older software that looked only for banks it knows would return old values, and later erase the new ones. The
last bank number can't be reached by use: the flash is worn out after 250 000 erases. The rule is there for damaged or forged
headers.

## 6. When something goes wrong

### 6.1 Power loss and bad flash

**Table 8.** What the next start finds.

| Event | Result |
|---|---|
| Power loss before `VALID` | the old value |
| Power loss after `VALID` | the new value, also if *saved* was never reported |
| Power loss during a switch | the old bank, complete; the switch starts again |
| Power loss while a new chip is formatted | no data: it is formatted again |
| Power loss during an erase | no `READY`: the bank is erased again |
| One word of a saved value or its entry goes bad | that block is `LOST`, reported. All others are fine |
| One word of a bank header or of a mark goes bad | nothing lost: they are there twice |
| A sector can't be erased any more | saves go on until the active bank is full, then they end with `FAILED`. Everything stays readable |
| Saves are cut or fail again and again | each try uses up its entry and data; the next switch wins the space back |
| An entry points outside the bank | that block is `LOST`, and nothing outside is read |
| A newer format in one of the banks | `BROKEN`, nothing is changed. The way out is the newer software, or `nvm_clear()` |

### 6.2 Why there is a word `DECIDED`

A word whose programming was cut can read as written at one start and as blank at the next. Without a rule, a value could
appear, vanish and appear again. So the first start after a cut decides once and writes it down.

- **[ARC-NVM-070]** In writing mode, the start programs *yes* or *no* into a blank `DECIDED` of the last entry and of both
  bank headers, before the first answer. (REQ-NVM-013)
- **[ARC-NVM-071]** In writing mode, Fee copies everything into a clean bank before the first answer in two cases: the last entry is
  not complete (ARC-NVM-034), or a decision is not settled: the `DECIDED` of any entry, or a `SETTLED` that ARC-NVM-073 asks
  for, can't be read, reads as neither *yes* nor *no*, or does not read back as the decision just programmed. A blank `DECIDED` of an
  entry that is not the last one counts as not settled too: every save programs it (ARC-NVM-040), so only a cut or a failed step leaves
  it blank. What counts is how the words read at this start. If that needs an erase,
  the start waits until erases are allowed. If the copy can't be made (ARC-NVM-053, 055), Fee goes on in the active bank with the
  marks as they read. (REQ-NVM-002, REQ-NVM-013)
- **[ARC-NVM-072]** In read-only mode nothing is decided or programmed. ARC-NVM-034 applies to the marks as they read at
  this start. (REQ-NVM-016)
- **[ARC-NVM-073]** `SETTLED` repeats the decision of a bank header, and is programmed after `DECIDED`: by the first format, by a
  switch, and in writing mode by the start if it is blank, before the first answer. In the active bank it is *yes*. In the other bank
  the start asks for a *no*, but only if a header word other than `READY` is not blank there (`SETTLED` included), and the header is not
  valid or has a higher number than the active bank. A valid header with a lower number is the old bank: it can't win, so its `SETTLED`
  is left alone. What counts is how the words read at this start. (REQ-NVM-002, REQ-NVM-013)

**Why a bank decision is written twice.** One cut can leave `ACTIVE` half-written, and a second one, in the next start, `DECIDED`. If both
look good at the start after that, Fee sees nothing wrong and accepts saves. If both look blank later, the other bank wins and those saves
are gone. With `SETTLED`, the start that accepts saves has written one whole word itself, or it found a half-written `SETTLED` that reads
as good, and that takes a third cut in a row. `SETTLED` counts before `DECIDED`, because it is the later one: a half-written *no* in
`DECIDED` may still look good after a start has settled the bank with *yes*.

**Why an entry with *no* sets no limit.** Words 0 to 3 of a cut save can look damaged at one start and good at a later one. While they look
damaged, the next save puts its data at the same place. If the old entry then set a limit, the new value would overlap it and count as
damaged, although it was reported as saved.

**Why a clean bank after every cut save.** A half-written entry can look damaged, good or blank at each start, and a second cut can leave its
*no* half-written too. A new entry behind it could then be hidden or count as damaged, although it was reported as saved. In a clean bank
nothing half-written is left in front of it. This costs one bank switch for each cut save, and a longer start.

### 6.3 Tried in a model

The format was tried in a small throwaway Python model, with banks of 96 words and a cut at every erase and program step.
It is a check of the idea, not a test of the code. The model is not in the repository yet: the agents that build the Fee could copy
from it, and step 1a is scored. It is added when the score is in.

**Table 9.** Results of the model.

| Case | Runs | Result |
|---|---|---|
| One cut, then several starts, half-written words changing at each start | 226 steps × 20 | always the old or the new value, and always the same one |
| A second cut during the recovery | 20 340 | 20 336 correct. 3 times a value changed once more between the old and the new one, once the first format of a new chip ended in `BROKEN` (solved since by ARC-NVM-068) |
| Random saves with power cuts, about 11 % of them cut, half-written words changing at each start | 239 490 saves, 26 850 cuts | no saved value lost. With the first version of ARC-NVM-021: a loss in 252 of 4 532 series of up to 60 saves |
| The same, with cuts also in the starts after a cut, and ARC-NVM-071, without `SETTLED` | 694 013 saves, 259 342 cuts in a start | no saved value lost in 12 832 series, but these cuts almost never hit the end of a switch |
| The same, with cuts up to the end of a switch | 714 147 saves without `SETTLED`, 852 823 with it | a failure in 3 of 12 758 series without it, in none of 15 237 with it |
| Two cuts, the first one aimed at the end of a switch, then a save and five starts | 34 200 without `SETTLED`, 68 616 with it | 37 lost a saved value without it, none with it |
| Two cuts, the first one at any step of a save that switches the bank, also in its erase | 21 546 without `SETTLED`, 62 748 with it | 9 lost a saved value without it, all with the first cut in the last steps of the switch and the second in the first step of the start. None with it |
| Three cuts, the first one aimed at the end of a switch | 17 568 without `SETTLED`, 34 272 with it | 51 lost a saved value without it, none with it |
| One decayed word, each word in turn | 134 | never a wrong value; at most one block lost, and reported |

**The limit that stays:** two cuts in a row that hit the last two words of the same record, with both words unstable. The
value is still the old or the new one, never a mix, and *saved* was never reported for the new one. It can change once: the first start
that finds the half-written words copies everything into a clean bank (ARC-NVM-071).

The model also found two mistakes in the first draft: the scan ran into the data of a full bank (hence the empty entry), and a failed
step was not repeated on a freshly erased bank.

## 7. Time and resources

The CM0+ runs flash erases **and** SecOC MACs, and a MAC may take at most 10 ms. In the one-block design every save erased
twice. Here a save only programs about 10 words, and an erase comes once in about 190 saves.

- `fee_allow_erase` keeps erases out of critical times. At start-up, before CAN traffic, they are allowed.
- If erases stay forbidden and the active bank is full, saves end with `FEE_ERASE_NEEDED`, and reads go on. Only the application
  knows when an erase is harmless. `fee_erase_due` tells it early, about one bank before the first save is refused.
- After a power cut, a start may need an erase itself (ARC-NVM-071). Until it is allowed, the state stays `STARTING`
  and nothing can be read. So allow erases at every start.
- **RAM:** about 0.5 KB for the index, and one 32-byte step buffer. NvM adds one copy of each block.

**Table 10.** Open until the integration into the nodes. **There is no release before all five are closed,** because the format, the
place and the bank size are frozen with it. Until then they can still change.

| # | Open point | Needed for |
|---|---|---|
| V1 | Fee and the freshness store share one DMA channel and buffer: every port call needs a lock | any use on the chip |
| V2 | *T*, the longest erase of a 2 KB sector, with MACs running | when erases are allowed: *T* up to 5 ms at any time; up to 50 ms only at start-up and before a planned reset, or with a suspended erase; above that never while frames run |
| V3 | the large sector size of Node B. The format doesn't depend on it, but a bank must be whole sectors | Table 7 |
| V4 | the time of a start with a full bank | the boot time |
| V5 | the unit that is programmed and protected by ECC. It is one 32-bit word on Node A (manual). Node B's manual is not here yet | the format: `VALID` and `DECIDED` are two neighbouring words, programmed one after the other |

The limits in V2 are a proposal until *T* is known. 5 ms is half of the MAC timeout.

**Seen on the bench:**

- **[ARC-NVM-080]** Each finished job sends the contract event `LOG_EVT_NVM_JOB` once. `arg0` is the bank number (high half) and
  entry number (low half) of the current value, or 0. `arg1` is the block ID (bits 31 to 16), the kind of job (bits 15 to 8: 1 read, 2 save, 3 invalidate, 4 clear) and the result (bits 7 to 0, in the order of Table 4 from 0).
  (REQ-NVM-002, REQ-NVM-004)

## 8. Software updates

### 8.1 One label changes, the bootloader stays

`LIGHT` gets a new label `fade_time`. The bootloader is as old as the car.

![An update changes one block](img/nvm-update.svg)

**Figure 5.** Only the changed block is converted. `light_v1_to_v2()` keeps the old labels and fills in the new one.

- **Other blocks** keep their entries. Nothing rewrites them.
- **A power loss during the conversion** leaves v1 in flash. The next start converts again.
- **An older application installed again** doesn't know `LIGHT` v2 and gets `NVM_OTHER_VERSION`. The value stays.

- **[ARC-NVM-105]** When a block has another version, NvM calls the block's conversion function and saves the result.
  (REQ-NVM-015)
- **[ARC-NVM-106]** Without such a function, the result is `NVM_OTHER_VERSION`. The default is not used, and the flash is
  not changed. (REQ-NVM-015)

### 8.2 Rules between application and bootloader

- **[ARC-NVM-110]** The bootloader opens the application's area only in read-only mode, with the Fee code of its release.
  (REQ-NVM-014)
- **[ARC-NVM-111]** A block with `"fbl"` in `readers` is frozen after its first release: ID, version, length and labels. A
  change gets a new block, and the application keeps writing the old one. (REQ-NVM-014)
- **[ARC-NVM-112]** An area has one writer. The bootloader and the CM0+ image save only in their own areas (4.2).
  (REQ-NVM-014)
- **[ARC-NVM-113]** For the bootloader, a shared value is untrusted input: it checks the range, has a safe built-in value,
  and never uses it to decide which software may run, whether a signature is valid, or whether an older version is allowed.
  (REQ-NVM-018)

A checksum is not a signature: whoever can write the application's area can forge a perfect entry, also a *lost* or an
*invalidated* one. And "one writer per area" is only an agreement until flash write protection (SWPU) enforces it.

**Table 11.** What the rules prevent.

| Rule | Prevents |
|---|---|
| Bootloader read-only | an old bootloader switching banks and losing new blocks |
| Unknown IDs are copied (ARC-NVM-050) | an *older application* losing the blocks of a newer one |
| Shared blocks are frozen | the bootloader misreading a label |
| Format and place are frozen (ARC-NVM-030 to 036) | the bootloader not finding anything |
| One writer per area | two images writing over each other |
| Shared values are untrusted | a forged value changing what the bootloader starts |

The bootloader doesn't need a fixed address for a shared block: it finds the newest entry by ID in the active bank. If
the application was cut during a switch, the bootloader still sees one complete bank.

### 8.3 How we prove it

At each release we keep the bootloader's reader and an image of the flash. CI then checks every new application:

- **old flash, new application:** all unchanged labels keep their values, with a cut at every step;
- **new flash, released bootloader reader:** every shared label is read correctly;
- **the layout against the last release** (ARC-NVM-104).

A changed *meaning* (seconds become milliseconds) can't be found by a tool. The rule: a new meaning is a new label.

## 9. Building it in slices

**Table 12.** The format and `fee.h` are complete in slice 1. Later slices add code, not a new format. IDs below 100 belong to
slice 1 or the integration (036, 037, 080), 101 to 109 to slice 2, and 110 to 113 to slice 3.

| Slice | Content | Not yet |
|---|---|---|
| **1. Fee** | everything in sections 4 to 6, on the PC | NvM |
| **2. NvM** | defaults, versions, conversion, queue, generator. Two copies for important blocks | |
| **3. Bootloader** | Fee in read-only mode in the FBL, shared blocks, the tests in 8.3 | |
| **4. Growth** | space kept for urgent saves, the freshness store moves in, fault memory | |

**Known limits**

- One area writes one record at a time. NvM's queue hides that.
- A sector that can't be erased stops saving in that area. NXP replaces bad sectors. We could add it with a spare bank.
- Two copies of a block help only if they lie in different sectors. How is open until slice 2 (ARC-NVM-107).
- The checksum finds faults, not attackers. The freshness store needs more before it moves in.

- **[ARC-NVM-107]** A redundant block is kept in two copies in different sectors. If one is damaged, NvM uses the other,
  reports it, and writes the damaged one again. (REQ-NVM-005)

## 10. Where each idea comes from

**Table 13.** Sources. We use the ideas, described in our own words, and copy no text or code.

| Idea | AUTOSAR Fee/NvM R22-11 | Infineon T2G Fee guide | NXP S32K1 Fee manual | TI SPRACC5 |
|---|---|---|---|---|
| Two layers, jobs, results, block IDs | ✔ | ✔ | ✔ | |
| Banks, and moving valid data when one is full | mentioned only | ✔ | ✔ | ✔ |
| Bank number, higher one wins | | | ✔ | |
| Entries from the front, data from the back | | | ✔ | |
| Order of the switch, and recovery at each stage | | markers | ✔ | |
| Two separate areas | | ✔ | ✔ | |
| Keeping blocks this software doesn't know | | ✘ deletes them, with its check on | optional | ✔ |
| A function that clears the area | | ✔ | | |
| Reserved space for urgent saves | ✔ | ✔ | ✔ | |
| Version in each entry, conversion function | one ID for the whole layout | | | |
| Header twice, ID in `VALID`, the word `DECIDED` | | | | |
| Bootloader read-only, tests with the released reader | | | | |

**The last three rows are our own.** The rest is common practice.

**Where we differ on purpose**

- **From AUTOSAR:** an interrupted save leaves the old value readable. AUTOSAR marks the block as inconsistent
  (SWS_Fee_00153, 00154). NXP offers our behaviour as an option and says that it leaves the standard.
- **From NXP's advice:** NXP advises against keeping unknown blocks in production, because a switch takes longer, needs more
  RAM, and can find more blocks than planned. We keep them anyway: losing data after an update is worse. The table of
  64 IDs limits the RAM, and a full index is reported.

Documents: AUTOSAR *Specification of Flash EEPROM Emulation* and *NVRAM Manager*, R22-11 ·
[Infineon 002-22364](https://www.infineon.com/assets/row/public/documents/10/44/infineon-traveo-t2g-flash-eeprom-emulation-user-guide-usermanual-en.pdf) ·
[NXP UM2FEEASR4.4](https://community.nxp.com/pwmxy87654/attachments/pwmxy87654/S32K/20901/1/RTD_FEE_UM.pdf) ·
[TI SPRACC5](https://www.ti.com/lit/pdf/spracc5)
