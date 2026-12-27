[
  "#"
  (comment_text)
] @comment

(unquoted_key) @property

"=" @operator

"," @punctuation.delimiter

[
  "["
  "]"
  "{"
  "}"
] @punctuation.bracket

[
  "\"\"\""
  "'''"
] @punctuation.delimiter

[
  "true"
  "false"
] @boolean

[
  "0x"
  "0o"
  "0b"
] @number

[
  "inf"
  "nan"
] @number.float

[
  ":"
  "Z"
  "z"
] @string.special

(quoted_key
  (basic_string
    (basic_char
      (basic_unescaped) @property)))

(quoted_key
  (literal_string
    (literal_char) @property))

(dotted_key
  "." @punctuation.delimiter)

(basic_string
  "\"" @punctuation.delimiter)

(literal_string
  "'" @punctuation.delimiter)

(string
  (basic_string
    (basic_char
      (basic_unescaped) @string)))

(string
  (literal_string
    (literal_char) @string))

(mlb_content
  (basic_char
    (basic_unescaped) @string))

(mll_content
  (literal_char) @string)

((escaped) @string.escape
  (#any-of? @string.escape "\\\"" "\\\\" "\\b" "\\e" "\\f" "\\n" "\\r" "\\t"))

(escaped
  [
    "\\"
    "\\x"
    "\\u"
    "\\U"
    (hexdig)
  ] @string.escape)

(invalid_escape
  [
    "\\x"
    "\\u"
    "\\U"
    (hexdig)
  ] @string.escape)

(mlb_escaped_nl
  "\\" @punctuation.special)

(integer
  (dec_int
    [
      "-"
      "+"
    ] @number))

(integer
  (dec_int
    (unsigned_dec_int
      [
        (digit)
        "_"
      ] @number)))

(integer
  (dec_int
    (unsigned_dec_int
      (syntax_issue
        (invalid_syntax
          (invalid_number
            (digit) @number))))))

(hex_int
  [
    (hexdig)
    "_"
  ] @number)

(oct_int
  [
    (digit0_7)
    "_"
  ] @number)

(bin_int
  [
    (digit0_1)
    "_"
  ] @number)

(invalid_value
  (digit) @number)

(float_int_part
  (dec_int
    [
      "-"
      "+"
    ] @number.float))

(float_int_part
  (dec_int
    (unsigned_dec_int
      [
        (digit)
        "_"
      ] @number.float)))

(float_int_part
  (dec_int
    (unsigned_dec_int
      (syntax_issue
        (invalid_syntax
          (invalid_number
            (digit) @number.float))))))

(frac
  "." @number.float)

(zero_prefixable_int
  [
    (digit)
    "_"
  ] @number.float)

(exp
  [
    "e"
    "E"
  ] @number.float)

(float_exp_part
  [
    "-"
    "+"
  ] @number.float)

(special_float
  [
    "-"
    "+"
  ] @number.float)

(full_date
  "-" @string.special)

(time_delim
  [
    "T"
    "t"
    " "
  ] @string.special)

(time_secfrac
  [
    "."
    (digit)
  ] @string.special)

(time_numoffset
  [
    "+"
    "-"
  ] @string.special)

(date_fullyear
  (digit) @string.special)

(date_month
  (digit) @string.special)

(date_mday
  (digit) @string.special)

(time_hour
  (digit) @string.special)

(time_minute
  (digit) @string.special)

(time_second
  (digit) @string.special)

(invalid_date_time
  (digit) @string.special)
