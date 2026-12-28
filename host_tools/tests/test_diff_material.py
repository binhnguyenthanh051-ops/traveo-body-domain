"""Tests for diff_material -- the diff an agent gets to read, cut to fit (F-025).

Found on 2026-12-26: the diff of #83 (120 KB) was cut at 60 KB in the middle of a line. The
prompt then had no line break before its end marker, and the Challenger never started. The cut
would also have dropped whole design documents without a word."""
import io
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
import diff_material  # noqa: E402

ADR = "docs/architecture/decisions/ADR-0028-x.md"


def part(path, lines=3, text="+line é"):
    return f"diff --git a/{path} b/{path}\n--- a/{path}\n+++ b/{path}\n" + f"{text}\n" * lines


def test_a_small_diff_is_unchanged_but_design_documents_come_first():
    out = diff_material.select(part("a.py") + part(ADR), 10_000)
    assert out.index(ADR) < out.index("a.py")
    assert "left out" not in out


def test_a_large_diff_keeps_the_design_document_and_names_what_is_left_out():
    out = diff_material.select(part("a.py", 500) + part(ADR) + part("b.py", 500), 3_000)
    assert part(ADR) in out
    assert "left out" in out and "a.py" in out and "b.py" in out


def test_the_result_fits_and_ends_with_a_line_break():
    for limit in (400, 1_000, 5_000):
        out = diff_material.select(part(ADR, 400) + part("a.py", 400), limit)
        assert out.endswith("\n")
        assert len(out.encode("utf-8")) <= limit


def test_a_design_document_too_large_by_itself_is_cut_at_a_line_and_says_so():
    out = diff_material.select(part(ADR, 1_000), 2_000)
    assert "cut here" in out
    assert all(l == "+line é" for l in out.split("\n") if l.startswith("+line"))


PAGE = "docs/architecture/nvm.md"
FIGURE = "docs/architecture/img/nvm-layers.svg"


def test_figures_never_push_out_the_architecture_page_or_the_requirements():
    """#81, 2026-12-28: 74 KB of SVG came before the page, and the Challenger never saw the design."""
    diff = part(FIGURE, 500) + part(PAGE) + part("docs/future-ideas.md", 200) + part("docs/requirements/nvm.md")
    out = diff_material.select(diff, 3_000)
    assert part(PAGE) in out and part("docs/requirements/nvm.md") in out
    assert part(FIGURE, 500) not in out and FIGURE in out          # named as left out


def test_the_order_is_design_requirements_documents_code_generated():
    paths = [FIGURE, "docs/traceability.md", "a.py", "docs/notes.md", "docs/requirements/nvm.md", PAGE]
    out = diff_material.select("".join(part(p) for p in paths), 100_000)
    assert sorted(paths, key=out.index) == [PAGE, "docs/requirements/nvm.md", "docs/notes.md", "a.py",
                                            FIGURE, "docs/traceability.md"]


def test_an_empty_diff_says_so():
    assert "empty" in diff_material.select("", 1_000)


def test_main_reads_stdin_and_writes_utf8(monkeypatch):
    out = io.BytesIO()
    diff_material.main(["--limit", "1000"], stdin=io.BytesIO(part(ADR).encode()), stdout=out)
    assert out.getvalue().decode("utf-8") == part(ADR)
