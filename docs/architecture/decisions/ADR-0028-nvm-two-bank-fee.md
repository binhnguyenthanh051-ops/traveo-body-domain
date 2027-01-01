# ADR-0028: NVM — NvM on a two-bank Fee in work flash (Phase 2)

**Status:** accepted (owner, 2026-12-28; replaces the version accepted on 2026-12-26) · **Date:** 2026-12-28

> **How it works** is in [docs/architecture/nvm.md](../nvm.md); its statements `ARC-NVM-NNN` are binding. This ADR says only **why**, and
> what was rejected. Requirements: `docs/requirements/nvm.md`. Builds on ADR-0004, ADR-0007 and ADR-0024 (D3, D4).

## Context

- **The first version** (one redundant block in two fixed sectors) was accepted on 2026-12-26 and reopened by the owner on
  2026-12-28, before anything was built. It had no block IDs, no bank switch, and no answer to an application update with an old
  bootloader. Its format and interface would have been thrown away with the second block.
- **Work flash** can fault the CPU when an erased or half-written word is read, and a half-written word may read differently at
  each start (ADR-0024).
- **Erase and program run on the CM0+,** which also computes the SecOC MACs. A MAC may take 10 ms (`CRYPTO_MAC_TIMEOUT_MS`).
- **The bootloader is not updated over CAN,** and an older application can be installed again: the bootloader checks the
  signature, not the version.

## Decisions

### D1. Two layers, NvM on Fee, one package for both nodes
*ARC-NVM-001 to 003.*

**Why:** Fee holds everything that is hard to change later, the flash format above all. NvM can then grow
without touching it. Fee is built first and completely.

**Rejected:** vendor EEPROM emulation, because building this is the point of the stage.

### D2. Two banks, entries from the front, data from the back
*ARC-NVM-030 to 033, 036, 062, 063.*

**Why:** all entries have the same size, so a damaged one can't hide those after it. The large sectors were
unused, and a bank needs 4 erases there instead of 64 in the small ones.

**Rejected:** *header and data together, one record after the other:* one damaged length hides everything behind it. *More than
two banks:* not needed at this size, and a spare bank can be added later without a new entry format.

### D3. The order in the bank says which value is newest
*ARC-NVM-034, 035.*

**Why:** it makes a sequence number per record unnecessary. A damaged current value is reported as lost, because
silently returning an older one would break "saved means durable".

**Rejected:** the sequence number of the first version (owner decision of 2026-12-26). *Returning the older value with a warning:* a
caller that forgets the warning would use old data. Nobody needs it today; a diagnostic read can be added without a new format.

### D4. A save never touches the old value
*ARC-NVM-040 to 044.*

**Why:** after a power loss there is always one complete value, without a second copy.

**Rejected:** *one commit mark for the whole bank:* each save must be durable on its own. AUTOSAR's rule that an interrupted save makes the block inconsistent (SWS_Fee_00153, 00154). It is simpler to reason
about, but loses a value that is still there.

### D5. A bank switch keeps the blocks it doesn't know
*ARC-NVM-050 to 057.*

**Why:** an older application, installed again, would otherwise delete the blocks of the newer one.

**Rejected:** deleting them, as Infineon's Fee does with its check on. NXP advises against keeping them in production, because a
switch takes longer and needs more RAM. We accept both, and limit the RAM with an index of 64 IDs. *Copying
without an index, by searching the old bank for each ID:* no limit, but every read would have to search too.

### D6. Jobs in small steps, a read-only mode, and erases on permission
*ARC-NVM-010 to 016, 020, 022, 109.*

**Why:** an erase can delay the SecOC MACs, and only the application knows when that is harmless. Read-only is a
mode of the same code, so the bootloader can't have a second, different reader.

**Rejected:** *a call that waits until the value is saved:* simplest to use, but it blocks its task for several flash steps. *A save that
stays pending until erases are allowed:* it would block every read meanwhile. NvM has a queue for that.

**Added 2026-12-29 (F-033):** a failed blank check ends a read with `FEE_FAILED`.
**Rejected:** *skipping the place:* the read could return an older value as good, against D3. *`FEE_LOST`:* NvM could then replace good data by
the default.

**Added 2027-01-01, a start also erases in advance (F-041, ARC-NVM-056):** before, only a switch in the same power cycle did.
**Why:** if erases are allowed only at start-up, the other bank was never prepared, and every save ended with `FEE_ERASE_NEEDED` once the
first bank was full. On a new chip this erases bank 1 long before it is needed, but at a moment when an erase is allowed.
**Cost:** a bank that stays not ready (a worn sector, or the power goes off before `READY`) is erased once more at each start. Even 20 such
starts a day for 15 years are 110 000 erases, of 250 000.
**Rejected:** *leave it to the application to allow erases after each switch:* it may not have a harmless moment before the power goes off.
*Erase the other bank only when a save needs it:* fewer erases, but that save is refused if none is allowed at that moment.

### D7. One contract event shows each finished job
*ARC-NVM-080.*

**Why:** its number goes up with every save, so a capture across power cycles shows which save survived.

