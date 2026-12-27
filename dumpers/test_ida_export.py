
# ================================================================================
# >> TG BOT: @imguisource_bot
# >> CHANNEL: @ImGui_Source_FIXNEY (ImGui Source)
# >> BACKUP: @il2cpp_src (shit src 🧨)
# ================================================================================

"""Offline IDA exporter tests. No IDA installation or game files required."""

import json
from pathlib import Path
import struct
from tempfile import TemporaryDirectory
import unittest

from ida_export import IdaExport, ident, structure, type_sizes, usage_slots


class Metadata:
    tables = {"fields": {"count": 0}, "methods": {"count": 3}}
    nt = 4

    def type_kind(self, i):
        return "class"

    def fullname(self, i):
        return "Example.Container"

    def display(self, i, method=False):
        return "Convert" if method else self.fullname(i)

    def get(self, table, i, key, fmt="i"):
        if table == "methods":
            return dict(owner=0, flags=16 if i else 0, returns=0, paramStart=0, paramCount=2)[key]
        if table == "parameters":
            return dict(name=0, type=i+1)[key]
        return dict(parent=-1, fieldStart=-1, fieldCount=0)[key]

    def kind(self, i):
        return (1, 8, 12, 18)[i]

    def type_name(self, i):
        return ("System.Void", "System.Int32&", "System.Single", self.fullname(0))[i]

    def definition(self, i):
        return 0

    def string(self, i):
        return "class"

    def candidates(self, width):
        return ()


class ExportTests(unittest.TestCase):
    def test_32_and_64_bit_usages(self):
        for ptr, fmt in [(4, "<I"), (8, "<Q")]:
            data = b"".join(struct.pack(fmt, x) for x in [0, 0xA0000001, 0x60000003, 0, 0x20000001])
            seg = (1, 6, 0, 0, 0, len(data), len(data), 4)
            self.assertEqual(list(usage_slots(data, [seg], ptr)), [(ptr, 5, 0), (2*ptr, 3, 1)])
            self.assertFalse(list(usage_slots(data, [(1, 5, *seg[2:])], ptr)))

    def test_size_column_and_zero_size(self):
        core = dict(Object=0, Byte=1, Int32=2, Int64=3)
        for width, fmt in [(4, "<I"), (8, "<Q")]:
            data = bytearray(256)
            for i, size in enumerate([2*width+n for n in (0, 1, 4, 8)] + [0]):
                struct.pack_into(fmt, data, 8+i*width, 64+i*16)
                struct.pack_into("<I", data, 64+i*16+12, size)
            seg = (1, 4, 0, 0, 0, 256, 256, 4)
            sizes, info = type_sizes(data, [seg], [8], width, 5, core)
            self.assertEqual(info["instanceSizeColumn"], 12)
            self.assertEqual(sizes, [2*width+n for n in (0, 1, 4, 8)] + [0])
            self.assertEqual(type_sizes(data, [seg], [240], width, 5, core), ([None]*5, None))

    def test_names_padding_and_overlays(self):
        self.assertEqual(ident("class", "item"), "v_class")
        self.assertEqual(ident("9!x", "item"), "v_9_x")
        body = structure("Example", [(4, 4, "int", "v"), (4, 4, "float", "v")], 12)
        self.assertIn("union {", body)
        self.assertIn("float v_2;", body)
        self.assertIn("_gap_0[4]", body)
        self.assertIn("_gap_8[4]", body)

    def test_json_and_header(self):
        export = IdaExport(Metadata(), 8, [16], None, None)
        export.methods = [64, 48, 0]
        raw = struct.pack("<4Q", 0xA0000001, 0x60000003, 0xC0000001, 0x40000007)
        seg = (1, 6, 0, 0, 0, len(raw), len(raw), 8)
        export.specs = ([0, 0, -1], [(2,)], {}, {})
        with TemporaryDirectory() as folder:
            out = Path(folder)
            (out/"stringliterals.json").write_text('[{"value":"x\\u0000y"}]', encoding="utf8")
            stats = export.write(out, "arm64-v8a", "test", raw, [seg])
            result = json.loads((out/"script.json").read_text(encoding="utf8"))
            header = (out/"il2cpp.h").read_text(encoding="ascii")
            self.assertIn("struct Example_Container_o", header)
            self.assertEqual(result["Addresses"], [48, 64])
            self.assertEqual(result["ScriptString"], [dict(Address=0, Value="x\0y")])
            self.assertEqual(result["ScriptMetadataMethod"][0]["MethodAddress"], 48)
            self.assertEqual(stats["methodSpecsWithoutCode"], 1)
            first, second = result["ScriptMethod"]
            self.assertNotEqual(first["Name"], second["Name"])
            self.assertIn("int* arg0_v_class", first["Signature"])
            self.assertIn("*self", first["Signature"])
            self.assertNotIn("*self", second["Signature"])
            self.assertEqual(first["TypeSignature"], "viifi")
            self.assertEqual(second["TypeSignature"], "vifi")


if __name__ == "__main__":
    unittest.main()
