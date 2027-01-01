import assert from "node:assert/strict";
import { test } from "node:test";
import { snapshot } from "./support/cst.js";
import {
  assertIncrementalEqualsFresh,
  createParser,
  parse,
} from "./support/parser.js";

const invalidBytes = Buffer.from([0xff, 0xfe, 0x80]);

test(`toml: UTF-16LE isolates lone surrogates and preserves normal pairs`, () => {
  for (const [prefix, suffix, owner] of [
    ['a="ok', 'end"', "basic_string"],
    ["a='ok", "end'", "literal_string"],
    ['a="""ok', 'end"""', "ml_basic_body"],
    ["a='''ok", "end'''", "ml_literal_body"],
    ['"ok', 'end"=1', "basic_string"],
    ["# ok", "end\r\na=1", "comment"],
    ["ke", "y=1", "simple_key"],
    ["a=", "1", "val"],
    ["a=1", "2", "unsigned_dec_int"],
    ["a=0xA", "B", "hex_int"],
    ["a=0o1", "2", "oct_int"],
    ["a=0b0", "1", "bin_int"],
    ["a=1e+", "2", "zero_prefixable_int"],
    ["a=true", "\nb=2", "expression"],
    ["a=tr", "ue", "val"],
    ["a=1979", "-05-27", "date_fullyear"],
    ["a=1", ".5", "unsigned_dec_int"],
    ["a ", "= 1", "keyval"],
    ["a=[1 ", ", 2]", "array_values"],
    ['a="\\', 'end"', "escaped"],
    ['a="\\u00', 'end"', "escaped"],
  ]) {
    for (const text of ["\ud800", "\udfff", "\udc00\ud800", "\ud800\ud800"]) {
      const source = Buffer.from(prefix + text + suffix, "utf16le");
      const tree = parse(source, [], { encoding: "utf16-le" });
      assert.equal(tree.hasError, false, tree.cst);
      assert.deepEqual(
        tree.issues,
        [
          [
            owner,
            "invalid_syntax",
            "invalid_encoding",
            prefix.length * 2,
            (prefix.length + text.length) * 2,
          ],
        ],
        tree.cst,
      );
    }
  }
  for (const [prefix, suffix, leaf] of [
    ['a="', '"', "basic_unescaped"],
    ["# ", "\r\n", "comment_text"],
  ]) {
    const source = Buffer.from(
      `${prefix}\ud800\ud800\udc00\udc00${suffix}`,
      "utf16le",
    );
    const tree = parse(source, [], { encoding: "utf16-le" });
    const start = prefix.length * 2;
    assert.equal(tree.hasError, false, tree.cst);
    assert.deepEqual(
      tree.issues.map((issue) => issue.slice(2)),
      [
        ["invalid_encoding", start, start + 2],
        ["invalid_encoding", start + 6, start + 8],
      ],
      tree.cst,
    );
    assert.ok(
      tree.nodes.some(
        (node) =>
          node.kind === leaf &&
          node.start === start + 2 &&
          node.end === start + 6,
      ),
      tree.cst,
    );
  }
});
test(`toml: UTF-16LE preserves the UTF-8 structure and scalar boundaries`, () => {
  const source = '["日本"]\r\na = "🌿\\xFF"\r\n# café\n';
  const utf8 = parse(source);
  const bytes = Buffer.from(source, "utf16le");
  const utf16 = parse(bytes, [], { encoding: "utf16-le" });
  assert.equal(utf16.hasError, false, utf16.cst);
  assert.deepEqual(utf16.issues, []);
  const utf8Bytes = Buffer.from(source);
  assert.deepEqual(
    utf16.nodes,
    utf8.nodes.map((node) => ({
      ...node,
      start: utf8Bytes.subarray(0, node.start).toString().length * 2,
      end: utf8Bytes.subarray(0, node.end).toString().length * 2,
    })),
  );
});