**Rejected:** an event for an interrupted save. The node is off at that moment; it shows in the first job after the start.

### D8. Tested by cutting the power at every step
**Why:** a power loss has no "typical" moment, so every step is cut once, and the result is read at several later starts.
The host fake needs more sectors for this, and half-written words that change from start to start. **It is test equipment, so the
owner builds it with Claude Code, not the Builder:** a wrong fake makes every test pass.

**On the bench,** a switch `NVM_CUT_AFTER_STEP=<n>` resets the node after step *n*. A reset never leaves a half-written word, so a few
runs also cut the supply by hand.

### D9. One layout file per node, checked against the last release
*ARC-NVM-103, 104, 108 (slice 2).*

**Why:** only a file that lists every user of the flash can show that two of them overlap, and only a
comparison with the last release can show that a frozen block was changed.

**Rejected:** JSON (no comments, no hex numbers), XML (hard to review), and a struct written by hand (nothing checks it).

### D10. What a power cut left open is decided once
*ARC-NVM-060, 061, 066 to 068, 070 to 073.*

**Why:** otherwise a half-written mark could make a value appear, vanish and appear again.

**Accepted limit:** two cuts in a row on the last two words of the same record can still change the value once more (3 of 20 340 runs in
the model). It is never a mix, and *saved* was never reported for the new value.

**Added 2026-12-28 (F-031):** without an active bank, the entries decide whether there is data, not the marks. Another format is checked
first, because its entries can't be judged.
**Rejected:** *any mark that is not blank means data:* one power cut during the first format of a new chip would leave it `BROKEN`.
**Accepted limit of this rule:** if no bank is active and every entry of both banks is damaged, Fee formats the area and nothing reports
the loss. That takes many faults at once; one bad word never does it.

**Added 2026-12-29, bank 0 with number 1 needs no mark if it has an entry (ARC-NVM-068):** this text accepted before that two cuts during the
first format of a new chip can end in `BROKEN`, and said that such a chip never held data. That was wrong: if both half-written marks look
good at one start and bad at a later one, values were already reported as saved.
**Why:** only a finished format can have number 1 and an entry. In the model, 6 of 64 800 runs with two cuts failed without the rule and
none with it. With two worn words, a cut `fee_clear` and read-only starts, it was never worse than before.
**Rejected:** *accept the limit:* it loses saved values, and the format can't be changed after the first release. *The same for every number:*
a switch copies entries before the bank is active, so there an entry proves nothing.

**Added 2026-12-29 (F-035):** the erase before the first format takes the header's sector last and writes *no* first (ARC-NVM-067).
**Why:** a cut erase can leave a sector that reads blank but can't be programmed, and the first save then has a failed step. In the
Builder's code for #91, each half alone still failed the test with two cuts. In the model the bank switch rescues that save, but it costs a
switch, and maybe an erase that is not allowed at that moment.
**Rejected:** *always erase bank 0 before the first format:* simple, but a blank new chip would then wait for the permission to erase.

**Added 2026-12-29, an entry with *no* sets no limit for later data (F-036, ARC-NVM-021):**
**Why:** one cut save could later make a value `LOST` that was reported as saved, because its half-written entry looked good again and the
data of both overlapped. In the model, random saves with cuts lost a value in 252 of 4 532 series, and in none with this rule.
**Rejected:** *no overlap check at all:* it also protects the reader against forged or damaged entries (D11). *Such an entry doesn't count for
the place of new data either:* just as safe, but about 5 % more bank switches in the model, because the place of a failed save is often not blank.

**Added 2026-12-29, a clean bank after every cut save (F-038, ARC-NVM-071):**
**Why:** a second cut, in the start that programs the *no*, leaves the *no* half-written. In a test with the code of #92 (two cuts, a new save,
five later starts), 297 of 9 811 runs lost the new value or gave an older one without any sign of it. REQ-NVM-002 forbids that. With the rule,
none of 12 832 series of the model lost a value, also with cuts in the starts after a cut. A cut save is rare, so one more switch costs little wear.
**If the copy can't be made,** Fee goes on in the active bank: with a worn sector, old values that can be read are better than `BROKEN`.
**Rejected:** *only when `DECIDED` is not settled:* a half-written *no* can look settled, 102 of the 297 runs. *Only a complete entry sets a limit
for later data:* no value is `LOST` any more, but an older one can still be read. *Two blank entries at the end:* changes the layout and
finished code, and the model still lost a value.

