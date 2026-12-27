"""Synthetic fixtures for metadata value decoding and listing."""

# ================================================================================
# Shared via @imguisource_bot
# Follow ImGui Source: https://t.me/ImGui_Source_FIXNEY
# Follow shit src 🧨: https://t.me/il2cpp_src
# ================================================================================


import json
import struct
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

from listing import declaration, field, method_signature, parameter
from managed import Metadata, Reader, generic_name, literal_table, open_generic, write_literals


def stream(data):
    return Reader(data, 0, len(data))


class ValueTests(unittest.TestCase):
    def test_compressed_integer_boundaries(self):
        cases = [
            ("00", 0), ("01", -1), ("7e", 63), ("8080", 64),
            ("bfff", -8192), ("c0004000", 8192), ("f000000020", 0x10000000),
            ("fe", 2147483647), ("ff", -2147483648),
        ]
        for data, expected in cases:
            self.assertEqual(stream(bytes.fromhex(data)).signed(), expected)
        self.assertEqual(stream(b"\xff").scalar(9), "4294967295U")
        self.assertEqual(stream(b"\x00"*7 + b"\x80").scalar(10), "-9223372036854775808L")

    def test_truncated_or_invalid_values(self):
        for data in (b"\x80", b"\xc0\x01", b"\xf0\x00\x00", b"\xe0"):
            with self.assertRaises(ValueError):
                stream(data).unsigned()
        with self.assertRaises(ValueError):
            Reader(b"\x04ab", 0, 2).scalar(14)
        with self.assertRaises(ValueError):
            stream(b"\x02").scalar(2)

    def test_csharp_literals(self):
        self.assertEqual(stream(b"\x01").scalar(14), "null")
        self.assertEqual(stream(b"\x00").scalar(14), '""')
        self.assertEqual(stream(b'\x06"\n\x00').scalar(14), '"\\"\\n\\u0000"')
        self.assertEqual(stream(b"'\x00").scalar(3), "'\\''")
        self.assertEqual(stream(struct.pack("<f", 0.1)).scalar(12), "0.1f")
        self.assertEqual(stream(struct.pack("<d", float("-inf"))).scalar(13), "double.NegativeInfinity")

    def test_literal_index_at_end(self):
        raw = bytes(380) + b"\0a\xc3\xa9" + struct.pack("<4I", 0, 0, 2, 4)
        header = {3, 4, 16, 380, 384}
        (index, start, offsets), = literal_table(raw, header)
        self.assertEqual((index, start), (384, 380))
        with TemporaryDirectory() as root:
            output = Path(root) / "stringliterals.json"
            write_literals(output, raw, start, offsets)
            rows = json.loads(output.read_text(encoding="utf8"))
            self.assertEqual([r["value"] for r in rows], ["", "\0a", "\xe9"])
            for row in rows:
                x = row["offset"]
                self.assertEqual(row["value"].encode(), raw[x:x+row["length"]])
            with self.assertRaises(ValueError):
                write_literals(output, raw, start, [0, 100])
        self.assertFalse(list(literal_table(raw[:-1], header)))
        self.assertFalse(list(literal_table(raw[:384]+struct.pack("<4I", 0, 3, 2, 4), header)))

    def test_attribute_arrays_and_image_local_tokens(self):
        meta = Metadata(bytes(380), {}, str, 2, None, lambda i: "X", None, None)
        self.assertEqual(meta.attr_value(stream(bytes.fromhex("1d060500000102"))), "new byte[] { 0, 1, 2 }")
        self.assertEqual(meta.attr_value(stream(bytes.fromhex("ff00"))), "typeof(X)")
        meta.attributes = {(0, 1): ["A"], (1, 1): ["B(2)", "C"]}
        self.assertEqual(meta.annotation(0, 1), "[A]")
        self.assertEqual(meta.annotation(1, 1, "return: "), "[return: B(2)] [return: C]")
        self.assertEqual(meta.annotation(2, 1), "")


class DeclarationTests(unittest.TestCase):
    def test_nested_and_open_generics(self):
        self.assertEqual(generic_name("A`1+B`2", ["X", "Y", "Z"]), "A<X>+B<Y, Z>")
        self.assertEqual(generic_name("Outer`2+Entry", ["K", "V"]), "Outer<K, V>+Entry")
        self.assertEqual(open_generic("A`1+B`2"), "A<>+B<,>")
        self.assertEqual(generic_name("Map", ["T"]), "Map<T>")

    def test_declaration_and_constants(self):
        row = dict(name="E", flags="0x101", parent="System.Enum", kind="enum")
        self.assertEqual(declaration(row, [], [dict(name="value__", type="System.Byte")]),
                         "public enum E : System.Byte")
        f = dict(flags="0x8056", type="System.String", name="Value", value="null")
        self.assertEqual(field(f, True), "    public const System.String Value = null;")
        f.update(value='""')
        self.assertIn(' = "";', field(f, True))

    def test_generic_method_signature_and_readonly_ref(self):
        p = dict(type="T&", attrs="0x1", attributes="[System.Runtime.CompilerServices.IsReadOnlyAttribute]", name="x")
        self.assertTrue(parameter(p).endswith(" in T x"))
        m = dict(flags="0x16", name="F", displayName="F<T>", constraints="where T : struct",
                 returnType="T&", returnAttributes=p["attributes"])
        arg = dict(type="System.Int32", name="n", default="0")
        self.assertEqual(method_signature("C", m, [arg], False),
                         "    public static ref readonly T F<T>(System.Int32 n = 0) where T : struct;")


if __name__ == "__main__":
    unittest.main()