for (const [name, prefix, suffix, owner] of [
  ["bare key", "ke", "y=1", "simple_key"],
  ["comment", "# a", "b", "comment"],
  ["basic string", 'a="x', 'y"', "basic_string"],
  ["literal string", "a='x", "y'", "literal_string"],
  ["multiline basic string", 'a="""x', 'y"""', "ml_basic_body"],
  ["multiline literal string", "a='''x", "y'''", "ml_literal_body"],
  ["value", "a=", " ", "val"],
  ["document after a complete value", "a=true", "", "expression"],
  ["inline table after a complete value", "a={b=true", "}", "inline_table"],
  ["array after a complete value", "a=[true", "]", "val"],
  ["decimal digits", "a=12", "3", "unsigned_dec_int"],
  ["hexadecimal digits", "a=0xA", "B", "hex_int"],
  ["octal digits", "a=0o1", "2", "oct_int"],
  ["binary digits", "a=0b0", "1", "bin_int"],
  ["exponent", "a=1e", "2", "zero_prefixable_int"],
  ["exponent before its sign", "a=1e", "+2", "float_exp_part"],
  ["digits before a decimal point", "a=1", ".5", "unsigned_dec_int"],
  ["digits before an exponent", "a=1", "e5", "unsigned_dec_int"],
  ["a number after its sign", "a=+", "1", "unsigned_dec_int"],
  ["a number after a digit separator", "a=1_", "2", "unsigned_dec_int"],
  ["a year", "a=19", "79-05-27", "date_fullyear"],
  ["a year before its separator", "a=1979", "-05-27", "date_fullyear"],
  ["a month", "a=1979-", "05-27", "date_month"],
  ["a day before a time", "a=1979-05-27", " 07:32:00", "date_mday"],
  ["an hour after a delimiter", "a=1979-05-27T", "07:32:00", "time_hour"],
  ["a minute", "a=07:3", "2:00", "time_minute"],
  ["a fraction", "a=07:32:00.", "5", "time_secfrac"],
  ["an unfinished boolean", "a=tr", "ue", "val"],
  ["an unfinished special float", "a=+in", "f", "special_float"],
  ["a missing digit", "a=1.", "e5", "zero_prefixable_int"],
  ["a missing key", "", " = 1", "simple_key"],
  ["a missing key segment", "a.", " = 1", "simple_key"],
  ["a missing header key", "[", "]", "simple_key"],
  ["a missing array value", "a=[1, ", ", 2]", "val"],
  ["a missing inline table item", "a={", ", b=1}", "inline_table_keyvals"],
  ["front of a quoted key", "", '"a" = 1', "expression"],
  ["front of a quoted key segment", "a.", '"b" = 1', "dotted_key"],
  ["front of a quoted header key", "[", '"a"]', "std_table"],
  ["front of a quoted inline key", "a={", '"b"=1}', "inline_table_keyvals"],
  ["blanks before a key", "", " a = 1", "expression"],
  ["blanks before an assignment operator", "a ", "= 1", "keyval"],
  ["blanks after an assignment operator", "a =", " [1]", "keyval"],
  ["blanks around a dot", "a .", " b = 1", "dotted_key"],
  ["blanks before a dot", "a ", " . b = 1", "dotted_key"],
  ["blanks between a quoted key and a dot", '"a"', " .b = 1", "dotted_key"],
  ["blanks before a dot in a header", "[a ", " .b]", "dotted_key"],
  ["blanks in a header", "[a ", "]", "std_table"],
  ["blanks between array values", "a=[1 ", ", 2]", "array_values"],
  ["blanks after array values", "a=[1 ", "]", "array"],
  ["blanks after inline table items", "a={b=1 ", "}", "inline_table"],
]) {
  test(`toml issues: a decoding failure run in ${name} has its own range and reason`, () => {
    const source = Buffer.concat([
      Buffer.from(prefix),
      invalidBytes,
      Buffer.from(suffix),
    ]);
    const result = parse(source);
    assert.equal(result.hasError, false, result.cst);
    assert.deepEqual(
      result.issues,
      [
        [
          owner,
          "invalid_syntax",
          "invalid_encoding",
          Buffer.byteLength(prefix),
          Buffer.byteLength(prefix) + invalidBytes.length,
        ],
      ],
      result.cst,
    );
  });
}

