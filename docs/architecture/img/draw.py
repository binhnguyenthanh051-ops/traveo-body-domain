"""Helpers to draw the figures of docs/architecture as SVG (docs/rules/ArchitectureDocs.md, section 5).

Colours follow docs/blogs/blog-style-guide.md section 9.
"""
from html import escape
from pathlib import Path

INK, MUTED, LINE = "#1f2937", "#4b5563", "#9ca3af"
BLUE = ("#dbeafe", "#3b82f6")      # hardware-independent, tested on the PC
AMBER = ("#fff7ed", "#f59e0b")     # chip
GREEN = ("#dcfce7", "#22c55e")     # safe, current
RED = ("#fee2e2", "#ef4444")       # power cut
PURPLE = ("#ede9fe", "#8b5cf6")    # changed or unknown block
GREY = ("#f3f4f6", LINE)           # unused
WHITE = ("#ffffff", LINE)
OLD = ("url(#old)", LINE)          # outdated value
SANS = "'Segoe UI', Arial, sans-serif"
MONO = "Consolas, 'Courier New', monospace"


class Fig:
    def __init__(self, width: int, height: int, title: str) -> None:
        self.parts = [
            f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {width} {height}" width="{width}" '
            f'height="{height}" role="img" aria-label="{escape(title)}">',
            f"<title>{escape(title)}</title>",
            '<defs><pattern id="old" width="8" height="8" patternUnits="userSpaceOnUse" '
            'patternTransform="rotate(45)"><rect width="8" height="8" fill="#f3f4f6"/>'
            '<line x1="0" y1="0" x2="0" y2="8" stroke="#d1d5db" stroke-width="3"/></pattern>']
        for name, colour in (("ink", MUTED), ("red", RED[1]), ("green", GREEN[1]), ("blue", BLUE[1])):
            self.parts.append(
                f'<marker id="{name}" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="7" markerHeight="7" '
                f'orient="auto-start-reverse"><path d="M0,0 L10,5 L0,10 z" fill="{colour}"/></marker>')
        self.parts.append(f'</defs><rect width="{width}" height="{height}" rx="10" fill="#ffffff"/>')

    def box(self, x, y, w, h, colour, rx=5, dash=False, sw=1.4):
        extra = ' stroke-dasharray="5 4"' if dash else ""
        self.parts.append(f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="{rx}" fill="{colour[0]}" '
                          f'stroke="{colour[1]}" stroke-width="{sw}"{extra}/>')

    def text(self, x, y, s, size=14, bold=False, colour=INK, anchor="middle", mono=False):
        self.parts.append(f'<text x="{x}" y="{y}" font-family="{MONO if mono else SANS}" font-size="{size}" '
                          f'fill="{colour}" text-anchor="{anchor}"{" font-weight=" + chr(34) + "600" + chr(34) if bold else ""}>'
                          f"{escape(s)}</text>")

    def tile(self, x, y, w, h, colour, title, sub="", size=14, mono=False, **kw):
        self.box(x, y, w, h, colour, **kw)
        mid = y + h / 2 + size * 0.35
        if sub:
            self.text(x + w / 2, mid - 9, title, size, True, mono=mono)
            self.text(x + w / 2, mid + 10, sub, 12.5, colour=MUTED)
        else:
            self.text(x + w / 2, mid, title, size, True, mono=mono)

    def path(self, d, colour="ink", dash=False, start=False, end=True, sw=1.6):
        stroke = {"ink": MUTED, "red": RED[1], "green": GREEN[1], "blue": BLUE[1]}[colour]
        self.parts.append(
            f'<path d="{d}" fill="none" stroke="{stroke}" stroke-width="{sw}"'
            + (' stroke-dasharray="5 4"' if dash else "")
            + (f' marker-start="url(#{colour})"' if start else "")
            + (f' marker-end="url(#{colour})"' if end else "") + "/>")

    def zoom(self, points):
        self.parts.append(f'<polygon points="{points}" fill="#e5e7eb" opacity="0.55"/>')

    def save(self, name):
        out = Path(__file__).parent / name
        out.write_text("\n".join(self.parts) + "\n</svg>\n", encoding="utf-8", newline="\n")
