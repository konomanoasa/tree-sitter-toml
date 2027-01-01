const digitLeaves = {
  dec: ($) => digit($),
  hex: ($) => alias($._hexdig, $.hexdig),
  oct: ($) => alias($._digit0_7, $.digit0_7),
  bin: ($) => alias($._digit0_1, $.digit0_1),
};
const bases = Object.keys(digitLeaves);
const dateElements = [
  "date_fullyear",
  "date_month",
  "date_mday",
  "time_hour",
  "time_minute",
  "time_second",
];

const issues = [
  ["unexpected_value", "invalid_syntax", "unexpected_value", followedBy("val")],
  [
    "unexpected_character",
    "invalid_syntax",
    "invalid_character",
    ($, character) =>
      prec.right(
        seq(
          $._unexpected_character_start,
          character,
          repeat(seq($._unexpected_character_continuation, character)),
        ),
      ),
  ],
  ["unexpected_header_key", "invalid_syntax", "unexpected_key", ($) => $.key],
  ["invalid_header_character", "invalid_syntax", "invalid_character"],
  ...bothOutcomes("array_table_close", "invalid_delimiter"),
  ["missing_dotted_key", "invalid_syntax", "missing_key"],
  [
    "unexpected_time_offset",
    "invalid_syntax",
    "unexpected_time_offset",
    followedBy("time_offset"),
  ],
  [
    "unexpected_time_fraction",
    "invalid_syntax",
    "unexpected_time_fraction",
    followedBy("time_secfrac"),
  ],
  ...bases.map((base) => [
    `invalid_${base}_digit`,
    "invalid_syntax",
    "invalid_number",
    base === "dec" ? invalidDecimalRun : invalidDigitRun,
  ]),
  [
    "leading_zero",
    "invalid_syntax",
    "invalid_number",
    ($) => alias($._leading_zeros, $.digit),
  ],
  ...dateElements
    .slice(1)
    .flatMap((name) => bothOutcomes(name, "invalid_date_time", digitRun)),
  ["incomplete_number", "incomplete_syntax", "invalid_number"],
  ...bothOutcomes("value", "invalid_value"),
  ["incomplete_numeric_value", "incomplete_syntax", "invalid_value", digitRun],
  ...bothOutcomes("special_float", "invalid_value"),
  ["invalid_key_character", "invalid_syntax", "invalid_key_character"],
  ["missing_pair_key", "invalid_syntax", "missing_key"],
  ...[
    "date_separator",
    "time_separator",
    "digits",
    "key",
    "assignment_operator",
    "value",
    "basic_string_close",
    "literal_string_close",
    "array_close",
    "inline_table_close",
    "std_table_close",
    "array_table_close",
  ].flatMap((part) => bothOutcomes(`missing_${part}`, `missing_${part}`)),
  ...["missing_ml_basic_string_close", "missing_ml_literal_string_close"].map(
    (name) => [name, "incomplete_syntax", name],
  ),
  ...[
    "missing_array_separator",
    "missing_inline_table_separator",
    "missing_newline",
  ].map((name) => [name, "invalid_syntax", name]),
  ...bothOutcomes("escape", "invalid_escape"),
  ...bothOutcomes("hex_escape", "invalid_escape", ($, marker) =>
    seq(marker, choice("\\x", "\\u", "\\U"), optional(escapeDigits($, "1,7"))),
  ),
  [
    "invalid_character",
    "invalid_syntax",
    "invalid_character",
    (_, marker) => prec.right(repeat1(marker)),
  ],
  ...bothOutcomes("line_ending", "invalid_line_ending"),
  ...bothOutcomes("trailing_line_ending", "invalid_line_ending"),
  ["unexpected_separator", "invalid_syntax", "unexpected_separator"],
  ...["invalid", "stray", "inner", "unexpected", "trailing", "dotted"].map(
    (role) => [`${role}_encoding`, "invalid_syntax", "invalid_encoding"],
  ),
  [
    "invalid_unicode_escape",
    "invalid_syntax",
    "invalid_escape",
    followedBy("escaped"),
  ],
];

const lexicalIssues = new Set([
  "unexpected_header_key",
  "invalid_header_character",
  "unexpected_separator",
]);

const issueRules = Object.fromEntries(
  issues.flatMap(([name, outcome, reason, source = (_, marker) => marker]) => [
    [`_${name}_source`, ($) => source($, $[`_${name}`])],
    [`_${name}_outcome`, ($) => alias($[`_${name}_source`], $[reason])],
    [`_${name}_issue`, ($) => alias($[`_${name}_outcome`], $[outcome])],
  ]),
);