**Added 2026-12-30, the decision of a bank is written twice (F-039, ARC-NVM-073):** word 11 of the header, unused so far, is `SETTLED`.
**Why:** two cuts, in `ACTIVE` and then in `DECIDED`, can both look good at one start and blank at a later one. The rule above sees nothing wrong
at the first, Fee accepts saves, and then the other bank wins. The model had shown no loss only because its random cuts almost never hit the end
of a switch. With cuts aimed there, 37 of 34 200 runs lost a saved value, and none of 68 616 with `SETTLED`. The format can still change
now, and not after the first release.
**Cost:** one more word to program in each format and switch. No more space: the word was there. No Fee has run on hardware yet, so no
bank without the word has to be supported.
**Accepted limit:** three cuts in a row, in exactly these three words, could still do the same, if all three look good at one start and blank
at a later one. Another mark would only move the limit one cut further. The model did not hit it in 852 823 random saves. In the worst
case, a fourth cut during the next copy then leaves no active bank: `BROKEN`. A test that aims its cuts at these words hit that once in
about 250 000 requests.
**Rejected:** *erase the old bank at every start that finds it not erased:* no new mark, but it doesn't help: in the model 31 of 34 272
runs with two aimed cuts still lost a saved value. *The same second mark for an entry:* the limit there is the one accepted above, and never a value
that was reported as saved.

**Added 2027-01-01, every entry must be settled, not only the last one (F-043, ARC-NVM-071):**
**Why:** if `VALID` and `DECIDED` of a cut save are both half-written and look good at one start, later saves go behind that entry. Nothing
looked at it again, so the interrupted value came and went at each start, until the next bank switch: 7 to 23 changes in 30 starts. The
limit above accepts one. With the rule, a start that sees the half-written words makes a clean bank, and the value stays: at most one change.
**Cost:** one more bank switch in this rare case. Without a cut nothing changes.
**Rejected:** *accept it:* no saved value is lost, but a value that changes at each start is what `DECIDED` was made to prevent.
*Program `DECIDED` of earlier entries too:* a half-written word can't be programmed again without an erase.
*Skip such an entry when reading:* it may be a value that was saved with `FEE_OK`, whose `DECIDED` alone failed.

### D11. The bootloader only reads, and what it reads is frozen
*ARC-NVM-021, 110 to 113.*

**Why:** a mistake in a bootloader that can't be updated must not be able to destroy application data.
For the same reason its reader checks every place and length: what the application wrote may be damaged or forged. A CRC is not a
signature, so no shared value may influence what the bootloader starts.

**Rejected:** *the bootloader also writes and copies what it doesn't know* (TI, NXP): saves flash, but see above. *A shared block at a
fixed address outside the banks:* it needs its own way to survive a power loss, and a second format to freeze.

### D12. Every value carries its version
*ARC-NVM-015, 101, 102, 105, 106 (slice 2 uses it).*

**Why:** the application must know which version wrote a block to convert it.

**Rejected:** AUTOSAR's one ID for the whole layout (SWS_NvM_00034). It can tell that something changed, but not what.

### D13. Two copies only for chosen blocks
*ARC-NVM-107 (slice 2).*

**Why:** after D4 a second copy helps only against flash that goes bad later. That is worth twice the flash for a
few blocks, not for all.

### D14. Room for the bootloader and the CM0+ image is reserved now
*ARC-NVM-037.*

**Why:** the application area is frozen after the first release, and flash write protection keeps its address ranges in the
chip's setup flash. ADR-0020 D3 already plans a work-flash region for the CM0+ keys. The owner plans more than keys there, for example
certificates or a security log (2026-12-28), so it gets 32 KB, the largest block with a matching boundary that Node A has left.

**Left for its own ADR:** a flash lock between the cores, the protection of the area, its split into banks, and what secrets need
beyond a checksum.

**Price:** 8 KB of large sectors stay free on Node A.

### D15. A broken area is cleared only on request
*ARC-NVM-064, 065.*

**Why:** without it, a node whose area is `BROKEN` could never save again. But clearing gives up all data, also data that a newer software
could still read, so a person decides it.

**Rejected:** *formatting automatically at the start:* one installation of an older application would silently delete everything.

## Not in the first CR list

The list of `docs/crs/ADR-0028.toml` is only slice 1 on the PC. Still to come: the integration with D7 and D14 (ARC-NVM-036, 037, 080),
slice 2 with D9, D12 and D13, and slice 3 with D11.

## Consequences

- (+) Interface and flash format stay the same from the first block to the last.
- (+) A normal save erases nothing, so the SecOC risk is limited to a bank switch.
- (+) An application update can't break the bootloader's view, and going back to an older application deletes nothing.
- (−) Slice 1 is much bigger than one block. It may not be scored by the checkpoint on 2027-01-31.
- (−) **A mistake in the frozen format can't be corrected in the field.** So nothing is released before the erase time, the start
  time, Node B's sector size and its programming unit are known (page, Table 10). An older software finds a newer format `BROKEN` and changes nothing.
- (−) A start reads all entries of the active bank. The time is not measured yet.
- (−) A sector that can't be erased stops saving in that area. The last values stay readable.
- (−) The checksum finds faults, not attackers. The freshness store needs more before it moves in.
- (−) The model checked the idea, not the code.

## The alternative to all of this

**One redundant block in two fixed sectors** (the first version). Much smaller and faster to build. Rejected by the owner: see Context.

**A small file system such as littlefs.** Its metadata pairs follow the same idea: two blocks, a revision count, and commits that are
appended. It also brings files, folders and its own block allocation, which nobody needs here, and the bootloader would have to
carry it unchanged for years. Rejected; it is a good design to compare with.
