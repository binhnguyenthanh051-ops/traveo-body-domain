"""The example bytes in docs/architecture/nvm.md section 4.1 are right (F-029).

The Builder takes them as the expected values of its C tests, so nobody else would notice a typo.
They are computed here from the values the page names, with Python's own CRC-32."""
import pathlib
import re
import struct
import zlib

PAGE = pathlib.Path(__file__).resolve().parents[2] / "docs" / "architecture" / "nvm.md"
YES, BLANK = 0x5E771ED0, 0xFFFFFFFF


def words(*values):
    return struct.pack(f"<{len(values)}I", *values)


def with_crc(*values):
    return words(*values, zlib.crc32(words(*values)))


def example(name):
    """The bytes of the hex dump that starts with `name`."""
    text = PAGE.read_text(encoding="utf-8")
    block = re.search(rf"^{re.escape(name)}\n((?:  [0-9A-F]{{4}}: .*\n)+)", text, re.M)
    assert block, f"no example '{name}'"
    return bytes.fromhex("".join(line.split(":", 1)[1] for line in block[1].splitlines()))


def test_the_bank_header():
    copy = with_crc(0x46454531, 7, 0x2000)
    assert example("bank header") == copy * 2 + words(0x52454459, 0xAC71AC71, YES, BLANK)


def test_an_entry_with_data():
    data = bytes([1, 2, 3, 4, 5, 0, 0, 0])
    head = with_crc(3 << 16 | 5, 1 << 24 | 2 << 16 | 0x1FF8, zlib.crc32(data))
    assert example("entry with data") == head + words(0xC0DE0003, YES)
    assert example("data of block 3") == data


def test_an_entry_without_data():
    head = with_crc(4 << 16, 2 << 24 | 1 << 16, zlib.crc32(b""))
    assert example("entry of a lost value") == head + words(0xC0DE0004, YES)
