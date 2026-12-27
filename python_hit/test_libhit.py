import ctypes
import struct
import unittest

import libhit


class TestLibhit(unittest.TestCase):
    def setUp(self) -> None:
        # Layout:
        # 0x00: E8 0B 00 00 00             (call +0x0B -> 0x10)
        # 0x05: i32(-42)
        # 0x09: f32(1.5)
        # 0x0D: 90 90 90
        # 0x10: u32(0xDEADBEEF)
        # 0x14: u64(0x1122334455667788)
        # 0x1C: b"libhit_ok\x00XYZ"
        # 0x29: EB FE                      (jmp -2 -> 0x29)
        self.data = (
            b"\xE8" + struct.pack("<i", 0x0B)
            + struct.pack("<i", -42)
            + struct.pack("<f", 1.5)
            + b"\x90\x90\x90"
            + struct.pack("<I", 0xDEADBEEF)
            + struct.pack("<Q", 0x1122334455667788)
            + b"libhit_ok\x00XYZ"
            + b"\xEB\xFE"
        )

    def test_constants(self) -> None:
        for name in ("match_constant", "match_imm", "match_address", "auto", "scalar"):
            self.assertIsInstance(getattr(libhit, name), int)

    def test_parser_pattern(self) -> None:
        self.assertEqual(
            libhit.parser_pattern("48 8B ?? 5? ?9 F"),
            [0xFF48, 0xFF8B, 0x0000, 0xF050, 0x0F09, 0xFF0F],
        )
        self.assertEqual(libhit.parser_pattern("  e8\t?\nff  "), [0xFFE8, 0x0000, 0xFFFF])

        for bad in ("", "   ", "GG", "123"):
            with self.assertRaises(ValueError):
                libhit.parser_pattern(bad)
        for bad_type in (123, b"48 8B"):
            with self.assertRaises(TypeError):
                libhit.parser_pattern(bad_type)  # type: ignore[arg-type]

    def test_search_pattern(self) -> None:
        buf = bytes.fromhex("90 90 48 8B 05 11 22 33 44 90 48 8B 05 55 66 77 88 90 48 8B 05 99 AA BB CC")

        self.assertEqual(libhit.search_pattern(buf, "48 8B 05 ?? ??"), 2)
        self.assertEqual(libhit.search_pattern(buf, "48 8B 05 ?? ??", index=2), 10)
        self.assertEqual(libhit.search_pattern(buf, "48 8B 05 ?? ??", index=3), 18)
        self.assertIsNone(libhit.search_pattern(buf, "48 8B 05 ?? ??", index=4))
        self.assertIsNone(libhit.search_pattern(buf, "DE AD BE EF"))
        self.assertIsNone(libhit.search_pattern(b"", "48 8B"))
        self.assertIsNone(libhit.search_pattern(buf, "??"))  # < 2 exact anchors
        self.assertEqual(libhit.search_pattern(bytearray(buf), "48 8B 05", mode=libhit.scalar), 2)
        self.assertEqual(libhit.search_pattern(memoryview(buf), "48 8B 05", mode=libhit.auto), 2)

        # filter collects all matches (index auto-defaults to 0)
        hits: list[tuple[int, int]] = []
        res = libhit.search_pattern(
            buf,
            "48 8B 05",
            filter=lambda off, nth: (hits.append((off, nth)), False)[1],
        )
        self.assertIsNone(res)
        self.assertEqual(hits, [(2, 1), (10, 2), (18, 3)])

        # filter early stop
        self.assertEqual(
            libhit.search_pattern(buf, "48 8B 05", filter=lambda off, nth: nth == 2),
            10,
        )

        # exception propagation
        def boom(off: int, nth: int) -> bool:
            if nth == 2:
                raise RuntimeError("boom")
            return False

        with self.assertRaisesRegex(RuntimeError, "boom"):
            libhit.search_pattern(buf, "48 8B 05", filter=boom)

        with self.assertRaises(TypeError):
            libhit.search_pattern(buf, "48 8B", filter=123)  # type: ignore[arg-type]
        with self.assertRaises(ValueError):
            libhit.search_pattern(buf, "48 8B", index=-1)
        with self.assertRaises(ValueError):
            libhit.search_pattern(buf, "48 8B", mode=999)

    def test_search_pattern_range(self) -> None:
        raw = (
            b"\x90\x90"
            + b"\xE8" + struct.pack("<i", 0x10) + b"\x90"
            + b"\x48\xB8" + struct.pack("<Q", 0x1122334455667788)
            + b"\x90\x90"
            + b"\xE8" + struct.pack("<i", -0x19) + b"\x90"
            + b"\xAA\xBB"
        )
        buf = ctypes.create_string_buffer(raw, len(raw))
        start = ctypes.addressof(buf)
        end = start + len(raw)

        self.assertEqual(
            libhit.search_pattern_range(start, end, "48 B8 ?? ??"),
            (True, start + 0x08),
        )
        self.assertEqual(
            libhit.search_pattern_range(start, end, "48 B8 ?? ??", offset=2, type=libhit.match_address),
            (True, start + 0x0A),
        )
        self.assertEqual(libhit.search_pattern_range(start, end, "DE AD BE EF"), (False, None))
        self.assertEqual(libhit.search_pattern_range(end, start, "48 B8"), (False, None))
        self.assertEqual(libhit.search_pattern_range(start, start, "48 B8"), (False, None))

        # match_imm (forward and negative rel32)
        self.assertEqual(
            libhit.search_pattern_range(start, end, "E8 10 00", type=libhit.match_imm),
            (True, start + 0x17),
        )
        self.assertEqual(
            libhit.search_pattern_range(start, end, "E8 E7 FF", type=libhit.match_imm),
            (True, start + 0x00),
        )

        # match_constant size=1/2/4/8
        self.assertEqual(
            libhit.search_pattern_range(start, end, "48 B8", offset=2, size=1, type=libhit.match_constant),
            (True, 0x88),
        )
        self.assertEqual(
            libhit.search_pattern_range(start, end, "48 B8", offset=2, size=2, type=libhit.match_constant),
            (True, 0x7788),
        )
        self.assertEqual(
            libhit.search_pattern_range(start, end, "48 B8", offset=2, size=4, type=libhit.match_constant),
            (True, 0x55667788),
        )
        self.assertEqual(
            libhit.search_pattern_range(start, end, "48 B8", offset=2, size=8, type=libhit.match_constant),
            (True, 0x1122334455667788),
        )

        # tail read bounds protection & invalid patterns
        self.assertEqual(
            libhit.search_pattern_range(start, end, "AA BB", offset=0, size=4, type=libhit.match_constant),
            (False, None),
        )
        self.assertEqual(
            libhit.search_pattern_range(start, end, "AA BB", offset=0, type=libhit.match_imm),
            (False, None),
        )
        self.assertEqual(libhit.search_pattern_range(start, end, "   "), (False, None))
        self.assertEqual(libhit.search_pattern_range(start, end, "E8 ?? ??"), (False, None))

        # filter + mode
        hits: list[tuple[int, int]] = []
        res = libhit.search_pattern_range(
            start,
            end,
            "E8 ?? ?? ?? ?? 90",
            type=libhit.match_imm,
            filter=lambda off, nth: (hits.append((off, nth)), nth == 2)[1],
            mode=libhit.scalar,
        )
        self.assertEqual(res, (True, start + 0x00))
        self.assertEqual(hits, [(0x02, 1), (0x14, 2)])

        with self.assertRaises(ZeroDivisionError):
            libhit.search_pattern_range(start, end, "48 B8", filter=lambda off, nth: 1 / 0)

        with self.assertRaises(OverflowError):
            libhit.search_pattern_range(-1, end, "48 B8")
        with self.assertRaises(TypeError):
            libhit.search_pattern_range("bad", end, "48 B8")  # type: ignore[arg-type]
        with self.assertRaises(ValueError):
            libhit.search_pattern_range(start, end, "48 B8", size=3, type=libhit.match_constant)
        with self.assertRaises(ValueError):
            libhit.search_pattern_range(start, end, "48 B8", type=99)
        with self.assertRaises(ValueError):
            libhit.search_pattern_range(start, end, "48 B8", offset=-1)
        with self.assertRaises(ValueError):
            libhit.search_pattern_range(start, end, "48 B8", size=-1)
        with self.assertRaises(TypeError):
            libhit.search_pattern_range(start, end, "48 B8", filter=123)  # type: ignore[arg-type]
        with self.assertRaises(ValueError):
            libhit.search_pattern_range(start, end, "48 B8", index=-1)
        with self.assertRaises(ValueError):
            libhit.search_pattern_range(start, end, "48 B8", mode=999)

    def test_resolve_helpers(self) -> None:
        data = self.data

        self.assertEqual(libhit.resolve_address(data, 0x05, 2), 0x07)
        self.assertEqual(libhit.resolve_address(data, 0x05, -2), 0x03)
        self.assertEqual(libhit.resolve_offset(data, 0x10, base=0x04, offset=2), 0x0E)

        self.assertEqual(libhit.resolve_relative(data, 0x00), 0x10)
        self.assertEqual(
            libhit.resolve_relative(data, 0x29, disp_offset=1, instr_size=2, disp_size=1, signed=True),
            0x29,
        )

        self.assertEqual(libhit.resolve_value(data, 0x10), 0xDEADBEEF)
        self.assertEqual(libhit.resolve_value(data, 0x05, "i32"), -42)
        self.assertEqual(libhit.resolve_value(data, 0x05, "i"), -42)
        self.assertEqual(libhit.resolve_value(data, 0x09, "f32"), 1.5)
        self.assertEqual(libhit.resolve_value(data, 0x10, "u32"), 0xDEADBEEF)
        self.assertEqual(libhit.resolve_value(data, 0x14, "u64"), 0x1122334455667788)
        self.assertEqual(libhit.resolve_value(data, 0x10, "u8", offset=0), 0xEF)
        self.assertEqual(libhit.resolve_value(data, 0x10, "u16", offset=2), 0xDEAD)

        self.assertEqual(libhit.resolve_bytes(data, 0x1C, 6), b"libhit")
        self.assertEqual(libhit.resolve_bytes(data, 0x1C, 3, offset=7), b"ok\x00")

        self.assertEqual(libhit.resolve_string(data, 0x1C), b"libhit_ok")
        self.assertEqual(libhit.resolve_string(data, 0x1C, max_len=6), b"libhit")
        self.assertEqual(libhit.resolve_string(data, 0x1C, offset=10, max_len=5), b"XYZ\xEB\xFE")
        self.assertEqual(libhit.resolve_string(b"\x00", 0), b"")

        self.assertEqual(libhit.resolve_relative_value(data, 0x00), 0xDEADBEEF)
        self.assertEqual(libhit.resolve_relative_value(data, 0x00, "u32"), 0xDEADBEEF)
        self.assertEqual(libhit.resolve_relative_value(data, 0x00, "I", 0, 1, 5, 4, True), 0xDEADBEEF)

        # format / parameter validation errors
        with self.assertRaises(ValueError):
            libhit.resolve_relative(data, 0, disp_size=3)
        with self.assertRaises(ValueError):
            libhit.resolve_relative(data, 0, disp_offset=-1)
        with self.assertRaises(ValueError):
            libhit.resolve_value(data, 0, "bad")  # type: ignore[arg-type]
        with self.assertRaises(ValueError):
            libhit.resolve_bytes(data, 0, -1)
        with self.assertRaises(ValueError):
            libhit.resolve_string(data, 0, max_len=-1)


if __name__ == "__main__":
    unittest.main(verbosity=2)
