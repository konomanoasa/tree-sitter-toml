import unittest
from importlib.resources import files
from types import CapsuleType

import tree_sitter_toml as grammar

from tree_sitter import Language, Parser, Query, QueryCursor


class BindingsTest(unittest.TestCase):
    def test_language_capsule_parses_source_with_external_scanner(self):
        capsule = grammar.language()
        self.assertIsInstance(capsule, CapsuleType)
        language = Language(capsule)
        self.assertEqual(language.name, "toml")
        source = b"key = [1, 2]\n"
        tree = Parser(language).parse(source)
        self.assertEqual(tree.root_node.type, "toml")
        self.assertFalse(tree.root_node.has_error)
        self.assertEqual(tree.root_node.text, source)

    def test_packaged_highlights_capture_comment(self):
        language = Language(grammar.language())
        tree = Parser(language).parse(b"# hello\n")
        query = Query(language, grammar.HIGHLIGHTS_QUERY)
        captures = QueryCursor(query).captures(tree.root_node)
        self.assertEqual(
            [
                node.text
                for node in sorted(
                    captures["comment"], key=lambda node: node.start_byte
                )
            ],
            [b"#", b" hello"],
        )

    def test_package_contains_python_type_files(self):
        package = files(grammar)
        for filename in ("binding.pyi", "py.typed"):
            with self.subTest(filename=filename):
                self.assertTrue(package.joinpath(filename).is_file())


if __name__ == "__main__":
    unittest.main()