const brokenDigitRules = Object.fromEntries(
  [1, 2, 3, 4, 5, 6, 7, 8].map((size) => [
    `_broken_digits_${size}`,
    ($) =>
      prec.right(
        seq(
          issue($, "invalid_encoding"),
          optional(
            hexDigits($, size, (left) => optional($[`_broken_digits_${left}`])),
          ),
        ),
      ),
  ]),
);

const digitRules = Object.fromEntries(
  bases.flatMap((base) => [
    [
      `_${base}_digits`,
      ($) =>
        seq(
          numberDigit($, base),
          repeat($[`_next_${base}_digits`]),
          optional($._number_end),
        ),
    ],
    [
      `_next_${base}_digits`,
      ($) => seq($[`_${base}_continuation`], numberPart($, base)),
    ],
  ]),
);

export default grammar({
  name: "toml",
  extras: () => [],
  externals: ($) => [
    $._mlb_quote,
    $._mll_quote,
    $._integer_start,
    $._radix_start,
    $._float_start,
    $._date_start,
    $._date_space,
    $._date_end,
    $._time_end,
    $._time_separator_start,
    $._time_fraction_start,
    $._date_digits_start,
    $._time_offset_start,
    $._exponent_start,
    $._float_fraction_start,
    $._exponent_digits_start,
    $._fraction_digits_start,
    $._signed_exponent_digits_start,
    ...bases.map((base) => $[`_${base}_continuation`]),
    $._invalid_dec_word,
    $._invalid_word_continuation,
    $._invalid_digit_continuation,
    $._number_end,
    $._unexpected_character_start,
    $._unexpected_character_continuation,
    $._dot_separator,
    $._dotted_space,
    $._key_space,
    $._expression_end,
    $.comment_text,
    $._non_ascii,
    $._comment_end,
    $._word_fragment,
    ...dateElements.map((name) => $[`_${name}_start`]),
    ...issues
      .filter(([name]) => !lexicalIssues.has(name))
      .map(([name]) => $[`_${name}`]),
    $._trailing_layout,
    $._error_sentinel,
    $._array_table_second_open,
    $._array_open,
    $._array_close,
    $._inline_table_open,
    $._inline_table_close,
  ],
  rules: {
    toml: ($) =>
      seq(
        repeat(lineBreak($)),
        optional(
          seq(
            $.expression,
            repeat(
              seq(
                choice(repeat1(lineBreak($)), issue($, "missing_newline")),
                $.expression,
              ),
            ),
            repeat(lineBreak($)),
          ),
        ),
      ),
    expression: ($) =>
      seq(
        choice(
          $._gap,
          seq(optional($._gap), $.comment),
          seq(
            optional($._gap),
            choice($.keyval, $.table, junk($)),
            repeat(seq(optional($._gap), junk($))),
            optional($._gap),
            optional($.comment),
          ),
        ),
        $._expression_end,
      ),
    _ws: () => token(prec(1, /[ \t]+/)),
    _gap: ($) => repeat1(choice($._ws, issue($, "stray_encoding"))),
    _key_gap: ($) =>
      seq(choice($._key_space, issue($, "stray_encoding")), optional($._gap)),
    newline: () => /\r?\n/,
    comment: ($) =>
      seq("#", repeat(choice($.comment_text, invalidText($))), $._comment_end),
    keyval: ($) =>
      seq(
        choice(
          seq(
            field("key", $.key),
            optional($._key_gap),
            choice("=", absent($, "assignment_operator")),
          ),
          seq(issue($, "missing_pair_key"), "="),
        ),
        optional($._gap),
        choice(field("value", $.val), absent($, "value")),
      ),
    key: ($) => choice($.simple_key, $.dotted_key),
    simple_key: ($) =>
      choice(
        $.quoted_key,
        prec.right(
          seq(
            bareKeyPart($, "invalid_encoding"),
            repeat(bareKeyPart($, "inner_encoding")),
          ),
        ),
      ),
    unquoted_key: () => /[A-Za-z0-9_-]+/,
    quoted_key: ($) => choice($.basic_string, $.literal_string),
    dotted_key: ($) =>
      seq(
        choice($.simple_key, issue($, "missing_dotted_key")),
        repeat1($._next_key),
      ),
    _next_key: ($) =>
      seq(
        repeat(choice($._dotted_space, issue($, "dotted_encoding"))),
        alias($._dot_separator, "."),
        optional($._gap),
        choice($.simple_key, absent($, "key")),
      ),
    _header_junk: ($) =>
      choice(
        seq(issue($, "unexpected_header_key"), optional($._key_gap)),
        seq(issue($, "invalid_header_character"), optional($._gap)),
      ),
    val: ($) =>
      choice(
        seq(
          repeat(invalidText($)),
          choice(
            $.string,
            $.boolean,
            $.array,
            $.inline_table,
            seq($._date_start, $.date_time),
            $.float,
            $.integer,
            word($, "value"),
            issue($, "incomplete_numeric_value"),
          ),
          repeat(invalidText($)),
        ),
        repeat1(invalidText($)),
      ),
    string: ($) =>
      choice(
        $.ml_basic_string,
        $.basic_string,
        $.ml_literal_string,
        $.literal_string,
      ),
    basic_string: ($) =>
      seq(
        '"',
        repeat(choice($.basic_char, stringIssue($))),
        choice('"', absent($, "basic_string_close")),
      ),
    basic_char: ($) => choice($.basic_unescaped, $.escaped),
    basic_unescaped: ($) => prec.right(repeat1($._basic_text)),
    _basic_text: ($) => choice($._non_ascii, /[\t\x20\x21\x23-\x5b\x5d-\x7e]+/),
    escaped: ($) =>
      choice(
        /\\["\\befnrt]/,
        hexEscape($, "x", 2),
        hexEscape($, "u", 4),
        hexEscape($, "U", 8),
        seq("\\", issue($, "invalid_encoding")),
      ),
    ml_basic_string: ($) =>
      multiline($, '"""', $.ml_basic_body, "ml_basic_string"),
    ml_basic_body: ($) =>
      interleave(basicContent($), basicText($), $._next_mlb_text),
    _next_mlb_text: ($) => seq(basicText($), repeat1(basicContent($))),
    _mlb_text_content: ($) => alias($._mlb_text_char, $.basic_char),
    _mlb_text_char: ($) => alias($._mlb_text, $.basic_unescaped),
    _mlb_text: ($) => multilineText($._basic_text, $._mlb_quote),
    mlb_content: ($) =>
      choice(alias($._mlb_escape, $.basic_char), $.newline, $.mlb_escaped_nl),
    _mlb_escape: ($) => $.escaped,
    mlb_escaped_nl: ($) => {
      const lines = seq(lineBreak($), repeat(choice($._ws, lineBreak($))));
      const failure = seq(issue($, "invalid_encoding"), optional($._ws));
      return prec.right(
        seq(
          "\\",
          choice(
            seq(optional($._ws), lines),
            seq($._ws, repeat1(failure), optional(lines)),
          ),
        ),
      );
    },
    literal_string: ($) =>
      seq(
        "'",
        repeat(choice($.literal_char, invalidText($))),
        choice("'", absent($, "literal_string_close")),
      ),
    literal_char: ($) => prec.right(repeat1($._literal_text)),
    _literal_text: ($) => choice($._non_ascii, /[\t\x20-\x26\x28-\x7e]+/),
    ml_literal_string: ($) =>
      multiline($, "'''", $.ml_literal_body, "ml_literal_string"),
    ml_literal_body: ($) =>
      interleave(literalContent($), literalText($), $._next_mll_text),
    _next_mll_text: ($) => seq(literalText($), repeat1(literalContent($))),
    _mll_text_content: ($) => alias($._mll_text, $.literal_char),
    _mll_text: ($) => multilineText($._literal_text, $._mll_quote),
    mll_content: ($) => $.newline,
    integer: ($) =>
      choice(
        seq($._integer_start, $.dec_int),
        seq($._radix_start, choice($.hex_int, $.oct_int, $.bin_int)),
      ),
    dec_int: ($) =>
      choice(
        $.unsigned_dec_int,
        seq(
          choice("+", "-"),
          choice(
            $.unsigned_dec_int,
            seq(
              repeat1(issue($, "invalid_dec_digit")),
              optional($.unsigned_dec_int),
            ),
            absent($, "digits"),
          ),
        ),
      ),
    unsigned_dec_int: ($) =>
      seq(
        optional(
          seq(
            issue($, "leading_zero"),
            repeat($._next_leading_zero),
            optional("_"),
          ),
        ),
        choice(
          digit($, /0/),
          seq(
            choice(
              seq(
                digit($, /0/),
                $._dec_continuation,
                choice(
                  issue($, "invalid_dec_digit"),
                  issue($, "inner_encoding"),
                ),
              ),
              digit($, /[1-9][0-9]*/),
              issue($, "inner_encoding"),
            ),
            repeat($._next_dec_digits),
          ),
        ),
        optional($._number_end),
      ),
    _next_leading_zero: ($) =>
      choice(
        seq(optional("_"), issue($, "leading_zero")),
        seq(numberIssue($, "dec"), $._dec_continuation),
      ),
    _leading_zeros: ($) =>
      seq(repeat1(seq($._leading_zero, /0/)), $._dec_continuation),
    hex_int: ($) =>
      seq("0x", choice(numberDigits($, "hex"), absent($, "digits"))),
    oct_int: ($) =>
      seq("0o", choice(numberDigits($, "oct"), absent($, "digits"))),
    bin_int: ($) =>
      seq("0b", choice(numberDigits($, "bin"), absent($, "digits"))),
    _digit: () => /[0-9]+/,
    _digit0_7: () => /[0-7]+/,
    _digit0_1: () => /[01]+/,
    _hexdig: () => /[0-9A-Fa-f]+/,
    float: ($) =>
      choice(
        seq(
          $._float_start,
          choice(
            $.special_float,
            seq($.float_int_part, $.exp),
            seq(
              choice($.float_int_part, absent($, "digits")),
              $.frac,
              optional($.exp),
            ),
          ),
        ),
        seq(issue($, "inner_encoding"), $.frac, optional($.exp)),
      ),
    float_int_part: ($) => $.dec_int,
    frac: ($) =>
      seq(
        $._float_fraction_start,
        ".",
        choice(
          seq($._fraction_digits_start, $.zero_prefixable_int),
          absent($, "digits"),
        ),
      ),
    zero_prefixable_int: ($) => numberDigits($, "dec"),
    exp: ($) =>
      seq(
        $._exponent_start,
        choice("e", "E"),
        choice($.float_exp_part, absent($, "digits")),
      ),
    float_exp_part: ($) =>
      choice(
        seq($._exponent_digits_start, $.zero_prefixable_int),
        seq(
          optional(issue($, "inner_encoding")),
          choice("+", "-"),
          choice(
            seq($._signed_exponent_digits_start, $.zero_prefixable_int),
            absent($, "digits"),
          ),
        ),
      ),
    special_float: ($) =>
      choice(
        "inf",
        "nan",
        seq(
          choice("-", "+"),
          optional(issue($, "inner_encoding")),
          choice("inf", "nan", word($, "special_float")),
        ),
      ),
    boolean: () => choice("true", "false"),
    date_time: ($) =>
      choice($.offset_date_time, $.local_date_time, $.local_date, $.local_time),
    _next_date_digits: ($) =>
      seq(
        issue($, "inner_encoding"),
        optional(seq($._date_digits_start, digit($))),
      ),
    date_fullyear: ($) =>
      seq($._date_fullyear_start, digit($), repeat($._next_date_digits)),
    date_month: ($) => dateElement($, "date_month"),
    date_mday: ($) => dateElement($, "date_mday"),
    time_delim: ($) => choice("T", "t", seq($._date_space, " ")),
    time_hour: ($) => dateElement($, "time_hour"),
    time_minute: ($) => dateElement($, "time_minute"),
    time_second: ($) => dateElement($, "time_second"),
    time_secfrac: ($) =>
      seq(
        $._time_fraction_start,
        ".",
        choice(
          seq($._date_digits_start, digit($), repeat($._next_date_digits)),
          repeat1($._next_date_digits),
          absent($, "digits"),
        ),
      ),
    time_numoffset: ($) =>
      seq(
        choice("+", "-"),
        choice($.time_hour, absent($, "digits")),
        choice(":", absent($, "time_separator")),
        choice($.time_minute, absent($, "digits")),
      ),
    time_offset: ($) =>
      seq($._time_offset_start, choice("Z", "z", $.time_numoffset)),
    _time_head: ($) =>
      choice(
        seq($.time_hour, choice(":", absent($, "time_separator"))),
        seq(absent($, "digits"), $._time_separator_start, ":"),
      ),
    partial_time: ($) =>
      seq(
        $._time_head,
        choice($.time_minute, absent($, "digits")),
        optional(
          choice(
            seq(
              $._time_separator_start,
              ":",
              choice($.time_second, absent($, "digits")),
              optional($.time_secfrac),
            ),
            issue($, "unexpected_time_fraction"),
          ),
        ),
      ),
    full_date: ($) =>
      seq(
        $.date_fullyear,
        "-",
        choice($.date_month, absent($, "digits")),
        choice("-", absent($, "date_separator")),
        choice($.date_mday, absent($, "digits")),
      ),
    full_time: ($) =>
      seq(choice($.partial_time, absent($, "digits")), $.time_offset),
    offset_date_time: ($) => seq($.full_date, $.time_delim, $.full_time),
    local_date_time: ($) =>
      seq(
        $.full_date,
        $.time_delim,
        choice(seq($.partial_time, optional($._time_end)), absent($, "digits")),
      ),
    local_date: ($) => seq($.full_date, optional($._date_end)),
    local_time: ($) =>
      seq(
        $.partial_time,
        optional(choice(issue($, "unexpected_time_offset"), $._time_end)),
      ),
    array: ($) =>
      seq(
        alias($._array_open, "["),
        optional($.array_values),
        trailingLayout($),
        choice(alias($._array_close, "]"), absent($, "array_close")),
      ),
    array_values: ($) => list($, $.val, $._next_value),
    _next_value: ($) => nextItem($, $.val, "array_separator"),
    _extra_separators: ($) => repeat1($._extra_separator),
    _extra_separator: ($) =>
      seq(
        layout($),
        choice(
          issue($, "unexpected_character"),
          issue($, "unexpected_separator"),
        ),
      ),
    _ws_comment_newline: ($) =>
      repeat1(
        choice(
          $._ws,
          issue($, "stray_encoding"),
          $.newline,
          lineIssue($),
          seq($.comment, optional($.newline)),
        ),
      ),
    table: ($) => choice($.std_table, $.array_table),
    std_table: ($) => header($, "[", "]", "std_table"),
    inline_table: ($) =>
      seq(
        alias($._inline_table_open, "{"),
        optional($.inline_table_keyvals),
        trailingLayout($),
        choice(
          alias($._inline_table_close, "}"),
          absent($, "inline_table_close"),
        ),
      ),
    inline_table_keyvals: ($) => list($, inlineTableItem($), $._next_keyval),
    _next_keyval: ($) =>
      nextItem(
        $,
        inlineTableItem($),
        "inline_table_separator",
        issue($, "unexpected_encoding"),
      ),
    array_table: ($) =>
      header(
        $,
        seq("[", alias($._array_table_second_open, "[")),
        seq("]", "]"),
        "array_table",
        anyOutcome($, "array_table_close"),
      ),
    _unexpected_separator: () => /,/,
    _invalid_header_character: () => /[,{}]+/,
    ...issueRules,
    ...digitRules,
    ...brokenDigitRules,
  },
});

function digit($, rule = $._digit) {
  return alias(rule, $.digit);
}

function hexEscape($, intro, size) {
  const broken = (left) => $[`_broken_digits_${left}`];
  return seq(`\\${intro}`, choice(hexDigits($, size, broken), broken(size)));
}

function hexDigits($, size, rest) {
  return choice(
    escapeDigits($, size),
    ...Array.from({ length: size - 1 }, (_, index) =>
      seq(escapeDigits($, index + 1), rest(size - index - 1)),
    ),
  );
}

function escapeDigits($, count) {
  return alias(token(prec(1, new RegExp(`[0-9a-fA-F]{${count}}`))), $.hexdig);
}

function followedBy(name) {
  return ($, marker) => seq(marker, $[name]);
}

function digitRun($, marker) {
  return seq(marker, digit($));
}

function word($, name) {
  const failure = issue($, "inner_encoding");
  return choice(
    anyOutcome($, name),
    seq(
      choice(issue($, `invalid_${name}`), $._word_fragment),
      repeat1(seq(failure, optional($._word_fragment))),
    ),
  );
}

function invalidDigitRun($, marker) {
  return seq(marker, repeat(seq($._invalid_digit_continuation, marker)));
}

function invalidDecimalRun($, marker) {
  const word = seq(
    $._invalid_dec_word,
    repeat(seq($._invalid_word_continuation, marker)),
  );
  return invalidDigitRun($, choice(marker, word));
}

function bothOutcomes(name, reason, source) {
  return [
    [`invalid_${name}`, "invalid_syntax", reason, source],
    [`incomplete_${name}`, "incomplete_syntax", reason, source],
  ];
}

function issue($, name) {
  return field("issue", alias($[`_${name}_issue`], $.syntax_issue));
}

function anyOutcome($, name) {
  return choice(issue($, `invalid_${name}`), issue($, `incomplete_${name}`));
}

function absent($, part) {
  return anyOutcome($, `missing_${part}`);
}

function invalidText($) {
  return choice(issue($, "invalid_character"), issue($, "invalid_encoding"));
}

function bareKeyPart($, failure) {
  return choice(
    $.unquoted_key,
    issue($, "invalid_key_character"),
    issue($, failure),
  );
}

function junk($) {
  return choice(
    issue($, "unexpected_character"),
    issue($, "unexpected_encoding"),
  );
}

function lineIssue($) {
  return anyOutcome($, "line_ending");
}

function lineBreak($) {
  return choice($.newline, lineIssue($));
}

function stringIssue($) {
  return choice(
    anyOutcome($, "escape"),
    anyOutcome($, "hex_escape"),
    invalidText($),
    issue($, "invalid_unicode_escape"),
  );
}

function dateElement($, name) {
  return choice(
    seq(
      choice(seq($[`_${name}_start`], digit($)), anyOutcome($, name)),
      repeat($._next_date_digits),
    ),
    repeat1($._next_date_digits),
  );
}

function numberIssue($, base) {
  return choice(
    issue($, `invalid_${base}_digit`),
    issue($, "incomplete_number"),
  );
}

function numberDigit($, base) {
  return choice(digitLeaves[base]($), issue($, "inner_encoding"));
}

function numberPart($, base) {
  return choice(seq(optional("_"), numberDigit($, base)), numberIssue($, base));
}

function numberDigits($, base) {
  const digits = $[`_${base}_digits`];
  return choice(
    digits,
    seq(repeat1(issue($, `invalid_${base}_digit`)), optional(digits)),
  );
}

function layout($) {
  return optional($._ws_comment_newline);
}

function trailingLayout($) {
  return optional(
    choice(
      seq($._trailing_layout, $._ws_comment_newline),
      seq(
        choice(
          issue($, "trailing_encoding"),
          anyOutcome($, "trailing_line_ending"),
        ),
        optional($._ws_comment_newline),
      ),
    ),
  );
}

function separator($) {
  return seq(",", optional($._extra_separators));
}

function inlineTableItem($) {
  return choice(
    $.keyval,
    issue($, "unexpected_value"),
    issue($, "unexpected_encoding"),
  );
}

function nextItem($, item, name, ...failures) {
  return seq(
    layout($),
    choice(
      issue($, "unexpected_character"),
      ...failures,
      seq(separator($), layout($), item),
      seq(issue($, `missing_${name}`), item),
    ),
  );
}

function list($, item, next) {
  return choice(
    seq(
      optional($._extra_separators),
      layout($),
      item,
      repeat(next),
      optional(seq(layout($), separator($))),
    ),
    $._extra_separators,
  );
}

function header($, open, close, name, ...partialClose) {
  return seq(
    open,
    optional($._gap),
    choice(seq(field("key", $.key), optional($._key_gap)), absent($, "key")),
    repeat($._header_junk),
    choice(close, absent($, `${name}_close`), ...partialClose),
  );
}

function multiline($, delimiter, body, name) {
  return prec(
    1,
    seq(
      delimiter,
      optional(lineBreak($)),
      optional(body),
      choice(delimiter, issue($, `missing_${name}_close`)),
    ),
  );
}

function multilineText(text, quote) {
  const quotes = seq(quote, optional(quote));
  return interleave(text, quotes, seq(quotes, repeat1(text)));
}

function basicContent($) {
  return choice($.mlb_content, stringIssue($), lineIssue($));
}

function basicText($) {
  return alias($._mlb_text_content, $.mlb_content);
}

function literalContent($) {
  return choice($.mll_content, invalidText($), lineIssue($));
}

function literalText($) {
  return alias($._mll_text_content, $.mll_content);
}

function interleave(content, separator, next) {
  return choice(
    seq(repeat1(content), repeat(next), optional(separator)),
    seq(repeat1(next), optional(separator)),
    separator,
  );
}
