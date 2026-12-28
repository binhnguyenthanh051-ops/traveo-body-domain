# Rule: architecture documents

**Status:** asked for by the owner, 2026-12-28 · applies to every new page in `docs/architecture/` · example: [nvm.md](../architecture/nvm.md)

**Summary.** An architecture page shows a new colleague how a module works, so that they can use it, change it and
review it. It comes before the ADR's details and before any code.

## 1. Which document says what

**Table 1.** One fact has one home. The others link to it.

| Document | Answers | Defines | After acceptance |
|---|---|---|---|
| **Requirements** `docs/requirements/<area>.md` | what must be true | `REQ-<AREA>-NNN` | changed only with the owner |
| **Architecture** `docs/architecture/<module>.md` | how it is built and how it behaves | `ARC-<AREA>-NNN`, each with the `REQ` it serves | kept up to date with the code |
| **ADR** `docs/architecture/decisions/` | why it is so, and what was rejected | `ADR-NNNN Dn` | amended or superseded, not rewritten |
| **Code and tests** | | nothing: tags `@impl` and `@test` name an `ARC` | |

**No document has a hand-written trace table.** `host_tools/trace_report.py` generates one in `docs/traceability.md`.

### Binding statements

As in an AUTOSAR specification, each binding sentence has its own ID and ends with the requirements it serves:

```markdown
- **[ARC-NVM-050]** A switch copies the newest value of every ID it finds, known or not. (REQ-NVM-012)
```

- **Binding is only what has an ID.** Everything else explains. Don't hide a rule in an explanation.
- **One statement, one testable fact.** A format is one statement that points to its table.
- **Every requirement needs at least one statement,** and every statement at least one requirement.
- **An ID is never used again.** Leave gaps between groups, for example 40 to 49 for one sequence.
- **A statement ends at a blank line or the next bullet.** Statements in a code block are examples and don't count.
- **A requirement is covered when all its statements are.** A tag on the requirement alone doesn't cover them.

CI fails when a statement names an unknown requirement or none, when an ID is used twice, when a requirement of the area has no
statement, or when a tag names an unknown ID.

`overview.md` describes the whole system. A module page describes one module and is linked from there.

## 2. When an ADR is needed, and what it says

**The page says how it is. The ADR says why, and what was rejected.** It never describes the behaviour again: that would be a
second copy, and the two would drift apart.

An ADR is needed only for a real choice: it is hard to undo, or a sensible engineer might have chosen differently. A module can have a
page and no ADR.

```markdown
### D5. A bank switch keeps the blocks it doesn't know
*ARC-NVM-050 to 056.*

**Why:** an older application, installed again, would otherwise delete the blocks of the newer one.

**Rejected:** deleting them, as Infineon's Fee does with its check on. ...
```

- **Each decision** has a title that states it, the `ARC` IDs it led to, the reason, and what was rejected and why. Add the price or
  the accepted limit if there is one.
- **Around them:** the context that forced the choice, and the consequences, the bad ones too.
- **Not in an ADR:** interfaces, formats, tables of results, sequences, open measurements. They belong in the page.
- **When a decision changes,** the ADR gets an amendment or a successor. The page is simply updated.

## 3. When a page is needed

- a new module with more than one source file, or used by more than one image or node;
- anything that stores data, or defines a format that another program reads;
- a change that would make an existing page wrong: then the page changes in the same pull request.

A small change inside one file needs no page.

## 4. What the page contains

**Table 2.** The sections, in this order. Leave one out only if it does not apply, and say so.

| # | Section | It must answer |
|---|---|---|
| 0 | Status line and summary | Is it built? What does it do, in four sentences? |
| 1 | **The parts** | Which layers are there, and what must each one *not* do? |
| 2 | **Interfaces** | Every external function: when to call it, how long it blocks, what each result means. Then the internal interfaces |
| 3 | **Using it** | A short code example for the normal case |
| 4 | **Data and memory** | Formats, addresses, sizes, and what is frozen after a release |
| 5 | **How it works** | The normal sequences |
| 6 | **When something goes wrong** | Power loss, bad data, a full queue: what does the next start or the caller see? |
| 7 | **Time and resources** | Blocking time, RAM, flash, which task and core. Measured or not yet measured |
| 8 | **Change over time** | What if only one image or node is updated? What if an old version comes back? |
| 9 | **Limits and next steps** | What it can't do, and what comes later |
| 10 | **Sources** | Where each idea comes from: a specification, a vendor document, or our own |

## 5. Figures

**Table 3.** Draw the thing in its own shape.

| To show | Draw | Not |
|---|---|---|
| Parts and layers | stacked bands, with the interfaces as bars between them | loose boxes with arrows |
| Flash, RAM, a frame | a memory map with addresses, zooming in step by step | a row of linked boxes |
| Steps in time | a timeline, with the result of a failure under each step | a flowchart |
| A change of state | the same picture several times, one per state | one picture with many arrows |
| Before and after | two columns, one row per item | two separate figures |
| Calls between parts, or a state machine | Mermaid is fine | |

- **One message per figure.** The caption says it in one or two sentences.
- **Same size for same things,** and everything on a grid.
- **Colours as in the blog style guide, section 9:** blue = tested on the PC, amber = chip, green = safe or current,
  red = failure, purple = new or changed, grey = unused, hatched = outdated.
- **Drawn by a script:** `docs/architecture/img/<module>_figures.py`, with the helpers in `draw.py`. Commit the script and
  its SVG files.
- **Look at every figure** in a browser before showing it: clipped text, crossing lines, wrong order.

## 6. Writing

- Simple English and short sentences. The first sentence of a section is its answer.
- Tables for facts, figures for shapes, text only for what is left.
- Captions: `**Figure N.** …` below a figure, `**Table N.** …` above a table.
- Present tense for what is built. Mark what is only planned, and what is not measured.
- Say which ideas are our own. Never copy text or figures from a specification or a vendor document.

## 7. Before the owner reviews it

- [ ] A newcomer can use the module after sections 1 to 3.
- [ ] Every external function is in the interface table, with every result it can return.
- [ ] Section 6 covers a power cut at every step that writes.
- [ ] Section 8 answers "one image changes, the other stays".
- [ ] Every rule has an `ARC` ID, and `trace_report.py` shows no `arc-` or `req-no-arc` gap.
- [ ] The ADR repeats nothing from the page.
- [ ] Every idea has a source, or is marked as our own.
- [ ] A risky design was tried in a small model or on the bench, and the page says what that did *not* prove.
- [ ] Every figure was looked at.

**Order of work:** architecture page → owner's review → ADR and requirements → Challenger → CR list → code.