test("toml issues: a decoding failure at any token boundary is the only issue", () => {
  for (const source of [
    "name = 123\n",
    "a = 2026-10-05T12:34:56+09:00\n",
    "a = [true, 0x1F, -1.2e+3]\n",
    "a = {b=2, c=3}\n",
    "[a.b]\n",
    "[[a.b]]\n",
    "# comment\n",
    String.raw`a="x\u1234y"`,
  ]) {
    const fixed = [...source.matchAll(/\[\[|\]\]|0x|\\u/g)].map(
      ({ index }) => index + 1,
    );
    for (let byte = 0; byte <= source.length; byte++) {
      if (fixed.includes(byte)) continue;
      const input = Buffer.concat([
        Buffer.from(source.slice(0, byte)),
        invalidBytes,
        Buffer.from(source.slice(byte)),
      ]);
      const result = parse(input);
      assert.deepEqual(
        result.issues.map(([, , ...issue]) => issue),
        [["invalid_encoding", byte, byte + invalidBytes.length]],
        `${JSON.stringify({ source, byte })}\n${result.cst}`,
      );
    }
  }
});

test("a UTF-16 buffer boundary inside a character preserves the original leaf boundaries", () => {
  const parser = createParser();
  for (const [source, expected] of [
    ['x = "a😀b"\n', "a😀b"],
    ["x = 'a😀b'\n", "a😀b"],
    ["k😀=1\n", "😀"],
    ["[t😀]\n", "😀"],
    ["x = tr😀\n", "tr😀"],
    ["x = 1x😀\n", "x😀"],
    ["x = 0x1g😀\n", "g😀"],
    ["x = 1e😀\n", "😀"],
    ["x = 1979-05-27😀\n", "😀"],
    ["x = 1 😀\n", "😀"],
    ["x = {y=1 😀}\n", "😀"],
    ["[t]😀\n", "😀"],
    ['x = "\\😀"\n', "\\😀"],
    ['x = """\\😀"""\n', "\\😀"],
    ['x = "\\u12😀"\n', "😀"],
    ["#a日本😀éz\n", "a日本😀éz"],
    ["x = [1 \ud800😀]\n", "\ud800"],
    ["x = [1, \ud800😀]\n", "\ud800"],
    ["x = {y=1\n\ud800😀}\n", "\ud800"],
  ]) {
    const index = source.search(/[\ud800-\udbff]/);
    const expectedTree = snapshot(parser.parse(source).rootNode);
    for (let bufferSize = 2; bufferSize <= source.length; bufferSize++) {
      const root = parser.parse(source, null, { bufferSize }).rootNode;
      const message = JSON.stringify({ source, bufferSize });
      assert.deepEqual(snapshot(root), expectedTree, message);
      assert.equal(root.hasError, false, message);
      const leaf = root.descendantForIndex(index, index + 1);
      assert.equal(leaf.text, expected, message);
    }
  }
});

for (const { name, source, edits, keys } of [
  {
    name: "deleting half of a character that ends a key lookahead",
    source: "a=1979-05-27Tk😀=1\n",
    edits: [{ index: 15, deleteCount: 1, insert: "" }],
    keys: ["a", "Tk\ud83d"],
  },
  {
    name: "a dot behind a reparsed key and a decoding failure",
    source: '""\ud800 =',
    edits: [
      { index: 5, deleteCount: 0, insert: "" },
      { index: 4, deleteCount: 1, insert: "." },
    ],
    keys: ['""\ud800 .'],
  },
]) {
  test(`UTF-16 edits preserve fresh parsing: ${name}`, () => {
    const parser = createParser();
    let text = source;
    let tree = parser.parse(text);
    for (const { index, deleteCount, insert } of edits) {
      const oldEndIndex = index + deleteCount;
      const newEndIndex = index + insert.length;
      tree.edit({
        startIndex: index,
        oldEndIndex,
        newEndIndex,
        startPosition: { row: 0, column: index },
        oldEndPosition: { row: 0, column: oldEndIndex },
        newEndPosition: { row: 0, column: newEndIndex },
      });
      text = text.slice(0, index) + insert + text.slice(oldEndIndex);
      tree = parser.parse(text, tree);
      assert.deepEqual(
        snapshot(tree.rootNode),
        snapshot(parser.parse(text).rootNode),
      );
    }
    assert.deepEqual(
      tree.rootNode.descendantsOfType("key").map((key) => key.text),
      keys,
    );
  });
}

