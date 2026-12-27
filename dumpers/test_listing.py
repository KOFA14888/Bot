
# ================================================================================
# -----------------[ TELEGRAM SOURCE ]-----------------
# * BOT:     t.me/imguisource_bot
# * CHANNEL: t.me/ImGui_Source_FIXNEY (ImGui Source)
# * CH 2:    t.me/il2cpp_src (shit src 🧨)
# -----------------------------------------------------
# ================================================================================

import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

from listing import Listing, method_signature, parameter
from native_api import write_api_header
from layouts import write_layouts


class SignatureTests(unittest.TestCase):
    def test_byref_direction(self):
        for flags, expected in [(0, "ref"), (1, "ref"), (2, "out"), (3, "ref")]:
            row = dict(type="T&", name="arg", attrs=hex(flags))
            self.assertEqual(parameter(row), f"{expected} T arg")

    def test_nested_constructors(self):
        method = dict(name=".ctor", flags="0x6", returnType="System.Void")
        owner = "Example.Outer`1+Inner`2"
        self.assertEqual(method_signature(owner, method, [], True),
                         "    public Inner(); // .ctor")
        self.assertEqual(method_signature(owner, method, [], False),
                         "    public System.Void .ctor();")
        method.update(name=".cctor", flags="0x11")
        self.assertEqual(method_signature(owner, method, [], True),
                         "    static Inner(); // .cctor")


class ListingTests(unittest.TestCase):
    def setUp(self):
        tmp = TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.row = dict(index=0, image="Example.dll", name="Example.Table", token="0x1",
                        typeIndex=0, flags="0x1", parent="System.Object", fields=0, methods=2)
        self.members = dict(
            fields=[], interfaces=[], events=[],
            properties=[dict(index=0, token="0x2", name="Item", getterIndex="0", setterIndex="1")],
            methods=[dict(index="0", flags="0x6", name="get_Item", returnType="T",
                          token="0x3", slot=65535, RVA="0"),
                     dict(index="1", flags="0x1", name="set_Item", returnType="System.Void",
                          token="0x4", slot=65535, RVA="0")])
        index = dict(type="System.Int32", name="i", attrs="0")
        self.args = {"0": [index], "1": [index, dict(type="T", name="value", attrs="0")]}

    def render(self, compact=False):
        with (self.root / "dump.cs").open("w", encoding="utf8") as f:
            listing = Listing(f, "arm64-v8a" if compact else "armeabi-v7a", "test", [],
                              declarations_only=compact)
            listing.begin_image("")
            listing.write_type(self.row, self.members, self.args)
            if compact:
                listing.write_manifest(self.root, {})
        return self.root

    def test_compact_listing(self):
        out = self.render(compact=True)
        self.assertEqual({f.name for f in out.iterdir()}, {"dump.cs", "manifest.json"})
        text = (out / "dump.cs").read_text(encoding="utf8")
        self.assertIn("public T this[System.Int32 i] { get; private set; }", text)
        self.assertIn("private void set_Item(System.Int32 i, T value);", text)
        self.assertNotIn("RVA", text)
        report = json.loads((out / "manifest.json").read_text(encoding="utf8"))
        self.assertEqual(report["indexers"], 1)
        self.assertEqual(report["methods"], 2)
        self.assertEqual(report["parameters"], 3)

    def test_detailed_listing_preserves_accessor_references(self):
        self.render()
        text = (self.root / "dump.cs").read_text(encoding="utf8")
        self.assertIn("get #0; set #1;", text)
        self.assertIn("private System.Void set_Item", text)

    def test_header_only(self):
        rows = [("il2cpp_domain_get", "0x0000ABCD"), ("il2cpp_free", "0x00001234")]
        write_api_header(self.root, "armeabi-v7a", "test", rows)
        self.assertEqual([p.name for p in self.root.iterdir()], ["api.h"])
        text = (self.root / "api.h").read_text(encoding="utf8")
        self.assertIn("#include <cstdint>", text)
        self.assertIn("struct api {", text)
        self.assertIn("using addr = std::uintptr_t;", text)
        self.assertIn("addr domain_get = 0xABCD;", text)
        self.assertIn("addr free = 0x1234;", text)
        self.assertNotIn("il2cpp_", text)

    def test_layout_header(self):
        fields = {
            "Example": [dict(name="first", offset=0, width=4),
                        dict(name="flag", offset=10, width=1, bit=5, bits=1, mask="0x20")],
            "Partial": [dict(name="tail", offset=12, width=None)],
        }
        count = write_layouts(self.root, fields, {"Example": 16}, 4, "armeabi-v7a", "test", [], [])
        self.assertEqual(count, 3)
        self.assertEqual({p.name for p in self.root.iterdir()}, {"il2cpp-layouts.h", "il2cpp-layouts.json"})
        text = (self.root / "il2cpp-layouts.h").read_text(encoding="utf8")
        self.assertIn("#include <cstdint>", text)
        self.assertEqual(text.count("using addr = std::uintptr_t;"), 2)
        example, partial = text.split("struct Partial {")
        self.assertIn("struct Example {", example)
        self.assertIn("addr size = 0x10;", example)
        self.assertIn("addr first = 0x0;", example)
        self.assertIn("addr flag = 0xA;", example)
        self.assertIn("addr flag_mask = 0x20;", example)
        self.assertIn("addr flag_shift = 0x5;", example)
        self.assertIn("addr tail = 0xC;", partial)
        self.assertNotIn("addr size", partial)
        self.assertNotIn("unknown_", text)
        self.assertNotIn("namespace", text)

    def test_layout_rejects_overlap_and_short_stride(self):
        fields = {"Example": [dict(name="one", offset=0, width=4), dict(name="two", offset=2, width=2)]}
        with self.assertRaisesRegex(ValueError, "Inconsistent native layout"):
            write_layouts(self.root, fields, {}, 4, "armeabi-v7a", "test", [], [])
        fields["Example"].pop()
        with self.assertRaisesRegex(ValueError, "stride"):
            write_layouts(self.root, fields, {"Example": 2}, 4, "armeabi-v7a", "test", [], [])

    def test_invalid_accessor(self):
        self.members["properties"][0]["setterIndex"] = "9"
        with self.assertRaisesRegex(ValueError, "accessor outside type 0"):
            self.render()


if __name__ == "__main__":
    unittest.main()
