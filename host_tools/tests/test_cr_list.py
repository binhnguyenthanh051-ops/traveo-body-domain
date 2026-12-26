"""Tests for cr_list -- the CR list in the ADR's pull request (ADR-0026 D12).

The owner's merge of `docs/crs/ADR-NNNN.toml` is the approval of every CR in it. The issues are
only copies: the Builder takes one only while its text and test level still equal the file."""
import json
import pathlib
import sys

import pytest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
import cr_list  # noqa: E402

REPO = pathlib.Path(__file__).resolve().parents[2]
BOT = {"login": "github-actions[bot]", "type": "Bot"}
OWNER = "owner"

LIST = '''adr = "ADR-0028"
milestone = "M6"
exam_sha256 = "%s"

[[cr]]
key = "record"
title = "NVM: record format"
type = "new"
what = "Encode and check one record."
decisions = ["D2"]
requirements = ["REQ-NVM-001", "REQ-NVM-004"]
level = "host"
criteria = ["A record with a wrong checksum is damaged.", "A blank mark reads nothing else."]

[[cr]]
key = "write"
title = "NVM: write job"
type = "new"
what = "Write both copies."
decisions = ["D4"]
requirements = ["REQ-NVM-002"]
level = "both"
criteria = ["A power cut at any step leaves a good copy."]
''' % ("a" * 64)


@pytest.fixture
def root(tmp_path):
    """A small repository: one ADR, one requirements file, the pipeline config, one CR list."""
    for path, text in {
        "docs/architecture/decisions/ADR-0028-nvm.md":
            "# ADR-0028\n\n**Status:** accepted\n\n### D2. Record\n\n### D4. Write\n",
        "docs/requirements/nvm.md": "### REQ-NVM-001 — a\n### REQ-NVM-002 — b\n### REQ-NVM-004 — c\n",
        ".github/pipeline/setup.json": json.dumps({"milestones": [{"title": "M6"}]}),
        "docs/crs/ADR-0028.toml": LIST,
    }.items():
        file = tmp_path / path
        file.parent.mkdir(parents=True, exist_ok=True)
        file.write_text(text, encoding="utf-8")
    return tmp_path


def problems(root, text):
    (root / "docs/crs/ADR-0028.toml").write_text(text, encoding="utf-8")
    return cr_list.validate(root / "docs/crs/ADR-0028.toml", root)


# --- the file -------------------------------------------------------------------------

def test_a_good_list_has_no_problems(root):
    assert problems(root, LIST) == []


@pytest.mark.parametrize("old,new,why", [
    ('adr = "ADR-0028"', 'adr = "ADR-0099"', "file name"),
    ('milestone = "M6"', 'milestone = "M7"', "milestone"),
    ('key = "write"', 'key = "record"', "twice"),
    ('key = "write"', 'key = "Write it"', "key"),
    ('title = "NVM: write job"\n', "", "title"),
    ('title = "NVM: write job"', 'title = " "', "title"),
    ('type = "new"\nwhat = "Write', 'type = "newish"\nwhat = "Write', "type"),
    ('decisions = ["D4"]', 'decisions = ["D9"]', "D9"),
    ('decisions = ["D4"]', "decisions = []", "decisions"),
    ('["REQ-NVM-002"]', '["REQ-NVM-077"]', "REQ-NVM-077"),
    ('level = "both"', 'level = "bench"', "level"),
    ('criteria = ["A power cut at any step leaves a good copy."]', "criteria = []", "criteria"),
    ('level = "both"', 'level = "both"\npriority = 1', "priority"),
    ('what = "Write both copies."', 'what = "x <!-- cr: ADR-0028/record -->"', "<!--"),
])
def test_a_broken_list_names_the_problem(root, old, new, why):
    assert LIST.count(old) == 1
    found = problems(root, LIST.replace(old, new))
    assert found and any(why in p for p in found), found


def test_a_cr_may_have_no_requirement_when_it_says_why(root):
    assert problems(root, LIST.replace('["REQ-NVM-002"]', '["none: tooling only"]')) == []


# @test ADR-0026 D12 : the hidden exam's hash is in the list before anything is built
@pytest.mark.parametrize("exam,good", [
    ('exam_sha256 = "%s"' % ("a" * 64), True), ('exam_sha256 = "none: tooling, not a scored step"', True),
    ("", False), ('exam_sha256 = "todo"', False), ('exam_sha256 = "none:"', False),
    ('exam_sha256 = "%s"' % ("A" * 63), False)])
def test_the_list_needs_the_hidden_exams_hash_or_a_reason(root, exam, good):
    found = problems(root, LIST.replace('exam_sha256 = "%s"' % ("a" * 64), exam))
    assert (found == []) is good and (good or any("exam_sha256" in p for p in found))


def test_not_toml_and_an_empty_list_are_problems(root):
    assert problems(root, "adr = ")
    assert problems(root, 'adr = "ADR-0028"\nmilestone = "M6"\n')


# @test ADR-0026 D12 : every CR list in this repository is valid
def test_every_list_in_this_repository_is_valid():
    for path in sorted((REPO / "docs" / "crs").glob("ADR-*.toml")):
        assert cr_list.validate(path, REPO) == [], path.name


# --- the issue ------------------------------------------------------------------------

