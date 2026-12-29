import assert from "node:assert/strict";
import { readdirSync, readFileSync } from "node:fs";
import { join } from "node:path";
import { test } from "node:test";
import { root } from "../scripts/tree-sitter.js";
import { parseCst } from "./support/cst.js";
import { createParser, parse } from "./support/parser.js";

function parseCorpus(text) {
  const sections = text.split("==================\n");
  assert.equal(sections.shift(), "", "corpus must begin with a header");
  assert.equal(sections.length % 2, 0, "corpus headers must be paired");
  const cases = [];
  for (let index = 0; index < sections.length; index += 2) {
    const [name, ...attributes] = sections[index].trimEnd().split("\n");
    assert.ok(name, "corpus case must have a name");
    for (const attribute of attributes) {
      assert.equal(
        attribute,
        ":cst",
        `unsupported corpus attribute: ${attribute}`,
      );
    }
    const body = sections[index + 1];
    const end = body.lastIndexOf("\n---\n");
    assert.notEqual(end, -1, `${name}: missing output separator`);
    const input = body.slice(0, end);
    const source = input.endsWith("\r") ? input.slice(0, -1) : input;
    cases.push({ name, source });
  }
  return cases;
}

const corpusDirectory = join(root, "test/corpus");
for (const file of readdirSync(corpusDirectory).sort()) {
  assert.ok(file.endsWith(".txt"), `unexpected corpus entry: ${file}`);
  const entries = parseCorpus(
    readFileSync(join(corpusDirectory, file), "utf8"),
  );
  for (const { name, source } of entries) {
    test(`toml: corpus source coverage, issue ownership and fresh determinism: ${file}: ${name}`, () => {
      const tree = parse(source);
      assert.equal(tree.hasError, false, tree.cst);
    });
  }
}

test("corpus inputs retain BOM, NUL, whitespace and line endings", () => {
  const text = [
    "==================\nEmpty\n==================\n\n---\n(toml)\n\n",
    "==================\nLayout\n:cst\n==================\n",
    "\uFEFF \t\v\f\r\n---\na=1\n\n\n---\nignored output\n\n",
    "==================\nNUL\n:cst\n==================\n",
    'a="\0"\n---\nignored output\n\n',
    "==================\nFinal CR\n:cst\n==================\n",
    "a=1\r\r\n---\nignored output\n",
  ].join("");
  assert.deepEqual(parseCorpus(text), [
    { name: "Empty", source: "" },
    { name: "Layout", source: "\uFEFF \t\v\f\r\n---\na=1\n\n" },
    { name: "NUL", source: 'a="\0"' },
    { name: "Final CR", source: "a=1\r" },
  ]);
});

test("corpus input reader rejects unsupported conditions and framing", () => {
  for (const text of [
    "not a corpus file",
    "==================\nUnclosed header\n",
    "==================\n\n==================\na=1\n---\n",
    "==================\nSkipped\n:skip\n==================\na=1\n---\n",
    "==================\nNo separator\n==================\na=1\n",
  ]) {
    assert.throws(() => parseCorpus(text), { code: "ERR_ASSERTION" }, text);
  }
});

test("CST decoding preserves fields, anonymous quotes, UTF-8 byte ranges, CRLF, and issues", () => {
  const source = '"é"=\r\n';
  const cst = [
    "0:0 - 1:0   toml",
    "0:0 - 0:5     expression",
    "0:0 - 0:5       keyval",
    "0:0 - 0:4         key: key",
    "0:0 - 0:4           simple_key",
    "0:0 - 0:4             quoted_key",
    "0:0 - 0:4               basic_string",
    '0:0 - 0:1                 "\\""',
    "0:1 - 0:3                 basic_char",
    "0:1 - 0:3                   basic_unescaped `é`",
    '0:3 - 0:4                 "\\""',
    '0:4 - 0:5         "="',
    "0:5 - 0:5         issue: syntax_issue",
    "0:5 - 0:5           invalid_syntax",
    "0:5 - 0:5             missing_value",
    "0:5 - 1:0     newline",
    "0:5 - 0:7       `\\r\\n`",
  ].join("\n");
  const result = parseCst(cst, source);
  assert.equal(result.hasError, false);
  assert.deepEqual(
    result.nodes.map(({ kind, named, field, parent, start, end }) => [
      kind,
      named,
      field,
      parent,
      start,
      end,
    ]),
    [
      ["toml", true, null, null, 0, 7],
      ["expression", true, null, 0, 0, 5],
      ["keyval", true, null, 1, 0, 5],
      ["key", true, "key", 2, 0, 4],
      ["simple_key", true, null, 3, 0, 4],
      ["quoted_key", true, null, 4, 0, 4],
      ["basic_string", true, null, 5, 0, 4],
      ['"', false, null, 6, 0, 1],
      ["basic_char", true, null, 6, 1, 3],
      ["basic_unescaped", true, null, 8, 1, 3],
      ['"', false, null, 6, 3, 4],
      ["=", false, null, 2, 4, 5],
      ["syntax_issue", true, "issue", 2, 5, 5],
      ["invalid_syntax", true, null, 12, 5, 5],
      ["missing_value", true, null, 13, 5, 5],
      ["newline", true, null, 0, 5, 7],
    ],
  );
  assert.deepEqual(result.issues, [
    ["keyval", "invalid_syntax", "missing_value", 5, 5],
  ]);
});

test("CST decoding detects the native error flag and rejects a truncated root", () => {
  assert.equal(parseCst("0:0 - 0:1   •toml", "a").hasError, true);
  assert.throws(
    () => parseCst("0:0 - 0:0   toml", "a"),
    /root must reach the edited source end/,
  );
});

test("a field name finds only the direct child of a node", () => {
  const parser = createParser();
  for (const { source, owner, start, issue } of [
    { source: "a=[1", owner: "val", start: 2, issue: null },
    { source: "a=[1", owner: "array", start: 2, issue: [4, 4] },
    { source: "a={b=1", owner: "val", start: 2, issue: null },
    { source: "a={b=1", owner: "inline_table", start: 2, issue: [6, 6] },
    { source: "a=[[\r]\u0001]", owner: "val", start: 3, issue: [6, 7] },
    { source: "a=[[\r]\u0001]", owner: "array", start: 3, issue: [4, 5] },
    { source: "#\u0001", owner: "expression", start: 0, issue: null },
    { source: "#\u0001", owner: "comment", start: 0, issue: [1, 2] },
  ]) {
    const node = parser
      .parse(source)
      .rootNode.descendantsOfType(owner)
      .find(({ startIndex }) => startIndex === start);
    assert.ok(node, JSON.stringify({ source, owner }));
    const found = node.childForFieldName("issue");
    assert.deepEqual(
      found && [found.startIndex, found.endIndex],
      issue,
      JSON.stringify({ source, owner }),
    );
  }
});
