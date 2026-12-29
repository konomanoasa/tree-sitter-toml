import assert from "node:assert/strict";
import { mkdtempDisposableSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { after } from "node:test";
import Parser from "tree-sitter";
import language from "../../bindings/node/index.js";
import { buildParser, createTreeSitter } from "../../scripts/tree-sitter.js";
import { parseCst, parseTrees } from "./cst.js";

export function createParser() {
  const parser = new Parser();
  parser.setLanguage(language);
  return parser;
}

export function applyEdits(source, edits) {
  let bytes = Buffer.from(source);
  for (const edit of edits) {
    const { byte, deleteBytes, insert } = edit;
    const description = JSON.stringify(edit);
    assert.ok(
      Number.isSafeInteger(byte) && byte >= 0,
      `invalid byte offset: ${description}`,
    );
    assert.ok(
      Number.isSafeInteger(deleteBytes) && deleteBytes >= 0,
      `invalid deletion length: ${description}`,
    );
    assert.equal(typeof insert, "string", `invalid insertion: ${description}`);
    assert.ok(
      byte <= bytes.length && deleteBytes <= bytes.length - byte,
      `edit exceeds ${bytes.length} source bytes: ${description}`,
    );
    bytes = Buffer.concat([
      bytes.subarray(0, byte),
      Buffer.from(insert),
      bytes.subarray(byte + deleteBytes),
    ]);
  }
  return bytes;
}

function formatEdit({ byte, deleteBytes, insert }) {
  return `${byte} ${deleteBytes} ${insert}`;
}

let runner;
let library;
after(() => runner?.close());

const commandTimeoutMs = 30_000;

function runParserCommand(args) {
  const result = runner.run(args, {
    timeout: commandTimeoutMs,
  });
  assert.ifError(result.error);
  assert.equal(result.signal, null);
  assert.ok(
    result.status === 0 || result.status === 1,
    (result.stdout ?? "") + result.stderr,
  );
  return result;
}

const bom = Buffer.from("\uFEFF");

function editedWork(log) {
  const [, edited] = log.split(/^parse_after_edit$/m);
  assert.notEqual(
    edited,
    undefined,
    "the debug log must mark the edited parse",
  );
  return {
    lexes: edited.match(/^lex_(external|internal) /gm)?.length ?? 0,
    characters: edited.match(/^ {2}(consume|skip) character:/gm)?.length ?? 0,
  };
}

function parseInput(
  source,
  edits = [],
  { work = false, encoding = "utf8" } = {},
) {
  runner ??= createTreeSitter();
  library ??= buildParser(runner);
  const bytes = applyEdits(source, edits);
  using directory = mkdtempDisposableSync(join(runner.directory, "input-"));
  const path = join(directory.path, "input.toml");
  writeFileSync(path, source);
  const args = [
    "parse",
    "--encoding",
    encoding,
    ...(work ? ["--debug", "normal"] : []),
    "--cst",
    "--time",
    "--lib-path",
    library,
    "--lang-name",
    "toml",
    path,
  ];
  for (const edit of edits) args.push("--edits", formatEdit(edit));
  const repeated = edits.length === 0;
  if (repeated) args.push(path);
  const result = runParserCommand(args);
  const parsed = parseTrees(result.stdout, path);
  assert.equal(parsed.length, repeated ? 2 : 1, result.stdout + result.stderr);
  if (repeated) {
    assert.equal(parsed[1], parsed[0], "a repeated fresh parse must match");
  }
  return {
    ...parseCst(parsed[0], bytes, encoding),
    ...(work && { work: editedWork(result.stderr) }),
  };
}

export function* parseHistory(source, edits, options = {}) {
  let initial = Buffer.from(source);
  let current = initial;
  let history = [];
  let tree = parseInput(initial, [], { encoding: options.encoding });
  yield { tree, source: current };
  for (const edit of edits) {
    const hadBom = current.subarray(0, bom.length).equals(bom);
    current = applyEdits(current, [edit]);
    const movedBom = !hadBom && current.subarray(0, bom.length).equals(bom);
    if (tree.hasError || movedBom) {
      initial = current;
      history = [];
      tree = parseInput(current, [], { encoding: options.encoding });
    } else {
      history.push(edit);
      tree = parseInput(initial, history, options);
    }
    yield { tree, source: current };
  }
}

export function parse(source, edits = [], options = {}) {
  let result;
  for (const { tree } of parseHistory(source, edits, options)) result = tree;
  return result;
}

export function assertFresh(tree, source) {
  const fresh = parse(source);
  assert.equal(tree.hasError, false, tree.cst);
  assert.equal(fresh.hasError, false, fresh.cst);
  assert.deepEqual(tree.nodes, fresh.nodes);
}

export function assertIncrementalEqualsFresh(initial, edits, source) {
  try {
    const incremental = parse(initial, edits);
    assertFresh(incremental, source);
    return incremental;
  } catch (error) {
    if (error instanceof Error)
      error.message += `\n${JSON.stringify({ initial, edits, source })}`;
    throw error;
  }
}