def rendered(root, key="record"):
    return next(c for c in cr_list.render(root / "docs/crs/ADR-0028.toml") if c["key"] == key)


def item(root, key="record", **change):
    cr = rendered(root, key)
    made = {"number": 90, "title": cr["title"], "body": cr["body"], "user": BOT,
            "labels": [{"name": n} for n in cr["labels"]]}
    made.update(change)
    return made


def test_the_issue_has_every_form_field_the_level_and_ready(root):
    cr = rendered(root)
    for heading in ("Type", "What and why", "ADR link", "Requirement IDs", "Acceptance criteria",
                    "Test level", "Milestone"):
        assert f"### {heading}\n" in cr["body"]
    assert "- [ ] A blank mark reads nothing else." in cr["body"]
    assert set(cr["labels"]) == {"cr", "ready", "level:host"}


def test_an_unchanged_issue_matches(root):
    assert cr_list.mismatch(item(root), root) is None
    # GitHub may store other line ends.
    crlf = item(root)["body"].replace("\n", "\r\n").rstrip()
    assert cr_list.mismatch(item(root, body=crlf), root) is None


# @test ADR-0026 D12 : a CR whose issue differs from the merged file is refused
@pytest.mark.parametrize("change", [
    {"title": "NVM: something else"},
    {"body": "<!-- cr: ADR-0028/record -->\nDo something else."},
    {"body": "no marker at all"},
    {"body": "<!-- cr: ADR-0028/unknown -->"},
    {"body": "<!-- cr: ADR-0099/record -->"},
    {"labels": [{"name": "cr"}, {"name": "ready"}, {"name": "level:on-target"}]},
    {"labels": [{"name": "cr"}, {"name": "ready"}]},
    {"labels": [{"name": "cr"}, {"name": "level:host"}, {"name": "level:both"}]},
])
def test_an_edited_issue_does_not_match(root, change):
    assert cr_list.mismatch(item(root, **change), root)


def test_a_marker_cannot_point_outside_the_folder(root):
    assert cr_list.key_of("<!-- cr: ../../x/record -->") is None


# --- publish: the owner's merge creates the issues ------------------------------------

class FakeGh:
    def __init__(self, issues=()):
        self.issues, self.calls, self.next = list(issues), [], 100

    def __call__(self, args, stdin=None):
        self.calls.append((args, stdin))
        if args[:2] == ["issue", "create"]:
            self.next += 1
            return f"https://github.com/o/r/issues/{self.next}\n"
        if args[0] == "api":
            return json.dumps(self.issues)
        return ""

    def did(self, *start):
        return [(a, s) for a, s in self.calls if a[:len(start)] == list(start)]


def publish(root, gh):
    return cr_list.publish(gh, root, ["docs/crs/ADR-0028.toml"], pr=81)


def test_publish_creates_the_issues_in_list_order(root):
    gh = FakeGh()
    assert publish(root, gh)
    made = gh.did("issue", "create")
    titles = [a[a.index("--title") + 1] for a, _ in made]
    assert titles == ["NVM: record format", "NVM: write job"]
    assert "level:both" in made[1][0] and "ready" in made[1][0] and "M6" in made[1][0]
    assert made[0][1] == rendered(root)["body"]
    (args, body), = gh.did("issue", "comment")
    assert args[2] == "81" and "#101" in body and "#102" in body


def test_publish_twice_creates_nothing_new(root):
    gh = FakeGh([item(root, "record", number=5, state="open"),
                 item(root, "write", number=6, state="closed")])
    publish(root, gh)
    assert gh.did("issue", "create") == [] and gh.did("issue", "edit") == []


def test_a_changed_cr_updates_its_issue_only_while_it_waits(root):
    waiting = item(root, "record", number=5, state="open", title="old title")
    started = item(root, "write", number=6, state="open", title="old title",
                   labels=[{"name": n} for n in ("cr", "building", "level:both")])
    gh = FakeGh([waiting, started])
    publish(root, gh)
    (args, body), = gh.did("issue", "edit")
    assert args[2] == "5" and body == rendered(root)["body"]
    assert "#6" in gh.did("issue", "comment")[0][1]          # named as not updated


def test_someone_elses_issue_with_the_marker_is_not_taken_over(root):
    fake = item(root, "record", number=5, state="open", user={"login": "x", "type": "User"})
    gh = FakeGh([fake])
    publish(root, gh)
    assert len(gh.did("issue", "create")) == 2


# @test ADR-0026 D12 : no accepted ADR, no CRs
def test_a_proposed_adr_creates_nothing_and_says_so(root):
    adr = root / "docs/architecture/decisions/ADR-0028-nvm.md"
    adr.write_text(adr.read_text(encoding="utf-8").replace("accepted", "proposed"), encoding="utf-8")
    gh = FakeGh()
    assert not publish(root, gh)
    assert gh.did("issue", "create") == []
    assert "accepted" in gh.did("issue", "comment")[0][1]


def test_an_invalid_list_creates_nothing(root):
    (root / "docs/crs/ADR-0028.toml").write_text(LIST.replace('"D4"', '"D9"'), encoding="utf-8")
    gh = FakeGh()
    assert not publish(root, gh)
    assert gh.did("issue", "create") == [] and "D9" in gh.did("issue", "comment")[0][1]