test("included ranges have the structure of their joined text", () => {
  const parser = createParser();
  const gap = "=[";
  const outline = (node, place) => [
    node.type,
    place(node.startIndex),
    place(node.endIndex),
    node.children.map((child, index) => [
      node.fieldNameForChild(index),
      outline(child, place),
    ]),
  ];
  const point = (text, index) => {
    const lines = text.slice(0, index).split("\n");
    return { row: lines.length - 1, column: lines.at(-1).length };
  };
  for (const source of [
    'a=1 "x\ud800 y=2"\nb=2',
    'a={b=1 "\ud800" .c=2}\n',
    "[a.b]\na = 0x1F\nb = 1979-05-27 07:32:00\n",
    'a = ["""x\\\n y""", {b=2}] # c\n',
  ]) {
    const joined = outline(parser.parse(source).rootNode, (index) => index);
    for (let split = 1; split < source.length; split++) {
      const text = source.slice(0, split) + gap + source.slice(split);
      const next = split + gap.length;
      const includedRanges = [
        [0, split],
        [next, text.length],
      ].map(([startIndex, endIndex]) => ({
        startIndex,
        endIndex,
        startPosition: point(text, startIndex),
        endPosition: point(text, endIndex),
      }));
      const { rootNode } = parser.parse(text, null, { includedRanges });
      const place = (index) =>
        index <= split ? index : Math.max(split, index - gap.length);
      assert.deepEqual(
        outline(rootNode, place),
        joined,
        JSON.stringify({ source, split }),
      );
    }
  }
});

for (const [sequence, leaves] of [
  ["\\", [["\\", 0, 1]]],
  [
    "\\xA",
    [
      ["\\x", 0, 2],
      ["hexdig", 2, 3],
    ],
  ],
  [
    "\\u12",
    [
      ["\\u", 0, 2],
      ["hexdig", 2, 4],
    ],
  ],
  [
    "\\U0010",
    [
      ["\\U", 0, 2],
      ["hexdig", 2, 6],
    ],
  ],
]) {
  for (const quote of ['"', '"""']) {
    test(`toml: ${quote} retains escape prefix ${sequence} before a decoding failure`, () => {
      const prefix = `a=${quote}`;
      const invalidBytes = Buffer.from([0xff, 0xfe, 0x80]);
      const start = Buffer.byteLength(prefix);
      const byte = start + sequence.length;
      const source = Buffer.concat([
        Buffer.from(prefix + sequence),
        invalidBytes,
        Buffer.from(`y${quote}`),
      ]);
      const result = parse(source);
      assert.equal(result.hasError, false, result.cst);
      assert.deepEqual(result.issues, [
        [
          "escaped",
          "invalid_syntax",
          "invalid_encoding",
          byte,
          byte + invalidBytes.length,
        ],
      ]);
      assert.deepEqual(
        result.nodes
          .filter(
            (node) =>
              node.start >= start && node.end <= byte && node.start < node.end,
          )
          .map(({ kind, start: begin, end }) => [
            kind,
            begin - start,
            end - start,
          ]),
        leaves,
      );
      const edit = { byte, deleteBytes: invalidBytes.length, insert: "" };
      assertIncrementalEqualsFresh(
        source,
        [edit],
        `${prefix}${sequence}y${quote}`,
      );
    });
  }
}

