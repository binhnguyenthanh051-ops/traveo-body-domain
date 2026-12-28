"""Draws the figures of docs/architecture/nvm.md as SVG files next to this script.

Run: python docs/architecture/img/nvm_figures.py
"""
from draw import AMBER, BLUE, GREEN, GREY, MUTED, OLD, PURPLE, RED, WHITE, Fig


def layers():
    f = Fig(960, 566, "The NVM layers: application and bootloader on top, then NvM, Fee, the flash port and the work flash")
    x0, x1, split = 30, 790, 560

    def band(y, h, colour, name, file, tiles, right=x1):
        f.box(x0, y, right - x0, h, colour, rx=8)
        f.text(x0 + 18, y + h / 2 - 3, name, 17, True, anchor="start")
        f.text(x0 + 18, y + h / 2 + 17, file, 12.5, colour=MUTED, anchor="start", mono=True)
        left = x0 + 142
        gap = 10
        w = (right - 14 - left - gap * (len(tiles) - 1)) / len(tiles)
        for i, (a, b) in enumerate(tiles):
            f.tile(left + i * (w + gap), y + 12, w, h - 24, ("#ffffff", colour[1]), a, b, 13.5, sw=1)

    def seam(y, left, right, name, what):
        f.box(left, y, right - left, 26, ("#1f2937", "#1f2937"), rx=4)
        f.text(left + 14, y + 18, name, 13.5, True, "#ffffff", "start", True)
        f.text(right - 14, y + 18, what, 12.5, colour="#d1d5db", anchor="end")

    f.tile(x0, 24, split - 20 - x0, 56, WHITE, "Application", "lights, comfort, diagnostics …", 16, rx=8)
    f.tile(split, 24, x1 - split, 56, WHITE, "Bootloader", "stays old for years", 16, rx=8)
    seam(88, x0, split - 20, "nvm.h", "read · write · result")
    band(122, 84, BLUE, "NvM", "nvm.c", [("Defaults", "if data is lost"), ("Versions", "convert"), ("Queue", "many users")],
         split - 20)
    f.path(f"M{(split + x1) / 2},82 V212", "ink")
    f.box(split + 48, 128, x1 - split - 96, 48, ("#ffffff", "#ffffff"))
    f.text((split + x1) / 2, 148, "skips NvM:", 13, colour=MUTED)
    f.text((split + x1) / 2, 166, "reads only", 13, True)
    seam(214, x0, split - 20, "fee.h", "read · write by block ID")
    seam(214, split, x1, "fee.h", "read-only mode")
    band(248, 84, BLUE, "Fee", "fee.c", [("Append", "a save"), ("Switch", "bank full"), ("Recover", "after a cut"), ("Format", "fee_format.c")])
    seam(340, x0, x1, "hal_flash_if_t", "erase · program · blank check · checked read")
    band(374, 76, AMBER, "Flash port", "wflash_port.c", [("ROM calls", "run by the CM0+"), ("DMA read", "cannot fault the CPU")])
    band(462, 80, AMBER, "Work flash", "0x1400_0000", [("Application", "bank A, bank B"), ("Bootloader", "reserved"), ("CM0+ image", "reserved"), ("SecOC store", "until slice 4")])

    def bracket(y, bottom, colour, lines):
        f.parts.append(f'<path d="M804,{y} h10 V{bottom} h-10" fill="none" stroke="{colour[1]}" stroke-width="2"/>')
        mid = (y + bottom) / 2 - 9 * (len(lines) - 1) + 5
        for i, line in enumerate(lines):
            f.text(826, mid + i * 18, line, 13.5, i == 0, anchor="start")

    bracket(90, 362, BLUE, ["Same code", "on both nodes,", "tested on", "the PC"])
    bracket(376, 542, AMBER, ["Chip", "one driver,", "set up per node"])
    f.save("nvm-layers.svg")


