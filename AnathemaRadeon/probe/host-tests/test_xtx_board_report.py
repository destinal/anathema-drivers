# SPDX-License-Identifier: MIT
"""Feed synthetic ATOM images to the offline reporter. No board or firmware file."""
import struct
import subprocess
import sys


ROM, MASTER, FW, SMU, DPM = 0x100, 0x200, 0x300, 0x400, 0x580
SIZE = 2048


def put(image, at, value):
    struct.pack_into("<H", image, at, value)


def slot(index):
    return MASTER + 4 + 2 * index


def fixture():
    b = bytearray(SIZE)
    b[:3] = bytes([0x55, 0xaa, SIZE // 512])
    put(b, 0x48, ROM)
    struct.pack_into("<HBB4s", b, ROM, 40, 2, 2, b"ATOM")
    struct.pack_into("<HH", b, ROM + 24, 0x1eae, 0x7901)
    put(b, ROM + 32, MASTER)
    struct.pack_into("<HBB", b, MASTER, 74, 2, 1)
    # Place the tables in a different order from their directory slots.
    for index, pos, size, major, minor in [(2, DPM, 460, 5, 0), (4, FW, 108, 3, 4),
                                          (8, SMU, 288, 4, 0)]:
        put(b, slot(index), pos)
        struct.pack_into("<HBB", b, pos, size, major, minor)
    struct.pack_into("<I", b, FW + 4, 0x1601020a)
    struct.pack_into("<I", b, FW + 16, 0x00104001)
    struct.pack_into("<I", b, FW + 60, 3900)
    struct.pack_into("<I", b, FW + 84, 4096)
    return b


def check(b, *, failure=None, raw=False):
    if not raw:
        b[0x40] = (b[0x40] - sum(b)) & 255
    p = subprocess.run([sys.argv[1]], input=b, capture_output=True, timeout=10)
    if failure is None:
        assert p.returncode == 0 and not p.stderr, p
        return p.stdout.decode().splitlines()
    assert p.returncode == 1 and not p.stdout, p
    assert p.stderr.decode() == "xtx_board_report: " + failure + "\n", p


def main():
    b = fixture()
    expected = [
        "ROM bytes=2048 subsystem=1eae:7901 master=2.1 master_bytes=74",
        "FirmwareInfo 3.4 bytes=108 selector=3900",
        "revision=1601020a capability=00104001 two_stage_bit=clear reserved_kib=4096",
        "entry=2 SMC DPM 5.0 bytes=460 payload_bytes=456",
        "entry=8 SMU Info 4.0 bytes=288 payload_bytes=284",
        "entry=15 PowerPlay Info absent",
        "Offline metadata only. Active power table and policy unknown.",
    ]
    assert check(b) == expected
    # An explicit zero offset differs from a missing directory slot.
    put(b, MASTER, 35)
    check(b, failure="master table does not cover all requested slots")
    put(b, MASTER, 36)
    assert check(b)[1:] == expected[1:]
    put(b, slot(2), 0)
    assert check(b)[3:5] == ["entry=2 SMC DPM absent", expected[4]]
    put(b, slot(8), 0)
    assert check(b)[3:6] == ["entry=2 SMC DPM absent", "entry=8 SMU Info absent", expected[5]]
    struct.pack_into("<I", b, FW + 84, 0)
    assert check(b)[2].endswith("reserved_kib=0")
    b[FW + 3] = 2
    old = check(b)
    assert old[1] == "FirmwareInfo 3.2 bytes=108 selector=unknown"
    assert old[2].endswith("reserved_kib=unknown")

    # Both fields can exceed 16 bits. Their availability depends on the layout.
    b = fixture()
    struct.pack_into("<HH", b, ROM + 24, 0x1002, 0xabcd)
    struct.pack_into("<I", b, FW + 16, 0x400)
    struct.pack_into("<I", b, FW + 60, 0x80010001)
    struct.pack_into("<I", b, FW + 84, 0x80000001)
    put(b, FW, 88)
    wide = check(b)
    assert "subsystem=1002:abcd " in wide[0]
    assert wide[1] == "FirmwareInfo 3.4 bytes=88 selector=2147549185"
    assert wide[2] == "revision=1601020a capability=00000400 two_stage_bit=set reserved_kib=2147483649"
    put(b, FW, 87)
    assert check(b)[2].endswith("reserved_kib=unknown")
    put(b, FW, 108)
    b[FW + 3] = 3
    assert check(b)[1:3] == ["FirmwareInfo 3.3 bytes=108 selector=2147549185",
                             wide[2].replace("2147483649", "unknown")]
    struct.pack_into("<I", b, FW + 60, 0)
    assert check(b)[1].endswith("selector=unknown")

    # A header ending at EOF is present even if its payload is empty.
    b = fixture()
    put(b, slot(15), SIZE - 4)
    struct.pack_into("<HBB", b, SIZE - 4, 4, 7, 9)
    assert check(b)[5] == "entry=15 PowerPlay Info 7.9 bytes=4 payload_bytes=0"
    for n in (0, 3, 5):
        put(b, SIZE - 4, n)
        check(b, failure="invalid table length")
    for offset in (1, 0x49, SIZE - 3, SIZE, 65535):
        put(b, slot(15), offset)
        check(b, failure="invalid table offset")
    for offset in (ROM, MASTER, FW, DPM, SMU):
        put(b, slot(15), offset)
        check(b, failure="overlapping reported tables")
    # An exact boundary between two tables is legal. Crossing it by one is not.
    put(b, slot(15), DPM + 460)
    struct.pack_into("<HBB", b, DPM + 460, 4, 1, 0)
    assert check(b)[5].endswith("bytes=4 payload_bytes=0")
    put(b, slot(15), DPM - 4)
    struct.pack_into("<HBB", b, DPM - 4, 4, 1, 0)
    assert check(b)[5].endswith("bytes=4 payload_bytes=0")
    put(b, DPM - 4, 5)
    check(b, failure="overlapping reported tables")

    # Changing payload bytes cannot establish compatibility. A larger table
    # with the same revision only changes the two lengths in the report.
    b = fixture()
    b[DPM + 4:DPM + 460] = b"Z" * 456
    assert check(b) == expected
    put(b, DPM, 492)
    assert check(b) == expected[:3] + ["entry=2 SMC DPM 5.0 bytes=492 payload_bytes=488"] + expected[4:]

    # The maximum image extends beyond 16-bit offsets. Cross that boundary
    # with a header and put the end of the table exactly at EOF.
    b = fixture()
    b.extend(bytes(255 * 512 - len(b)))
    b[2] = 255
    put(b, slot(2), 0xfffe)
    struct.pack_into("<HBB", b, 0xfffe, len(b) - 0xfffe, 5, 0)
    large = check(b)
    assert large[0] == expected[0].replace("2048", "130560")
    assert large[3] == "entry=2 SMC DPM 5.0 bytes=65026 payload_bytes=65022"
    check(b + b"\0", failure="expected one image of the length declared at byte 2", raw=True)
    put(b, 0xfffe, len(b) - 0xfffe + 1)
    check(b, failure="invalid table length")

    b = fixture()
    b[FW + 3] = 5
    check(b, failure="unsupported-version")
    b = fixture()
    assert check(b) == expected
    b[-1] ^= 1
    check(b, failure="ROM checksum mismatch", raw=True)
    b[-1] ^= 1
    for wrong in (b"", b[:2], b[:2] + b"\0" + b[3:], b[:-1], b + b"\0", b + b):
        check(wrong, failure="expected one image of the length declared at byte 2", raw=True)
    assert check(b, raw=True) == expected
    print("Offline board report passed with synthetic ROMs")


if __name__ == "__main__":
    if not __debug__:
        raise SystemExit("Assertions required")
    main()
