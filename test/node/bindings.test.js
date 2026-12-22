import assert from "node:assert/strict";
import { test } from "node:test";
import language from "@konomanoasa/tree-sitter-toml";
import Parser from "tree-sitter";

test("Node.js language parses multiline TOML strings with the scanner and exposes node metadata", () => {
  const parser = new Parser();
  parser.setLanguage(language);
  assert.equal(parser.getLanguage(), language);
  const source = 'key = """value\n"""\n';
  const root = parser.parse(source).rootNode;
  assert.equal(root.type, "toml");
  assert.equal(root.hasError, false);
  assert.equal(root.text, source);
  assert.equal(root.descendantsOfType("syntax_issue").length, 0);
  assert.equal(root.descendantsOfType("ml_basic_string").length, 1);
  assert.ok(
    language.nodeTypeInfo.some((node) => node.type === "toml" && node.named),
  );
});

test("Node.js packaged highlights capture TOML comments", () => {
  const parser = new Parser();
  parser.setLanguage(language);
  const root = parser.parse("# hello\n").rootNode;
  const query = new Parser.Query(language, language.HIGHLIGHTS_QUERY);
  assert.deepEqual(
    query.captures(root).map(({ name, node }) => [name, node.text]),
    [
      ["comment", "#"],
      ["comment", " hello"],
    ],
  );
});