def memory():
    f = Fig(960, 640, "Zoom from the whole work flash into one bank and into one entry")
    for x, t, s in ((110, "Work flash, Node A", "96 KB, not to scale"), (420, "Bank A", "8 KB, active"), (690, "One entry", "6 words, 24 bytes")):
        f.text(x, 34, t, 17, True, anchor="start")
        f.text(x, 53, s, 13, colour=MUTED, anchor="start")
    # whole flash
    x, w = 110, 150
    rows = [(74, 62, GREEN, "Bank A", "8 KB", "0x1400_0000"), (136, 62, BLUE, "Bank B", "8 KB", "0x1400_2000"),
            (198, 82, PURPLE, "Bootloader", "16 KB, reserved", "0x1400_4000"),
            (280, 142, PURPLE, "CM0+ image", "32 KB, reserved", "0x1400_8000"),
            (422, 58, GREY, "Free", "8 KB", "0x1401_0000"), (480, 120, AMBER, "SecOC store", "small sectors", "0x1401_2000")]
    f.zoom(f"{x + w},74 420,74 420,600 {x + w},136")
    for y, h, c, a, b, addr in rows:
        f.tile(x, y, w, h, c, a, b, 14, rx=0)
        f.text(x - 8, y + 13, addr[2:], 11.5, colour=MUTED, anchor="end", mono=True)
    # one bank
    x, w = 420, 170
    f.zoom(f"{x + w},206 690,74 690,500 {x + w},248")
    f.tile(x, 74, w, 48, BLUE, "Bank header", "number 7, ACTIVE", 13.5, rx=0)
    ents = [("Entry 1", "LIGHT", OLD), ("Entry 2", "COMFORT", GREEN), ("Entry 3", "LIGHT", GREEN)]
    for i, (a, b, c) in enumerate(ents):
        f.box(x, 122 + i * 42, w, 42, c, rx=0)
        f.text(x + 12, 148 + i * 42, a, 13.5, True, anchor="start")
        f.text(x + w - 12, 148 + i * 42, b, 12.5, colour=MUTED, anchor="end")
    f.box(x, 248, w, 172, WHITE, rx=0, dash=True)
    f.path(f"M{x + 40},254 V300", "ink")
    f.text(x + 52, 282, "entries grow", 13, colour=MUTED, anchor="start")
    f.text(x + w / 2, 340, "free", 14, True)
    f.path(f"M{x + 40},414 V368", "ink")
    f.text(x + 52, 396, "data grows", 13, colour=MUTED, anchor="start")
    data = [("Data 3", "LIGHT", GREEN), ("Data 2", "COMFORT", GREEN), ("Data 1", "LIGHT", OLD)]
    for i, (a, b, c) in enumerate(data):
        f.box(x, 420 + i * 60, w, 60, c, rx=0)
        f.text(x + 12, 455 + i * 60, a, 13.5, True, anchor="start")
        f.text(x + w - 12, 455 + i * 60, b, 12.5, colour=MUTED, anchor="end")
    f.path(f"M{x},227 C{x - 62},250 {x - 62},420 {x - 3},450", "green", sw=2)
    # one entry
    x, w = 690, 230
    words = [("0", "block ID · length", GREEN), ("1", "kind · version · place", GREEN), ("2", "CRC-32 of the data", GREEN),
             ("3", "CRC-32 of words 0 to 2", GREEN), ("4", "VALID + block ID", BLUE), ("5", "DECIDED", BLUE)]
    for i, (n, t, c) in enumerate(words):
        f.box(x, 74 + i * 71, w, 71, c, rx=0)
        f.text(x + 18, 115 + i * 71, n, 14, colour=MUTED, mono=True)
        f.text(x + 38, 115 + i * 71, t, 14, True, anchor="start")
    f.text(x, 526, "Words 4 and 5 are written last,", 13, colour=MUTED, anchor="start")
    f.text(x, 544, "after the data was read back.", 13, colour=MUTED, anchor="start")
    f.box(x, 566, 18, 14, GREEN, rx=2)
    f.text(x + 26, 578, "current value", 13, anchor="start")
    f.box(x + 122, 566, 18, 14, OLD, rx=2)
    f.text(x + 148, 578, "outdated", 13, anchor="start")
    f.box(x, 590, 18, 14, PURPLE, rx=2)
    f.text(x + 26, 602, "reserved, empty today", 13, anchor="start")
    f.save("nvm-flash-map.svg")


def save():
    f = Fig(960, 372, "The four steps of a save, and which value the next start finds after a power cut")
    f.text(30, 36, "Saving a new value", 17, True, anchor="start")
    f.text(930, 36, "time", 13, colour=MUTED, anchor="end")
    f.path("M210,31 H894", "ink")
    x0, w, gap = 30, 168, 12
    steps = [("1 · Entry", "4 words"), ("2 · Data", "n words"), ("3 · VALID", "1 word"), ("4 · DECIDED", "1 word")]
    for i, (a, b) in enumerate(steps):
        f.tile(x0 + i * (w + gap), 60, w, 66, BLUE, a, b, 15)
    end = x0 + 4 * (w + gap)
    f.tile(end, 60, w, 66, GREEN, "Result: OK", "only now reported", 15)
    f.text(30, 152, "Each step is read back and checked before the next one starts.", 13, colour=MUTED, anchor="start")
    f.text(30, 206, "Power cut here …", 15, True, RED[1], "start")
    xs = [x0 + w / 2 + i * (w + gap) for i in range(5)]
    for px in xs:
        f.path(f"M{px},218 V246", "red", sw=2)
    f.text(30, 340, "… the next start returns this", 15, True, anchor="start")
    f.tile(x0, 252, 2 * w + gap, 58, GREY, "the old value", "still in the bank, untouched", 15)
    f.tile(x0 + 2 * (w + gap), 252, w, 58, PURPLE, "old or new", "decided once", 15)
    f.tile(x0 + 3 * (w + gap), 252, 2 * w + gap, 58, GREEN, "the new value", "complete and checked", 15)
    f.save("nvm-save.svg")