for (const { name, source, edit, issues, leaves } of [
  {
    name: "digits after a decoding failure complete the escape",
    source: 'a="\\u12\xff345"',
    edit: { byte: 7, deleteBytes: 1, insert: "" },
    issues: [["escaped", "invalid_syntax", "invalid_encoding", 7, 8]],
    leaves: [
      ["\\u", 3, 5],
      ["hexdig", 5, 7],
      ["invalid_encoding", 7, 8],
      ["hexdig", 8, 10],
      ["basic_unescaped", 10, 11],
    ],
  },
  {
    name: "an escape keeps the digits around every decoding failure",
    source: 'a="\\U\xff0\xfe1y"',
    edit: { byte: 7, deleteBytes: 1, insert: "" },
    issues: [
      ["escaped", "invalid_syntax", "invalid_encoding", 5, 6],
      ["escaped", "invalid_syntax", "invalid_encoding", 7, 8],
    ],
    leaves: [
      ["\\U", 3, 5],
      ["invalid_encoding", 5, 6],
      ["hexdig", 6, 7],
      ["invalid_encoding", 7, 8],
      ["hexdig", 8, 9],
      ["basic_unescaped", 9, 10],
    ],
  },
  {
    name: "a decoding failure after the last digit is outside the escape",
    source: 'a="\\x4\xff1\xfe"',
    edit: { byte: 8, deleteBytes: 1, insert: "" },
    issues: [
      ["escaped", "invalid_syntax", "invalid_encoding", 6, 7],
      ["basic_string", "invalid_syntax", "invalid_encoding", 8, 9],
    ],
    leaves: [
      ["\\x", 3, 5],
      ["hexdig", 5, 6],
      ["invalid_encoding", 6, 7],
      ["hexdig", 7, 8],
      ["invalid_encoding", 8, 9],
    ],
  },
  {
    name: "a line-ending backslash keeps a decoding failure before its newline",
    source: 'a="""\\ \xff \n z"""',
    edit: { byte: 8, deleteBytes: 1, insert: "" },
    issues: [["mlb_escaped_nl", "invalid_syntax", "invalid_encoding", 7, 8]],
    leaves: [
      ["\\", 5, 6],
      ["invalid_encoding", 7, 8],
      ["newline", 9, 10],
      ["basic_unescaped", 11, 12],
    ],
  },
  {
    name: "a line-ending backslash owns blanks after a CR without LF",
    source: 'a="""\\ \r\t\n z"""',
    edit: { byte: 7, deleteBytes: 1, insert: "\n" },
    issues: [["mlb_escaped_nl", "invalid_syntax", "invalid_line_ending", 7, 8]],
    leaves: [
      ["\\", 5, 6],
      ["invalid_line_ending", 7, 8],
      ["newline", 9, 10],
      ["basic_unescaped", 11, 12],
    ],
  },
  {
    name: "a line-ending backslash ends at text after a decoding failure",
    source: 'a="""\\\t\xffz"""',
    edit: { byte: 7, deleteBytes: 1, insert: "\n" },
    issues: [["mlb_escaped_nl", "invalid_syntax", "invalid_encoding", 7, 8]],
    leaves: [
      ["\\", 5, 6],
      ["invalid_encoding", 7, 8],
      ["basic_unescaped", 8, 9],
    ],
  },
  {
    name: "digits before a decoding failure alone rule out a scalar value",
    source: 'a="\\ud8\xff00"',
    edit: { byte: 7, deleteBytes: 1, insert: "" },
    issues: [
      ["basic_string", "invalid_syntax", "invalid_escape", 3, 10],
      ["escaped", "invalid_syntax", "invalid_encoding", 7, 8],
    ],
    leaves: [
      ["\\u", 3, 5],
      ["hexdig", 5, 7],
      ["invalid_encoding", 7, 8],
      ["hexdig", 8, 10],
    ],
  },
  {
    name: "a decoding failure keeps a separator inside closed extra quotes",
    source: 'a={b=1 "x\xff,y" z}',
    edit: { byte: 12, deleteBytes: 1, insert: "" },
    issues: [
      ["inline_table_keyvals", "invalid_syntax", "invalid_character", 7, 9],
      ["inline_table_keyvals", "invalid_syntax", "invalid_encoding", 9, 10],
      ["inline_table_keyvals", "invalid_syntax", "invalid_character", 10, 13],
      ["inline_table_keyvals", "invalid_syntax", "invalid_character", 14, 15],
    ],
    leaves: [
      ["unquoted_key", 3, 4],
      ["=", 4, 5],
      ["digit", 5, 6],
      ["invalid_character", 7, 9],
      ["invalid_encoding", 9, 10],
      ["invalid_character", 10, 13],
      ["invalid_character", 14, 15],
      ["}", 15, 16],
    ],
  },
  {
    name: "a decoding failure keeps a comment marker inside closed extra quotes",
    source: "a=1 '\xff#' z",
    edit: { byte: 7, deleteBytes: 1, insert: "" },
    issues: [
      ["expression", "invalid_syntax", "invalid_character", 4, 5],
      ["expression", "invalid_syntax", "invalid_encoding", 5, 6],
      ["expression", "invalid_syntax", "invalid_character", 6, 8],
      ["expression", "invalid_syntax", "invalid_character", 9, 10],
    ],
    leaves: [
      ["invalid_character", 4, 5],
      ["invalid_encoding", 5, 6],
      ["invalid_character", 6, 8],
      ["invalid_character", 9, 10],
    ],
  },
  {
    name: "a quote on the line after an unclosed quote and a decoding failure opens a key",
    source: 'a={b=1 "\xff\n"c"=2}',
    edit: { byte: 8, deleteBytes: 1, insert: "" },
    issues: [
      ["inline_table_keyvals", "invalid_syntax", "invalid_character", 7, 8],
      ["inline_table_keyvals", "invalid_syntax", "invalid_encoding", 8, 9],
      [
        "inline_table_keyvals",
        "invalid_syntax",
        "missing_inline_table_separator",
        10,
        10,
      ],
    ],
    leaves: [
      ["unquoted_key", 3, 4],
      ["=", 4, 5],
      ["digit", 5, 6],
      ["invalid_character", 7, 8],
      ["invalid_encoding", 8, 9],
      ["newline", 9, 10],
      ["missing_inline_table_separator", 10, 10],
      ["basic_unescaped", 11, 12],
      ["=", 13, 14],
      ["digit", 14, 15],
      ["}", 15, 16],
    ],
  },
  {
    name: "a decoding failure takes the place of the value before an extra closing delimiter and a separator",
    source: "a=[1,\xff},2]",
    edit: { byte: 7, deleteBytes: 1, insert: "" },
    issues: [
      ["val", "invalid_syntax", "invalid_encoding", 5, 6],
      ["array_values", "invalid_syntax", "invalid_character", 6, 7],
    ],
    leaves: [
      ["digit", 3, 4],
      [",", 4, 5],
      ["invalid_encoding", 5, 6],
      ["invalid_character", 6, 7],
      [",", 7, 8],
      ["digit", 8, 9],
      ["]", 9, 10],
    ],
  },
  {
    name: "a decoding failure takes the place of the key/value before an extra closing delimiter on the next line",
    source: "a={\xff\n],b=1}",
    edit: { byte: 6, deleteBytes: 1, insert: "" },
    issues: [
      ["inline_table_keyvals", "invalid_syntax", "invalid_encoding", 3, 4],
      ["inline_table_keyvals", "invalid_syntax", "invalid_character", 5, 6],
    ],
    leaves: [
      ["invalid_encoding", 3, 4],
      ["newline", 4, 5],
      ["invalid_character", 5, 6],
      [",", 6, 7],
      ["unquoted_key", 7, 8],
      ["=", 8, 9],
      ["digit", 9, 10],
      ["}", 10, 11],
    ],
  },
  {
    name: "a decoding failure before an extra closing delimiter at EOF is no value",
    source: "a=[\xff}",
    edit: { byte: 5, deleteBytes: 0, insert: "," },
    issues: [
      ["array_values", "invalid_syntax", "invalid_encoding", 3, 4],
      ["array_values", "invalid_syntax", "invalid_character", 4, 5],
      ["array", "incomplete_syntax", "missing_array_close", 5, 5],
    ],
    leaves: [
      ["invalid_encoding", 3, 4],
      ["invalid_character", 4, 5],
      ["missing_array_close", 5, 5],
    ],
  },
  {
    name: "a value after a missing array separator owns the decoding failure before it",
    source: "a=[1 \xff2]",
    edit: { byte: 4, deleteBytes: 0, insert: "," },
    issues: [
      ["array_values", "invalid_syntax", "missing_array_separator", 5, 5],
      ["val", "invalid_syntax", "invalid_encoding", 5, 6],
    ],
    leaves: [
      ["digit", 3, 4],
      ["missing_array_separator", 5, 5],
      ["invalid_encoding", 5, 6],
      ["digit", 6, 7],
      ["]", 7, 8],
    ],
  },
  {
    name: "a decoding failure between adjacent values belongs to the second value",
    source: "a=[true\xfftrue]",
    edit: { byte: 7, deleteBytes: 0, insert: "," },
    issues: [
      ["array_values", "invalid_syntax", "missing_array_separator", 7, 7],
      ["val", "invalid_syntax", "invalid_encoding", 7, 8],
    ],
    leaves: [
      ["true", 3, 7],
      ["missing_array_separator", 7, 7],
      ["invalid_encoding", 7, 8],
      ["true", 8, 12],
      ["]", 12, 13],
    ],
  },
  {
    name: "a decoding failure after an extra equals sign stays before the same value",
    source: "a=[=\xff1]",
    edit: { byte: 3, deleteBytes: 1, insert: "" },
    issues: [
      ["val", "invalid_syntax", "invalid_character", 3, 4],
      ["val", "invalid_syntax", "invalid_encoding", 4, 5],
    ],
    leaves: [
      ["invalid_character", 3, 4],
      ["invalid_encoding", 4, 5],
      ["digit", 5, 6],
      ["]", 6, 7],
    ],
  },
  {
    name: "a value after a missing assignment operator owns the decoding failure before it",
    source: "abc \xff1",
    edit: { byte: 4, deleteBytes: 0, insert: "=" },
    issues: [
      ["keyval", "invalid_syntax", "missing_assignment_operator", 4, 4],
      ["val", "invalid_syntax", "invalid_encoding", 4, 5],
    ],
    leaves: [
      ["missing_assignment_operator", 4, 4],
      ["invalid_encoding", 4, 5],
      ["digit", 5, 6],
    ],
  },
  {
    name: "every zero before the last digit is a leading zero",
    source: "a = 00_07\n",
    edit: { byte: 8, deleteBytes: 1, insert: "" },
    issues: [
      ["unsigned_dec_int", "invalid_syntax", "invalid_number", 4, 6],
      ["unsigned_dec_int", "invalid_syntax", "invalid_number", 7, 8],
    ],
    leaves: [
      ["digit", 4, 6],
      ["_", 6, 7],
      ["digit", 7, 8],
      ["digit", 8, 9],
      ["newline", 9, 10],
    ],
  },
  {
    name: "a zero stays a leading zero when only a broken digit and separators precede the last digit",
    source: "a = 0_\xff_7\n",
    edit: { byte: 8, deleteBytes: 1, insert: "" },
    issues: [
      ["unsigned_dec_int", "invalid_syntax", "invalid_number", 4, 5],
      ["unsigned_dec_int", "invalid_syntax", "invalid_encoding", 6, 7],
    ],
    leaves: [
      ["digit", 4, 5],
      ["_", 5, 6],
      ["invalid_encoding", 6, 7],
      ["_", 7, 8],
      ["digit", 8, 9],
      ["newline", 9, 10],
    ],
  },
  {
    name: "an equals sign after a broken integer ends it before a decimal point",
    source: "a=[1-\xff=1.5]",
    edit: { byte: 8, deleteBytes: 1, insert: "" },
    issues: [
      ["unsigned_dec_int", "invalid_syntax", "invalid_number", 4, 5],
      ["unsigned_dec_int", "invalid_syntax", "invalid_encoding", 5, 6],
      ["val", "invalid_syntax", "invalid_character", 6, 7],
      ["array_values", "invalid_syntax", "missing_array_separator", 7, 7],
    ],
    leaves: [
      ["digit", 3, 4],
      ["invalid_number", 4, 5],
      ["invalid_encoding", 5, 6],
      ["invalid_character", 6, 7],
      ["missing_array_separator", 7, 7],
      ["digit", 7, 8],
      [".", 8, 9],
      ["digit", 9, 10],
      ["]", 10, 11],
    ],
  },
  {
    name: "a decoding failure after a base prefix keeps the number before an extra assignment operator",
    source: "a = 0x\xff1=2\n",
    edit: { byte: 7, deleteBytes: 1, insert: "" },
    issues: [
      ["hex_int", "invalid_syntax", "invalid_encoding", 6, 7],
      ["expression", "invalid_syntax", "invalid_character", 8, 10],
    ],
    leaves: [
      ["0x", 4, 6],
      ["invalid_encoding", 6, 7],
      ["hexdig", 7, 8],
      ["invalid_character", 8, 10],
      ["newline", 10, 11],
    ],
  },
  {
    name: "a decoding failure before a decimal point stands for the integer digits",
    source: "a=\xff.5",
    edit: { byte: 2, deleteBytes: 1, insert: "" },
    issues: [["float", "invalid_syntax", "invalid_encoding", 2, 3]],
    leaves: [
      [".", 3, 4],
      ["digit", 4, 5],
    ],
  },
  {
    name: "a digit separator may follow a decoding failure that stands for digits",
    source: "a=0x\xff_1",
    edit: { byte: 4, deleteBytes: 1, insert: "" },
    issues: [["hex_int", "invalid_syntax", "invalid_encoding", 4, 5]],
    leaves: [
      ["invalid_encoding", 4, 5],
      ["_", 5, 6],
      ["hexdig", 6, 7],
    ],
  },
  {
    name: "a zero after a decoding failure that stands for digits is no leading zero",
    source: "a=-\xff07",
    edit: { byte: 3, deleteBytes: 1, insert: "" },
    issues: [["unsigned_dec_int", "invalid_syntax", "invalid_encoding", 3, 4]],
    leaves: [
      ["invalid_encoding", 3, 4],
      ["digit", 4, 6],
    ],
  },
  {
    name: "a zero is no leading zero when a decoding failure follows it directly",
    source: "a=0\xff1",
    edit: { byte: 3, deleteBytes: 1, insert: "" },
    issues: [["unsigned_dec_int", "invalid_syntax", "invalid_encoding", 3, 4]],
    leaves: [
      ["invalid_encoding", 3, 4],
      ["digit", 4, 5],
    ],
  },
  {
    name: "a digit separator between a zero and a decoding failure is invalid",
    source: "a=0_\xff",
    edit: { byte: 5, deleteBytes: 0, insert: "7" },
    issues: [
      ["unsigned_dec_int", "invalid_syntax", "invalid_number", 3, 4],
      ["unsigned_dec_int", "invalid_syntax", "invalid_encoding", 4, 5],
    ],
    leaves: [
      ["invalid_number", 3, 4],
      ["invalid_encoding", 4, 5],
    ],
  },
  {
    name: "a key may follow a decoding failure that stands for fraction digits",
    source: "a=1.\xffk=2",
    edit: { byte: 4, deleteBytes: 1, insert: "" },
    issues: [
      ["zero_prefixable_int", "invalid_syntax", "invalid_encoding", 4, 5],
      ["toml", "invalid_syntax", "missing_newline", 5, 5],
    ],
    leaves: [
      [".", 3, 4],
      ["invalid_encoding", 4, 5],
      ["missing_newline", 5, 5],
      ["unquoted_key", 5, 6],
      ["=", 6, 7],
      ["digit", 7, 8],
    ],
  },
  {
    name: "an exponent letter after a decoding failure that stands for digits may start a key",
    source: "a=-\xffe=2",
    edit: { byte: 5, deleteBytes: 1, insert: "" },
    issues: [
      ["unsigned_dec_int", "invalid_syntax", "invalid_encoding", 3, 4],
      ["toml", "invalid_syntax", "missing_newline", 4, 4],
    ],
    leaves: [
      ["invalid_encoding", 3, 4],
      ["missing_newline", 4, 4],
      ["unquoted_key", 4, 5],
      ["=", 5, 6],
      ["digit", 6, 7],
    ],
  },
  {
    name: "an exponent may follow a decoding failure after invalid integer characters",
    source: "a=1-\xffe5",
    edit: { byte: 4, deleteBytes: 1, insert: "" },
    issues: [
      ["unsigned_dec_int", "invalid_syntax", "invalid_number", 3, 4],
      ["unsigned_dec_int", "invalid_syntax", "invalid_encoding", 4, 5],
    ],
    leaves: [
      ["invalid_number", 3, 4],
      ["invalid_encoding", 4, 5],
      ["e", 5, 6],
      ["digit", 6, 7],
    ],
  },
]) {
  test(`toml: ${name}`, () => {
    const bytes = Buffer.from(source, "latin1");
    const result = parse(bytes);
    assert.equal(result.hasError, false, result.cst);
    assert.deepEqual(result.issues, issues);
    const parents = new Set(result.nodes.map(({ parent }) => parent));
    assert.deepEqual(
      result.nodes
        .filter(
          ({ kind, start }, index) =>
            !parents.has(index) && start >= 3 && !kind.includes('"'),
        )
        .map(({ kind, start, end }) => [kind, start, end]),
      leaves,
    );
    const { byte, deleteBytes, insert } = edit;
    assertIncrementalEqualsFresh(
      bytes,
      [edit],
      Buffer.concat([
        bytes.subarray(0, byte),
        Buffer.from(insert),
        bytes.subarray(byte + deleteBytes),
      ]),
    );
  });
}

test("closing recovery keeps decoding failures separate from adjacent junk", () => {
  const result = parse(Buffer.from("a={b=1 x]\xff]}", "latin1"));
  assert.equal(result.hasError, false, result.cst);
  assert.deepEqual(result.issues, [
    ["inline_table_keyvals", "invalid_syntax", "invalid_character", 7, 9],
    ["inline_table_keyvals", "invalid_syntax", "invalid_encoding", 9, 10],
    ["inline_table_keyvals", "invalid_syntax", "invalid_character", 10, 11],
  ]);
});
