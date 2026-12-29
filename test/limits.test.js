import assert from "node:assert/strict";
import { test } from "node:test";
import { assertIncrementalEqualsFresh, parse } from "./support/parser.js";

test("toml issues: long runs keep one leaf up to the issue boundary", () => {
  const digitCount = 4096;
  const characterCount = 1024;
  for (const { source, leaf, start, owner, reason, issueBytes } of [
    {
      source: `a=${"1".repeat(digitCount)}_`,
      leaf: "digit",
      start: 2,
      owner: "unsigned_dec_int",
      reason: "invalid_number",
      issueBytes: Buffer.byteLength("_"),
    },
    {
      source: `a="${"🌿".repeat(characterCount)}`,
      leaf: "basic_unescaped",
      start: 3,
      owner: "basic_string",
      reason: "missing_basic_string_close",
      issueBytes: 0,
    },
  ]) {
    const end = Buffer.byteLength(source);
    const result = parse(source);
    assert.equal(result.hasError, false, result.cst);
    assert.deepEqual(
      result.nodes
        .filter((node) => node.kind === leaf)
        .map((node) => [node.start, node.end]),
      [[start, end - issueBytes]],
    );
    assert.deepEqual(result.issues, [
      [owner, "incomplete_syntax", reason, end - issueBytes, end],
    ]);
  }
});

const invalidRunRepetitions = 8192;

for (const [name, source, reason, issueCount, digitCount] of [
  [
    "alternating digits and junk",
    `a=${"1x".repeat(invalidRunRepetitions)}`,
    "invalid_number",
    invalidRunRepetitions,
    invalidRunRepetitions,
  ],
  [
    "repeated exponent-like junk",
    `a=${"1x2e".repeat(invalidRunRepetitions)}`,
    "invalid_number",
    invalidRunRepetitions * 2,
    invalidRunRepetitions * 2,
  ],
  [
    "repeated fraction-like junk",
    `a=${"1x2.".repeat(invalidRunRepetitions)}`,
    "invalid_number",
    invalidRunRepetitions * 2,
    invalidRunRepetitions * 2,
  ],
  [
    "adjacent rejected dotted keys",
    `a=true${"x.".repeat(invalidRunRepetitions)}`,
    "invalid_character",
    1,
    0,
  ],
  [
    "spaced rejected dotted keys",
    `a=truex${" .x".repeat(invalidRunRepetitions)}`,
    "invalid_character",
    invalidRunRepetitions + 1,
    0,
  ],
  [
    "rejected dotted keys after numeric junk",
    `a=1?${"x.".repeat(invalidRunRepetitions)}`,
    "invalid_number",
    1,
    1,
  ],
  [
    "digits inside rejected dotted keys",
    `a=1?${"x1.".repeat(invalidRunRepetitions)}`,
    "invalid_number",
    invalidRunRepetitions + 1,
    invalidRunRepetitions + 1,
  ],
  [
    "NUL and assignment junk",
    `a=${"=\0".repeat(invalidRunRepetitions)}1`,
    "invalid_character",
    1,
    1,
  ],
  [
    "unmatched table delimiters",
    `[a${"{},".repeat(invalidRunRepetitions)}]`,
    "invalid_character",
    1,
    0,
  ],
]) {
  test(`toml issues: long runs of ${name} preserve digits and recovery boundaries`, () => {
    const result = parse(source);
    assert.equal(result.hasError, false, result.cst);
    assert.equal(result.issues.length, issueCount);
    assert.equal(
      result.nodes.filter((node) => node.kind === reason).length,
      issueCount,
    );
    assert.equal(
      result.nodes.filter((node) => node.kind === "digit").length,
      digitCount,
    );
  });
}

const closingDepth = 128;

test(`closing recovery across ${closingDepth} arrays without an outer inline table`, () => {
  const prefix = `a=${"[".repeat(closingDepth)}1`;
  const source = `${prefix}}${"]".repeat(closingDepth)}`;
  const closingByte = Buffer.byteLength(prefix);
  const result = parse(source);
  assert.equal(result.hasError, false, result.cst);
  assert.deepEqual(result.issues, [
    [
      "array_values",
      "invalid_syntax",
      "invalid_character",
      closingByte,
      closingByte + 1,
    ],
  ]);
  assert.equal(
    result.nodes.filter((node) => node.kind === "array").length,
    closingDepth,
  );
});

test(`closing recovery unwinds ${closingDepth} alternating containers at an outer closing`, () => {
  const prefix = `a=${"[{b=".repeat(closingDepth)}1`;
  const source = `${prefix}${"]".repeat(closingDepth)}`;
  const closingByte = Buffer.byteLength(prefix);
  const result = parse(source);
  assert.equal(result.hasError, false, result.cst);
  assert.equal(
    result.nodes.filter((node) => node.kind === "array").length,
    closingDepth,
  );
  assert.deepEqual(
    result.issues,
    Array.from({ length: closingDepth }, (_, index) => [
      "inline_table",
      "invalid_syntax",
      "missing_inline_table_close",
      closingByte + index,
      closingByte + index,
    ]),
  );
});

test("toml issues: deep nesting keeps every missing closing at EOF", () => {
  const nestingDepth = 256;
  const source = `a=${"[".repeat(nestingDepth)}0`;
  const end = Buffer.byteLength(source);
  const closings = "]".repeat(nestingDepth);
  const result = parse(source);
  assert.equal(result.hasError, false, result.cst);
  assert.deepEqual(
    result.issues,
    Array.from({ length: nestingDepth }, () => [
      "array",
      "incomplete_syntax",
      "missing_array_close",
      end,
      end,
    ]),
  );
  assert.equal(
    result.nodes.filter((node) => node.kind === "array").length,
    nestingDepth,
  );
  const closed = assertIncrementalEqualsFresh(
    source,
    [{ byte: end, deleteBytes: 0, insert: closings }],
    source + closings,
  );
  assert.deepEqual(closed.issues, []);
});