def switch():
    f = Fig(960, 520, "A bank switch in four pictures: full, copying, active, erased")
    cols = [("1 · Bank A is full", "a save doesn't fit"), ("2 · Copy", "newest value of every ID"),
            ("3 · Bank B takes over", "ACTIVE is written"), ("4 · Erase bank A", "later, when allowed")]
    old = [("L", OLD), ("C", OLD), ("L", OLD), ("S", GREEN), ("?", PURPLE), ("C", GREEN), ("L", GREEN)]
    live = [("S", GREEN), ("?", PURPLE), ("C", GREEN), ("L", GREEN)]
    cw = 230
    for i, (a, b) in enumerate(cols):
        x = 30 + i * cw
        f.text(x, 36, a, 15.5, True, anchor="start")
        f.text(x, 55, b, 13, colour=MUTED, anchor="start")
        for k, name in enumerate(("A", "B")):
            bx = x + k * 116
            active = (k == 0) == (i < 2)
            f.text(bx + 40, 86, f"Bank {name}", 13.5, True)
            f.box(bx, 96, 80, 260, WHITE, rx=4, sw=2.4 if active else 1.2, dash=not active)
            number = {0: "7", 1: "8"}[k]
            if k == 0 and i == 3 or k == 1 and i == 0:
                f.tile(bx + 6, 102, 68, 30, GREY, "READY", size=12)
                continue
            f.tile(bx + 6, 102, 68, 30, BLUE if active else GREY, f"no. {number}", size=12.5)
            items = old if k == 0 else (live[:2] if i == 1 else [*live, ("N", GREEN)])
            for j, (t, c) in enumerate(items):
                shown = c if not (k == 0 and i == 2) else OLD
                f.tile(bx + 6, 138 + j * 30, 68, 26, shown, t, size=13)
        if i == 1:
            f.path(f"M{x + 77},241 C{x + 106},241 {x + 82},151 {x + 119},151", "blue", sw=2)
            f.path(f"M{x + 77},271 C{x + 106},271 {x + 82},181 {x + 119},181", "blue", sw=2)
        if i:
            f.parts.append(f'<line x1="{x - 17}" y1="26" x2="{x - 17}" y2="356" stroke="#e5e7eb" stroke-width="1.5"/>')
    f.text(30, 388, "Power cut in this phase: the next start uses", 14, True, RED[1], "start")
    f.tile(30, 398, 2 * cw - 34, 42, GREEN, "Bank A, complete. The switch starts again", size=14)
    f.tile(30 + 2 * cw, 398, 2 * cw - 34, 42, GREEN, "Bank B, complete", size=14)
    legend = [(GREEN, "current value"), (OLD, "outdated"), (PURPLE, "ID this software doesn't know")]
    x = 30
    for c, t in legend:
        f.box(x, 466, 20, 15, c, rx=2)
        f.text(x + 28, 478, t, 13, anchor="start")
        x += 52 + len(t) * 7
    f.box(x, 466, 20, 15, WHITE, rx=2, sw=2.4)
    f.text(x + 28, 478, "active bank", 13, anchor="start")
    f.text(30, 505, "S = SHARED,  C = COMFORT,  L = LIGHT,  N = the save that didn't fit", 13, colour=MUTED, anchor="start")
    f.save("nvm-bank-switch.svg")


def update():
    f = Fig(960, 400, "An application update changes one block; the old bootloader still reads the shared one")
    f.text(170, 36, "In flash before the update", 16, True, anchor="start")
    f.text(560, 36, "After the first start of the new application", 16, True, anchor="start")
    rows = [("SHARED", "v1", ["node_address", "hw_variant"], "v1", ["node_address", "hw_variant"], False),
            ("COMFORT", "v1", ["courtesy_time"], "v1", ["courtesy_time"], False),
            ("LIGHT", "v1", ["dim_level"], "v2", ["dim_level", "fade_time"], True)]
    cw = 120
    for i, (name, v0, before, v1, after, changed) in enumerate(rows):
        y = 60 + i * 92
        f.text(30, y + 29, name, 15, True, anchor="start")
        f.text(30, y + 47, "changed" if changed else "not touched", 12.5, colour=PURPLE[1] if changed else MUTED, anchor="start")
        for x, ver, labels in ((170, v0, before), (560, v1, after)):
            f.tile(x, y, 40, 56, GREY, ver, size=13.5, rx=0)
            for j, label in enumerate(labels):
                c = PURPLE if label == "fade_time" else GREEN
                f.tile(x + 40 + j * cw, y, cw, 56, c, label, "default" if label == "fade_time" else "", 13, rx=0, mono=True)
        f.path(f"M462,{y + 28} H550", "ink", sw=2)
        f.text(504, y + 18, "convert" if changed else "same", 13, changed)
    f.box(170, 336, 280, 42, WHITE, rx=8)
    f.text(310, 362, "Old bootloader, not updated", 14, True)
    f.path("M450,357 H905 V88 H846", "blue", sw=2)
    f.text(640, 349, "reads SHARED by its ID, before and after", 13, colour=MUTED)
    f.save("nvm-update.svg")


if __name__ == "__main__":
    for draw in (layers, memory, save, switch, update):
        draw()
