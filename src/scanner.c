#include "tokens.h"
#include "tree_sitter/alloc.h"
#include "tree_sitter/parser.h"

enum RejectedKey {
  NO_REJECTED_KEY,
  REJECTED_KEY,
  REJECTED_DOT,
  REJECTED_KEY_CONTINUATION,
  REJECTED_BASIC_TEXT,
  REJECTED_LITERAL_TEXT
};

struct Scanner {
  enum RejectedKey rejected_key;
  bool unclosed_quote;
  uint32_t arrays;
  uint32_t inline_tables;
};

enum Base { DEC, HEX, OCT, BIN, NO_BASE };

static const struct DateElement {
  enum Token start;
  enum Token invalid;
  unsigned minimum;
  unsigned maximum;
} date_elements[] = {
  {DATE_MONTH_START, INVALID_DATE_MONTH, 1, 12},
  {DATE_MDAY_START, INVALID_DATE_MDAY, 1, 31},
  {TIME_HOUR_START, INVALID_TIME_HOUR, 0, 23},
  {TIME_MINUTE_START, INVALID_TIME_MINUTE, 0, 59},
  {TIME_SECOND_START, INVALID_TIME_SECOND, 0, 60},
};

static bool is_space(int32_t c) {
  return c == ' ' || c == '\t';
}

static bool is_newline(int32_t c) {
  return c == '\r' || c == '\n';
}

static bool high_surrogate(int32_t c) {
  return c >= 0xd800 && c <= 0xdbff;
}

static bool is_invalid_encoding(int32_t c) {
  return c == -1 || (c >= 0xd800 && c <= 0xdfff);
}

static bool at_eof(TSLexer *lexer) {
  return !lexer->lookahead && lexer->eof(lexer);
}

static int32_t advance(TSLexer *lexer) {
  lexer->advance(lexer, false);
  return lexer->lookahead;
}

static int32_t split_character(TSLexer *lexer, int32_t high) {
  const int32_t low = advance(lexer);
  if (low < 0xdc00 || low > 0xdfff) return high;
  return 0x10000 + ((high - 0xd800) << 10) + (low - 0xdc00);
}

static bool pass_failures(TSLexer *lexer, int32_t *c, bool take) {
  bool passed = false;
  while (is_invalid_encoding(*c)) {
    if (high_surrogate(*c)) {
      *c = split_character(lexer, *c);
      if (!high_surrogate(*c)) break;
    } else {
      lexer->advance(lexer, false);
    }
    if (take) lexer->mark_end(lexer);
    passed = true;
    *c = lexer->lookahead;
  }
  return passed;
}

static bool is_control(int32_t c) {
  return (c >= 0 && c < 0x20 && !is_space(c) && !is_newline(c)) || c == 0x7f;
}

static bool is_alpha(int32_t c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static bool is_digit(int32_t c) {
  return c >= '0' && c <= '9';
}

static bool is_hex_digit(int32_t c) {
  return is_digit(c) || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f');
}

static bool is_base_digit(int32_t c, enum Base base) {
  if (base == HEX) return is_hex_digit(c);
  return c >= '0' && c <= (base == OCT ? '7' : base == BIN ? '1' : '9');
}

static enum Base prefix_base(int32_t c) {
  return c == 'x' ? HEX : c == 'o' ? OCT : c == 'b' ? BIN : NO_BASE;
}

static bool is_key_char(int32_t c) {
  return is_alpha(c) || is_digit(c) || c == '_' || c == '-';
}

static bool is_exponent(int32_t c) {
  return c == 'e' || c == 'E';
}

static bool is_scalar_boundary(int32_t c) {
  return is_space(c) ||
    is_newline(c) ||
    c == '#' ||
    c == ',' ||
    c == '[' ||
    c == ']' ||
    c == '{' ||
    c == '}' ||
    c == '"' ||
    c == '\'';
}

static bool is_invalid_key_char(int32_t c) {
  return !is_invalid_encoding(c) &&
    !is_key_char(c) &&
    !is_scalar_boundary(c) &&
    c != '.' &&
    c != '=';
}

static enum Token base_token(enum Token decimal, enum Base base) {
  return (enum Token)(decimal + base);
}

static enum Base active_base(const bool *valid) {
  for (enum Base base = DEC; base < NO_BASE; base++)
    if (
      valid[base_token(DEC_CONTINUATION, base)] ||
      valid[base_token(INVALID_DEC_DIGIT, base)]
    )
      return base;
  return NO_BASE;
}

static bool
valid_base_token(const bool *valid, enum Token decimal, enum Base base) {
  return base != NO_BASE && valid[base_token(decimal, base)];
}

static bool emit(TSLexer *lexer, const bool *valid, enum Token token) {
  if (!valid[token]) return false;
  lexer->result_symbol = token;
  return true;
}

static bool emit_issue(
  TSLexer *lexer,
  const bool *valid,
  enum Token invalid,
  bool incomplete
) {
  return emit(lexer, valid, (enum Token)(invalid + (incomplete ? 1 : 0)));
}

static bool
emit_missing(TSLexer *lexer, const bool *valid, enum Token invalid) {
  return emit_issue(lexer, valid, invalid, at_eof(lexer));
}

static bool take(TSLexer *lexer, const bool *valid, enum Token token) {
  if (!emit(lexer, valid, token)) return false;
  lexer->advance(lexer, false);
  lexer->mark_end(lexer);
  return true;
}

static int32_t advance_spaces(TSLexer *lexer) {
  while (is_space(lexer->lookahead)) lexer->advance(lexer, false);
  return lexer->lookahead;
}

enum Step { STEP_REJECT, STEP_ACCEPT, STEP_NEXT };

static enum Step decide(bool accepted) {
  return accepted ? STEP_ACCEPT : STEP_REJECT;
}

static bool keyval_may_follow(const bool *valid) {
  return (valid[EXPRESSION_END] && !valid[MISSING_PAIR_KEY]) ||
    valid[MISSING_INLINE_TABLE_SEPARATOR];
}

enum QuotedText { UNCLOSED_TEXT, UNCLOSED_ESCAPES, BROKEN_TEXT, WHOLE_TEXT };

static enum QuotedText
pass_quoted_text(TSLexer *lexer, int32_t c, int32_t quote, bool unclosed) {
  bool escaped = false, broken = false;
  while (c != quote) {
    if (quote == '"' && c == '\\') {
      c = advance(lexer);
      escaped = c == '"' || escaped;
      if (escaped && unclosed) return UNCLOSED_ESCAPES;
    }
    if (at_eof(lexer) || is_newline(c))
      return escaped ? UNCLOSED_ESCAPES : UNCLOSED_TEXT;
    if (pass_failures(lexer, &c, false)) broken = true;
    else c = advance(lexer);
  }
  lexer->advance(lexer, false);
  return broken ? BROKEN_TEXT : WHOLE_TEXT;
}

static bool pass_gap(TSLexer *lexer, int32_t *c) {
  bool spaced = false;
  for (;;) {
    if (is_space(*c)) {
      *c = advance(lexer);
      spaced = true;
    } else if (!pass_failures(lexer, c, false)) {
      return spaced;
    }
  }
}

static bool keyval_ahead(TSLexer *lexer, int32_t c, bool bare) {
  bool key = bare;
  for (;; bare = false) {
    if (!bare) pass_gap(lexer, &c);
    if (!bare && (c == '"' || c == '\'')) {
      if (pass_quoted_text(lexer, advance(lexer), c, false) < BROKEN_TEXT)
        return false;
      c = lexer->lookahead;
      key = true;
    } else {
      for (;;) {
        if (is_key_char(c)) {
          c = advance(lexer);
          key = true;
        } else if (!pass_failures(lexer, &c, false)) {
          break;
        }
      }
    }
    pass_gap(lexer, &c);
    if (c == '=') return key;
    if (c != '.') return false;
    c = advance(lexer);
  }
}

static bool in_container(const struct Scanner *scanner) {
  return scanner->arrays || scanner->inline_tables;
}

static bool line_ends(TSLexer *lexer) {
  const int32_t c = lexer->lookahead;
  return at_eof(lexer) || is_newline(c) || c == '#';
}

static bool item_ends(TSLexer *lexer) {
  const int32_t c = lexer->lookahead;
  return line_ends(lexer) || c == ',' || c == ']' || c == '}';
}

static bool is_close(int32_t c) {
  return c == ']' || c == '}';
}

static bool closes_container(const struct Scanner *scanner, int32_t close) {
  return close == ']' ? scanner->arrays : scanner->inline_tables;
}

static bool junk_ends(const struct Scanner *scanner, TSLexer *lexer) {
  const int32_t c = lexer->lookahead;
  if (is_close(c)) return closes_container(scanner, c);
  return line_ends(lexer) ||
    c == '[' ||
    (in_container(scanner) && (c == '{' || c == ','));
}

static bool in_rejected_text(const struct Scanner *scanner) {
  return scanner->rejected_key == REJECTED_BASIC_TEXT ||
    scanner->rejected_key == REJECTED_LITERAL_TEXT;
}

static enum RejectedKey rejected_part(int32_t c) {
  return is_key_char(c) ? REJECTED_KEY_CONTINUATION
    : c == '.'          ? REJECTED_KEY
                        : NO_REJECTED_KEY;
}

static bool adjacent_keyval(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  int32_t c,
  bool bare
) {
  if (!keyval_may_follow(valid) || scanner->rejected_key != NO_REJECTED_KEY)
    return false;
  if (keyval_ahead(lexer, c, bare)) return true;
  scanner->rejected_key = REJECTED_KEY_CONTINUATION;
  return false;
}

static bool
end_before_keyval(struct Scanner *scanner, TSLexer *lexer, const bool *valid) {
  if (scanner->unclosed_quote) {
    lexer->advance(lexer, false);
    scanner->unclosed_quote =
      advance_spaces(lexer) == '\\' && advance(lexer) == '"';
  }
  return emit(lexer, valid, EXPRESSION_END) ||
    emit(lexer, valid, MISSING_INLINE_TABLE_SEPARATOR);
}

static void
update_rejected_key(struct Scanner *scanner, enum RejectedKey next) {
  if (scanner->rejected_key != NO_REJECTED_KEY) scanner->rejected_key = next;
}

static void
continue_rejected_key(struct Scanner *scanner, int32_t c, bool spaced) {
  if (is_invalid_encoding(c)) return;
  switch (scanner->rejected_key) {
    case NO_REJECTED_KEY:
    case REJECTED_BASIC_TEXT:
    case REJECTED_LITERAL_TEXT:
      return;
    case REJECTED_KEY:
      if (is_key_char(c)) scanner->rejected_key = REJECTED_KEY_CONTINUATION;
      else if (c != '.' && c != '"' && c != '\'')
        scanner->rejected_key = NO_REJECTED_KEY;
      return;
    case REJECTED_DOT:
      if (c != '.') scanner->rejected_key = NO_REJECTED_KEY;
      return;
    case REJECTED_KEY_CONTINUATION:
      if (c != '.' && (spaced || !is_key_char(c)))
        scanner->rejected_key = NO_REJECTED_KEY;
      return;
  }
}

static void end_junk(struct Scanner *scanner, TSLexer *lexer, int32_t c) {
  const enum RejectedKey rejected = scanner->rejected_key;
  if (rejected == NO_REJECTED_KEY && !scanner->unclosed_quote) return;
  const bool spaced = pass_gap(lexer, &c);
  if (junk_ends(scanner, lexer)) scanner->unclosed_quote = false;
  continue_rejected_key(scanner, c, spaced);
  update_rejected_key(scanner, rejected);
}

static void
take_rejected_quote(struct Scanner *scanner, TSLexer *lexer, int32_t quote) {
  lexer->advance(lexer, false);
  lexer->mark_end(lexer);
  int32_t c = advance_spaces(lexer);
  const bool broken = pass_failures(lexer, &c, false);
  pass_gap(lexer, &c);
  const bool ends = junk_ends(scanner, lexer);
  const enum QuotedText text =
    pass_quoted_text(lexer, c, quote, scanner->unclosed_quote);
  if (text == WHOLE_TEXT && !broken) {
    lexer->mark_end(lexer);
    scanner->rejected_key = REJECTED_DOT;
    end_junk(scanner, lexer, lexer->lookahead);
  } else if (text >= BROKEN_TEXT) {
    scanner->rejected_key =
      quote == '"' ? REJECTED_BASIC_TEXT : REJECTED_LITERAL_TEXT;
  } else {
    scanner->rejected_key = NO_REJECTED_KEY;
    if (quote == '"') scanner->unclosed_quote = text == UNCLOSED_ESCAPES;
    if (ends) scanner->unclosed_quote = false;
  }
}

static void
end_digits(struct Scanner *scanner, TSLexer *lexer, enum Base base) {
  if (scanner->rejected_key == NO_REJECTED_KEY) return;
  while (is_base_digit(lexer->lookahead, base)) lexer->advance(lexer, false);
  continue_rejected_key(scanner, lexer->lookahead, false);
}

static bool emit_element_start(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  enum Token token
) {
  if (!emit(lexer, valid, token)) return false;
  scanner->rejected_key = NO_REJECTED_KEY;
  return true;
}

static bool
take_invalid_characters(TSLexer *lexer, const bool *valid, enum Token token) {
  const bool key = token == INVALID_KEY_CHARACTER;
  int32_t c;
  do {
    c = advance(lexer);
    lexer->mark_end(lexer);
    if (high_surrogate(c)) c = split_character(lexer, c);
  } while (!at_eof(lexer) && (key ? is_invalid_key_char(c) : is_control(c)));
  return emit(lexer, valid, token);
}

static int32_t advance_layout(TSLexer *lexer) {
  bool comment = false;
  for (;; lexer->advance(lexer, false)) {
    const int32_t c = lexer->lookahead;
    if (is_newline(c)) comment = false;
    else if (c == '#') comment = true;
    else if (at_eof(lexer) || (!comment && !is_space(c))) return c;
  }
}

static bool
container_ends(const struct Scanner *scanner, TSLexer *lexer, int32_t c) {
  pass_failures(lexer, &c, false);
  while (is_space(c) || is_newline(c) || c == '#') {
    c = advance_layout(lexer);
    pass_failures(lexer, &c, false);
  }
  return is_close(c) ? closes_container(scanner, c) : at_eof(lexer);
}

static bool
separator_follows(const struct Scanner *scanner, TSLexer *lexer, int32_t *c) {
  int32_t next = *c = advance_layout(lexer);
  while (is_close(next) && !closes_container(scanner, next)) {
    lexer->advance(lexer, false);
    next = advance_layout(lexer);
  }
  return next == ',';
}

static enum Step scan_trailing_layout(
  const struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  int32_t c
) {
  if (!valid[TRAILING_LAYOUT]) return STEP_NEXT;
  if (c == '\r') {
    c = advance(lexer);
    if (c != '\n') {
      lexer->mark_end(lexer);
      const bool incomplete = at_eof(lexer);
      return decide(emit_issue(
        lexer,
        valid,
        container_ends(scanner, lexer, c) ? INVALID_TRAILING_LINE_ENDING
                                          : INVALID_LINE_ENDING,
        incomplete
      ));
    }
  } else if (!is_space(c) && c != '\n' && c != '#') {
    return STEP_NEXT;
  }
  return decide(
    container_ends(scanner, lexer, c) && emit(lexer, valid, TRAILING_LAYOUT)
  );
}

static bool belong_to_value(
  const struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  int32_t *c
) {
  if (!is_space(*c) && !item_ends(lexer)) return true;
  if (!valid[INVALID_MISSING_VALUE])
    return separator_follows(scanner, lexer, c);
  *c = advance_spaces(lexer);
  return item_ends(lexer);
}

static bool belong_to_key(TSLexer *lexer, const bool *valid, int32_t *c) {
  if (!at_eof(lexer) && (is_key_char(*c) || is_invalid_key_char(*c)))
    return true;
  *c = advance_spaces(lexer);
  if (valid[INVALID_MISSING_KEY])
    return item_ends(lexer) || *c == '=' || *c == '.' || *c == '[' || *c == '{';
  return (*c == '=' && valid[MISSING_PAIR_KEY]) ||
    (*c == '.' && !valid[KEY_SPACE]);
}

static enum Token failure_token(
  const struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  int32_t *c
) {
  if (in_rejected_text(scanner)) return UNEXPECTED_ENCODING;
  if (valid[INNER_ENCODING] && (!valid[INTEGER_START] || *c == '.'))
    return INNER_ENCODING;
  if (!valid[INVALID_ENCODING]) return STRAY_ENCODING;
  if (valid[INTEGER_START])
    return belong_to_value(scanner, lexer, valid, c) ? INVALID_ENCODING
                                                     : STRAY_ENCODING;
  if (!valid[INVALID_KEY_CHARACTER])
    return valid[UNEXPECTED_ENCODING] ? STRAY_ENCODING : INVALID_ENCODING;
  if (belong_to_key(lexer, valid, c)) return INVALID_ENCODING;
  return valid[UNEXPECTED_ENCODING] && separator_follows(scanner, lexer, c)
    ? UNEXPECTED_ENCODING
    : STRAY_ENCODING;
}

static bool dot_follows(TSLexer *lexer, const bool *valid, int32_t c) {
  if (!valid[KEY_SPACE]) return valid[DOTTED_SPACE];
  pass_gap(lexer, &c);
  return c == '.';
}

static enum Token layout_token(
  const struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  int32_t c
) {
  if (dot_follows(lexer, valid, c)) return DOTTED_ENCODING;
  return valid[TRAILING_ENCODING] && container_ends(scanner, lexer, c)
    ? TRAILING_ENCODING
    : STRAY_ENCODING;
}

static bool value_follows(TSLexer *lexer, const bool *valid, int32_t c) {
  if (is_space(c) || item_ends(lexer)) return false;
  if (valid[INVALID_MISSING_ASSIGNMENT_OPERATOR]) return c != '=' && c != '.';
  return !valid[INVALID_CHARACTER] || (c != '=' && !is_control(c));
}

static enum Step scan_failure(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  int32_t *c
) {
  const bool unseparated = !valid[INNER_ENCODING] &&
    (valid[MISSING_ARRAY_SEPARATOR] ||
      valid[INVALID_MISSING_ASSIGNMENT_OPERATOR]);
  if (!pass_failures(lexer, c, !unseparated)) return STEP_NEXT;
  if (unseparated) {
    if (value_follows(lexer, valid, *c))
      return decide(
        emit(lexer, valid, MISSING_ARRAY_SEPARATOR) ||
        emit_missing(lexer, valid, INVALID_MISSING_ASSIGNMENT_OPERATOR)
      );
    lexer->mark_end(lexer);
  }
  enum Token token = failure_token(scanner, lexer, valid, c);
  if (token == INNER_ENCODING) continue_rejected_key(scanner, *c, false);
  if (token == STRAY_ENCODING) token = layout_token(scanner, lexer, valid, *c);
  return decide(emit(lexer, valid, token));
}

static bool scan_key_space(TSLexer *lexer, const bool *valid) {
  const int32_t c = advance_spaces(lexer);
  lexer->mark_end(lexer);
  const bool dotted = dot_follows(lexer, valid, c);
  return emit(lexer, valid, dotted ? DOTTED_SPACE : KEY_SPACE);
}

static enum Step
scan_invalid_text(TSLexer *lexer, const bool *valid, int32_t *c) {
  if (pass_failures(lexer, c, true))
    return decide(emit(lexer, valid, INVALID_ENCODING));
  if (at_eof(lexer) || !is_control(*c)) return STEP_NEXT;
  return decide(take_invalid_characters(lexer, valid, INVALID_CHARACTER));
}

static bool scan_non_ascii(TSLexer *lexer, const bool *valid) {
  int32_t c;
  do {
    c = advance(lexer);
    lexer->mark_end(lexer);
  } while (c > 0x7f && !pass_failures(lexer, &c, false));
  return emit(lexer, valid, NON_ASCII);
}

static bool scan_comment_body(TSLexer *lexer, const bool *valid, int32_t c) {
  const enum Step result = scan_invalid_text(lexer, valid, &c);
  if (result != STEP_NEXT) return result == STEP_ACCEPT;
  if (at_eof(lexer) || is_newline(c)) return emit(lexer, valid, COMMENT_END);
  do {
    c = advance(lexer);
    lexer->mark_end(lexer);
  } while (
    !is_newline(c) && !is_control(c) && !pass_failures(lexer, &c, false)
  );
  return emit(lexer, valid, COMMENT_TEXT);
}

static bool scan_partial_pair(
  TSLexer *lexer,
  const bool *valid,
  int32_t second,
  enum Token invalid
) {
  if (advance(lexer) == second) return false;
  lexer->mark_end(lexer);
  return emit_missing(lexer, valid, invalid);
}

static bool
scan_hex_escape(TSLexer *lexer, const bool *valid, unsigned remaining) {
  uint32_t value = 0;
  int32_t c = advance(lexer);
  for (; remaining && is_hex_digit(c); remaining--) {
    value = value * 16 + (uint32_t)(c <= '9' ? c - '0' : (c | 32) - 'a' + 10);
    c = advance(lexer);
  }
  const uint64_t lowest = (uint64_t)value << (remaining * 4);
  const bool scalar =
    lowest < 0xd800 || (lowest > 0xdfff && lowest <= 0x10ffff);
  const bool incomplete = scalar && at_eof(lexer);
  if (high_surrogate(c)) c = split_character(lexer, c);
  if (!remaining || is_invalid_encoding(c))
    return !scalar && emit(lexer, valid, INVALID_UNICODE_ESCAPE);
  return emit_issue(lexer, valid, INVALID_HEX_ESCAPE, incomplete);
}

static bool scan_escape(TSLexer *lexer, const bool *valid) {
  int32_t c = advance(lexer);
  if (high_surrogate(c)) c = split_character(lexer, c);
  if (
    is_invalid_encoding(c) ||
    c == '"' ||
    c == '\\' ||
    c == 'b' ||
    c == 'e' ||
    c == 'f' ||
    c == 'n' ||
    c == 'r' ||
    c == 't'
  )
    return false;
  if (c == 'x' || c == 'u' || c == 'U')
    return scan_hex_escape(lexer, valid, c == 'x' ? 2 : c == 'u' ? 4 : 8);
  bool appendable = at_eof(lexer);
  if (is_space(c) || is_newline(c)) {
    lexer->mark_end(lexer);
    if (valid[MISSING_ML_BASIC_STRING_CLOSE]) {
      int32_t next = advance_spaces(lexer);
      if (high_surrogate(next)) next = split_character(lexer, next);
      if (is_newline(next) || is_invalid_encoding(next)) return false;
      if (at_eof(lexer)) {
        lexer->mark_end(lexer);
        appendable = true;
      }
    }
  } else {
    if (!at_eof(lexer)) lexer->advance(lexer, false);
    lexer->mark_end(lexer);
  }
  return emit_issue(lexer, valid, INVALID_ESCAPE, appendable);
}

static bool scan_quote(TSLexer *lexer, const bool *valid, int32_t quote) {
  lexer->advance(lexer, false);
  lexer->mark_end(lexer);
  unsigned count = 1;
  for (; lexer->lookahead == quote && count < 4; count++)
    lexer->advance(lexer, false);
  return count != 3 && emit(lexer, valid, quote == '"' ? MLB_QUOTE : MLL_QUOTE);
}

static bool in_string_body(const bool *valid) {
  return valid[NON_ASCII] ||
    valid[INVALID_ESCAPE] ||
    valid[MLL_QUOTE] ||
    valid[MISSING_ML_BASIC_STRING_CLOSE] ||
    valid[MISSING_ML_LITERAL_STRING_CLOSE];
}

static bool scan_string_body(TSLexer *lexer, const bool *valid, int32_t c) {
  const enum Step result = scan_invalid_text(lexer, valid, &c);
  if (result != STEP_NEXT) return result == STEP_ACCEPT;
  if (c > 0x7f) return scan_non_ascii(lexer, valid);
  if (c == '\\' && valid[INVALID_ESCAPE]) return scan_escape(lexer, valid);
  if ((c == '"' && valid[MLB_QUOTE]) || (c == '\'' && valid[MLL_QUOTE]))
    return scan_quote(lexer, valid, c);
  if (c == '\r' && valid[INVALID_LINE_ENDING])
    return scan_partial_pair(lexer, valid, '\n', INVALID_LINE_ENDING);
  if (
    (at_eof(lexer) || is_newline(c)) &&
    (emit_missing(lexer, valid, INVALID_MISSING_BASIC_STRING_CLOSE) ||
      emit_missing(lexer, valid, INVALID_MISSING_LITERAL_STRING_CLOSE))
  )
    return true;
  return at_eof(lexer) &&
    (emit(lexer, valid, MISSING_ML_BASIC_STRING_CLOSE) ||
      emit(lexer, valid, MISSING_ML_LITERAL_STRING_CLOSE));
}

static unsigned pass_digits(TSLexer *lexer, int32_t *c) {
  unsigned count = 0;
  for (;;) {
    if (is_digit(*c)) {
      *c = advance(lexer);
      count++;
    } else if (!pass_failures(lexer, c, false)) {
      return count;
    }
  }
}

static bool pass_month_and_day(TSLexer *lexer, int32_t *c) {
  for (unsigned element = 0; element < 2; element++) {
    if (*c != '-') return false;
    *c = advance(lexer);
    if (pass_digits(lexer, c) != 2) return false;
  }
  return true;
}

static enum Token decimal_start(
  struct Scanner *scanner,
  TSLexer *lexer,
  bool keyval,
  bool digit,
  int32_t c
) {
  bool complete = digit;
  bool hyphen = false, key = false, separator = false;
  while (!at_eof(lexer) && !is_scalar_boundary(c) && !is_alpha(c) && c != '.') {
    if (pass_failures(lexer, &c, false)) {
      digit = complete = true;
      hyphen = false;
      continue;
    }
    if (c == '=' && (key || complete)) break;
    if (is_digit(c) ? separator : !is_key_char(c)) key = false;
    complete = is_digit(c);
    digit = digit || complete;
    hyphen = c == '-' || (hyphen && !complete);
    if (c == '_' && digit && !keyval)
      scanner->rejected_key = REJECTED_KEY_CONTINUATION;
    const bool key_start = keyval && !key && digit && (c == '-' || c == '_');
    key = key || key_start;
    separator = key_start && c == '_';
    c = advance(lexer);
  }
  const bool exponent = is_exponent(c) && digit && !hyphen;
  if (c != '.' && !exponent) return INTEGER_START;
  const bool follows =
    (key || (keyval && exponent)) && keyval_ahead(lexer, c, true);
  return follows ? INTEGER_START : FLOAT_START;
}

static enum Token
number_start(struct Scanner *scanner, TSLexer *lexer, bool keyval) {
  const int32_t first = lexer->lookahead;
  if (first == '.') return FLOAT_START;
  int32_t c = advance(lexer);
  bool digit = is_digit(first);
  if (digit) {
    const enum Base base = first == '0' ? prefix_base(c) : NO_BASE;
    if (base != NO_BASE) {
      c = advance(lexer);
      pass_failures(lexer, &c, false);
      const bool integer =
        !is_base_digit(c, base) && keyval && keyval_ahead(lexer, c, true);
      return integer ? INTEGER_START : RADIX_START;
    }
    unsigned count = 1;
    for (; is_digit(c); c = advance(lexer)) count++;
    const bool broken = pass_failures(lexer, &c, false);
    count += pass_digits(lexer, &c);
    if (c == ':') return DATE_START;
    if (c == '-' && count == 4) {
      const bool integer = !pass_month_and_day(lexer, &c) &&
        keyval &&
        keyval_ahead(lexer, c, true);
      return integer ? INTEGER_START : DATE_START;
    }
    if (first == '0' && count >= 2 && count <= 4 && !broken && at_eof(lexer))
      return INCOMPLETE_NUMERIC_VALUE;
  } else {
    digit = pass_failures(lexer, &c, false);
    if (c == 'i' || c == 'n' || (is_exponent(c) && !digit)) return FLOAT_START;
  }
  return decimal_start(scanner, lexer, keyval, digit, c);
}

static bool scan_word(TSLexer *lexer, const bool *valid, int32_t c) {
  const bool first_part = valid[INVALID_VALUE] || valid[INVALID_SPECIAL_FLOAT];
  const bool floating = c == 'i' || c == 'n';
  const char *const word = c == 't' ? "true"
    : c == 'f'                      ? "false"
    : c == 'i'                      ? "inf"
                                    : "nan";
  unsigned position = 0;
  bool prefix = first_part, broken = false;
  while (!broken && !at_eof(lexer) && !is_scalar_boundary(c)) {
    prefix = prefix && c == word[position];
    position++;
    c = advance(lexer);
    if (prefix && !word[position])
      return floating && emit(lexer, valid, FLOAT_START);
    if (is_invalid_encoding(c)) {
      lexer->mark_end(lexer);
      broken = pass_failures(lexer, &c, false);
    }
  }
  if (!broken) lexer->mark_end(lexer);
  if (!first_part || (prefix && broken))
    return emit(lexer, valid, WORD_FRAGMENT);
  return emit_issue(
    lexer,
    valid,
    valid[INVALID_SPECIAL_FLOAT] ? INVALID_SPECIAL_FLOAT : INVALID_VALUE,
    prefix && at_eof(lexer)
  );
}

static bool special_float_follows(const bool *valid, int32_t c) {
  return valid[INVALID_SPECIAL_FLOAT] && (c == 'i' || c == 'n');
}

static enum Step scan_value_start(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  int32_t c
) {
  const bool value = valid[INTEGER_START];
  if (value && (c == '"' || c == '\'')) return STEP_REJECT;
  const bool scalar = value && !at_eof(lexer) && !is_scalar_boundary(c);
  if (!scalar && !special_float_follows(valid, c)) return STEP_NEXT;
  if (is_digit(c) || c == '+' || c == '-' || c == '.') {
    const bool keyval =
      valid[INVALID_MISSING_VALUE] || keyval_may_follow(valid);
    return decide(emit(lexer, valid, number_start(scanner, lexer, keyval)));
  }
  return decide(scan_word(lexer, valid, c));
}

static enum Step
scan_digits_marker(TSLexer *lexer, const bool *valid, int32_t c) {
  if (at_eof(lexer) || is_scalar_boundary(c)) return STEP_NEXT;
  if (
    (!is_exponent(c) && emit(lexer, valid, FRACTION_DIGITS_START)) ||
    emit(lexer, valid, SIGNED_EXPONENT_DIGITS_START)
  )
    return STEP_ACCEPT;
  if (!valid[EXPONENT_DIGITS_START]) return STEP_NEXT;
  const bool broken = pass_failures(lexer, &c, false);
  if (c != '+' && c != '-')
    return decide(emit(lexer, valid, EXPONENT_DIGITS_START));
  lexer->mark_end(lexer);
  return decide(broken && emit(lexer, valid, INNER_ENCODING));
}

static bool take_invalid_digits(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  enum Base base,
  int32_t c
) {
  const bool separator = c == '_' && valid[INCOMPLETE_NUMBER];
  int32_t previous = c;
  c = advance(lexer);
  if (separator && (is_base_digit(c, base) || pass_failures(lexer, &c, false)))
    return false;
  lexer->mark_end(lexer);
  const bool incomplete = separator && at_eof(lexer);
  bool word = !valid[INVALID_DEC_WORD];
  while (!at_eof(lexer)) {
    word = word || (is_key_char(previous) && previous != '_');
    update_rejected_key(scanner, rejected_part(previous));
    if (
      pass_failures(lexer, &c, false) ||
      is_scalar_boundary(c) ||
      is_base_digit(c, base) ||
      c == '.' ||
      (is_key_char(c) && (!is_key_char(previous) || (is_exponent(c) && !word)))
    )
      break;
    previous = c;
    c = advance(lexer);
    if (previous == '_' && is_base_digit(c, base)) break;
    if (previous != '_' || !is_invalid_encoding(c)) lexer->mark_end(lexer);
  }
  continue_rejected_key(scanner, c, false);
  if (incomplete) return emit(lexer, valid, INCOMPLETE_NUMBER);
  return (word && emit(lexer, valid, INVALID_DEC_WORD)) ||
    emit(lexer, valid, base_token(INVALID_DEC_DIGIT, base));
}

static bool continue_number(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  enum Base base,
  int32_t c
) {
  const enum Token continuation = base_token(DEC_CONTINUATION, base);
  int32_t next = c;
  bool broken = false;
  if (c == '_') {
    next = advance(lexer);
    broken = pass_failures(lexer, &next, false);
    if (next == '_' && valid[LEADING_ZERO] && valid[continuation])
      scanner->rejected_key = REJECTED_KEY_CONTINUATION;
  }
  if (is_base_digit(next, base) && (c != '_' || valid[continuation])) {
    end_digits(scanner, lexer, base);
    return emit(lexer, valid, continuation);
  }
  if (valid[NUMBER_END]) {
    if (
      is_key_char(c) && adjacent_keyval(scanner, lexer, valid, next, c == '_')
    )
      return emit(lexer, valid, NUMBER_END);
    if (
      is_exponent(c) &&
      !valid[INVALID_WORD_CONTINUATION] &&
      emit_element_start(scanner, lexer, valid, EXPONENT_START)
    )
      return true;
  }
  if (
    c == '.' && emit_element_start(scanner, lexer, valid, FLOAT_FRACTION_START)
  )
    return true;
  if ((broken || is_invalid_encoding(c)) && emit(lexer, valid, continuation))
    return true;
  return (c != '.' && emit(lexer, valid, INVALID_WORD_CONTINUATION)) ||
    emit(lexer, valid, INVALID_DIGIT_CONTINUATION) ||
    emit(lexer, valid, continuation);
}

static bool
scan_leading_zero(struct Scanner *scanner, TSLexer *lexer, const bool *valid) {
  if (valid[MISSING_ARRAY_SEPARATOR] || valid[FLOAT_FRACTION_START])
    scanner->rejected_key = REJECTED_KEY_CONTINUATION;
  int32_t c = advance(lexer);
  unsigned separators = 0;
  for (; c == '_'; separators++) {
    c = advance(lexer);
    pass_failures(lexer, &c, false);
  }
  const bool leading = is_digit(c) &&
    (separators < 2 ||
      scanner->rejected_key != NO_REJECTED_KEY ||
      !keyval_ahead(lexer, c, true));
  if (!leading) scanner->rejected_key = NO_REJECTED_KEY;
  return emit(lexer, valid, leading ? LEADING_ZERO : DEC_CONTINUATION);
}

static bool in_value_text(const bool *valid) {
  return valid[INVALID_CHARACTER] &&
    (valid[INTEGER_START] || !valid[UNEXPECTED_ENCODING]);
}

static enum Step scan_value_continuation(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  enum Base base,
  int32_t c
) {
  const bool end = at_eof(lexer) || is_scalar_boundary(c);
  const bool digits = valid_base_token(valid, INVALID_DEC_DIGIT, base);
  if (
    (end || ((c == '.' || is_exponent(c)) && (base == DEC || !digits))) &&
    emit_missing(lexer, valid, INVALID_MISSING_DIGITS)
  ) {
    if (is_exponent(c)) scanner->rejected_key = REJECTED_KEY_CONTINUATION;
    return STEP_ACCEPT;
  }
  if (
    c == '=' &&
    (emit(lexer, valid, NUMBER_END) ||
      (in_value_text(valid) && take(lexer, valid, INVALID_CHARACTER)))
  )
    return STEP_ACCEPT;
  if (c == '0' && valid[LEADING_ZERO])
    return decide(scan_leading_zero(scanner, lexer, valid));
  if (
    end ||
    special_float_follows(valid, c) ||
    (!valid[INVALID_DIGIT_CONTINUATION] &&
      !valid_base_token(valid, DEC_CONTINUATION, base))
  )
    return STEP_NEXT;
  if (high_surrogate(c)) c = split_character(lexer, c);
  return decide(continue_number(scanner, lexer, valid, base, c));
}

static enum Step scan_number_element(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  enum Base base,
  int32_t c
) {
  if (is_exponent(c) && valid[EXPONENT_START]) {
    if (adjacent_keyval(scanner, lexer, valid, c, false))
      return decide(end_before_keyval(scanner, lexer, valid));
    return decide(emit_element_start(scanner, lexer, valid, EXPONENT_START));
  }
  if (
    c == '.' && emit_element_start(scanner, lexer, valid, FLOAT_FRACTION_START)
  )
    return STEP_ACCEPT;
  if (
    valid_base_token(valid, INVALID_DEC_DIGIT, base) &&
    !at_eof(lexer) &&
    !is_scalar_boundary(c)
  )
    return decide(
      !is_base_digit(c, base) &&
      take_invalid_digits(scanner, lexer, valid, base, c)
    );
  return STEP_NEXT;
}

static const struct DateElement *date_element(const bool *valid) {
  for (
    unsigned i = 0; i < sizeof(date_elements) / sizeof(date_elements[0]); i++
  )
    if (valid[date_elements[i].start]) return &date_elements[i];
  return NULL;
}

static bool scan_date_element(
  TSLexer *lexer,
  const bool *valid,
  const struct DateElement *element
) {
  unsigned count = 0, value = 0;
  int32_t c = lexer->lookahead;
  for (; is_digit(c); c = advance(lexer)) {
    value = value * 10 + (unsigned)(c - '0');
    count++;
  }
  const bool broken = pass_failures(lexer, &c, false);
  if (valid[DATE_FULLYEAR_START]) {
    pass_digits(lexer, &c);
    if (c != ':') return emit(lexer, valid, DATE_FULLYEAR_START);
  }
  const bool appendable = count == 1 && value * 10 <= element->maximum;
  if (
    (count == 2 && value >= element->minimum && value <= element->maximum) ||
    (appendable && broken)
  )
    return emit(lexer, valid, element->start);
  return emit_issue(
    lexer,
    valid,
    element->invalid,
    appendable && at_eof(lexer)
  );
}

static bool scan_date_end(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  int32_t c
) {
  if (c == 'T' || c == 't')
    return adjacent_keyval(scanner, lexer, valid, c, false) &&
      emit(lexer, valid, DATE_END);
  if (c == ' ') {
    c = advance(lexer);
    const unsigned count = pass_digits(lexer, &c);
    if ((count == 2 && c == ':') || (count > 0 && count <= 2 && at_eof(lexer)))
      return emit(lexer, valid, DATE_SPACE);
  }
  return emit(lexer, valid, DATE_END);
}

static bool scan_time_suffix(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  int32_t c
) {
  if (
    valid[TIME_END] &&
    (c == 'Z' || c == 'z' || c == '-') &&
    adjacent_keyval(scanner, lexer, valid, c, false)
  )
    return emit(lexer, valid, TIME_END);
  if (c == ':') return emit(lexer, valid, TIME_SEPARATOR_START);
  if (c == '.')
    return emit(lexer, valid, UNEXPECTED_TIME_FRACTION) ||
      emit(lexer, valid, TIME_FRACTION_START);
  if (c == 'Z' || c == 'z' || c == '+' || c == '-')
    return emit_element_start(scanner, lexer, valid, UNEXPECTED_TIME_OFFSET) ||
      emit_element_start(scanner, lexer, valid, TIME_OFFSET_START);
  return false;
}

static enum Step scan_date_time(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  int32_t c
) {
  if (
    (is_digit(c) && emit(lexer, valid, DATE_DIGITS_START)) ||
    (c != '-' && emit_missing(lexer, valid, INVALID_MISSING_DATE_SEPARATOR)) ||
    (c != ':' && emit_missing(lexer, valid, INVALID_MISSING_TIME_SEPARATOR))
  )
    return STEP_ACCEPT;
  const struct DateElement *const element = date_element(valid);
  if (element && is_digit(c))
    return decide(scan_date_element(lexer, valid, element));
  if (
    (element || valid[DATE_DIGITS_START]) &&
    emit_missing(lexer, valid, INVALID_MISSING_DIGITS)
  )
    return STEP_ACCEPT;
  if (valid[DATE_END]) return decide(scan_date_end(scanner, lexer, valid, c));
  return scan_time_suffix(scanner, lexer, valid, c) ? STEP_ACCEPT : STEP_NEXT;
}

static bool emit_missing_close(
  uint32_t *count,
  TSLexer *lexer,
  const bool *valid,
  enum Token token
) {
  if (!emit_missing(lexer, valid, token)) return false;
  --*count;
  return true;
}

static bool scan_missing_close(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  int32_t c
) {
  if (
    (line_ends(lexer) || c == '[' || c == '=') &&
    (emit_missing(lexer, valid, INVALID_MISSING_STD_TABLE_CLOSE) ||
      emit_missing(lexer, valid, INVALID_MISSING_ARRAY_TABLE_CLOSE))
  )
    return true;
  return at_eof(lexer) &&
    (emit_missing_close(
       &scanner->arrays,
       lexer,
       valid,
       INVALID_MISSING_ARRAY_CLOSE
     ) ||
      emit_missing_close(
        &scanner->inline_tables,
        lexer,
        valid,
        INVALID_MISSING_INLINE_TABLE_CLOSE
      ));
}

static bool scan_closer(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  int32_t c
) {
  const bool array = c == ']';
  uint32_t *const opened = array ? &scanner->arrays : &scanner->inline_tables;
  if (take(lexer, valid, array ? ARRAY_CLOSE : INLINE_TABLE_CLOSE)) {
    --*opened;
    return true;
  }
  return *opened &&
    emit_missing_close(
      array ? &scanner->inline_tables : &scanner->arrays,
      lexer,
      valid,
      array ? INVALID_MISSING_INLINE_TABLE_CLOSE : INVALID_MISSING_ARRAY_CLOSE
    );
}

static bool scan_opener(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  int32_t c
) {
  if (emit(lexer, valid, UNEXPECTED_VALUE)) return true;
  const bool array = c == '[';
  if (!take(lexer, valid, array ? ARRAY_OPEN : INLINE_TABLE_OPEN)) return false;
  ++*(array ? &scanner->arrays : &scanner->inline_tables);
  return true;
}

static bool scan_keyval_part(TSLexer *lexer, const bool *valid, int32_t c) {
  if (emit_missing(lexer, valid, INVALID_MISSING_VALUE)) return true;
  if (c == '=' && emit(lexer, valid, MISSING_PAIR_KEY)) return true;
  if (
    c == '.' &&
    (take(lexer, valid, DOT_SEPARATOR) ||
      emit(lexer, valid, MISSING_DOTTED_KEY))
  )
    return true;
  if (
    (c == '=' || c == '.' || c == '[' || c == '{' || item_ends(lexer)) &&
    emit_missing(lexer, valid, INVALID_MISSING_KEY)
  )
    return true;
  return c != '=' &&
    (!is_key_char(c) || !valid[INVALID_KEY_CHARACTER]) &&
    emit_missing(lexer, valid, INVALID_MISSING_ASSIGNMENT_OPERATOR);
}

static bool
scan_missing_separator(TSLexer *lexer, const bool *valid, int32_t c) {
  if (item_ends(lexer)) return false;
  return emit(lexer, valid, MISSING_ARRAY_SEPARATOR) ||
    ((c == '[' || c == '{') &&
      emit(lexer, valid, MISSING_INLINE_TABLE_SEPARATOR));
}

static bool
starts_junk(const struct Scanner *scanner, const bool *valid, int32_t c) {
  if (is_close(c)) return !closes_container(scanner, c);
  return c == '{' ||
    (c == ',' && !in_container(scanner)) ||
    (keyval_may_follow(valid) &&
      (c == '"' || c == '\'' || !is_scalar_boundary(c)));
}

static bool begin_junk(TSLexer *lexer, const bool *valid) {
  return emit(lexer, valid, UNEXPECTED_CHARACTER_CONTINUATION) ||
    emit(lexer, valid, UNEXPECTED_CHARACTER_START);
}

static bool scan_junk_start(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  int32_t c
) {
  const bool rejected = scanner->rejected_key != NO_REJECTED_KEY ||
    (c == '"' && scanner->unclosed_quote);
  if (!rejected && keyval_ahead(lexer, c, false))
    return end_before_keyval(scanner, lexer, valid);
  return begin_junk(lexer, valid);
}

static void
take_rejected_text(struct Scanner *scanner, TSLexer *lexer, int32_t c) {
  const bool basic = scanner->rejected_key == REJECTED_BASIC_TEXT;
  const int32_t quote = basic ? '"' : '\'';
  bool escaped = false, closed = false;
  while (!closed && !at_eof(lexer) && !is_invalid_encoding(c)) {
    closed = c == quote && !escaped;
    escaped = basic && c == '\\' && !escaped;
    c = advance(lexer);
    lexer->mark_end(lexer);
    if (!closed && high_surrogate(c)) c = split_character(lexer, c);
  }
  if (!closed) return;
  scanner->rejected_key = REJECTED_DOT;
  end_junk(scanner, lexer, c);
}

static bool take_unexpected_character(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  int32_t c
) {
  if (in_rejected_text(scanner)) {
    take_rejected_text(scanner, lexer, c);
  } else if (c == '"' || c == '\'') {
    take_rejected_quote(scanner, lexer, c);
  } else {
    const bool key = is_key_char(c), control = is_control(c);
    scanner->rejected_key = rejected_part(c);
    do {
      c = advance(lexer);
    } while (key ? is_key_char(c) : control && !at_eof(lexer) && is_control(c));
    lexer->mark_end(lexer);
    end_junk(scanner, lexer, c);
  }
  return emit(lexer, valid, UNEXPECTED_CHARACTER);
}

static bool scan_structure(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  int32_t c
) {
  if (c == '[' && take(lexer, valid, ARRAY_TABLE_SECOND_OPEN)) return true;
  if (scan_missing_close(scanner, lexer, valid, c)) return true;
  if (c == ']' && valid[INVALID_ARRAY_TABLE_CLOSE])
    return scan_partial_pair(lexer, valid, ']', INVALID_ARRAY_TABLE_CLOSE);
  if (is_close(c) && scan_closer(scanner, lexer, valid, c)) return true;
  if ((c == '[' || c == '{') && scan_opener(scanner, lexer, valid, c))
    return true;
  if (scan_keyval_part(lexer, valid, c)) return true;
  if (scan_missing_separator(lexer, valid, c)) return true;
  if (at_eof(lexer) || is_newline(c)) return emit(lexer, valid, EXPRESSION_END);
  if (valid[UNEXPECTED_CHARACTER_START] && starts_junk(scanner, valid, c))
    return scan_junk_start(scanner, lexer, valid, c);
  if (keyval_may_follow(valid) && c != '#')
    return emit(lexer, valid, EXPRESSION_END);
  return emit(lexer, valid, MISSING_NEWLINE);
}

static bool scan(struct Scanner *scanner, TSLexer *lexer, const bool *valid) {
  int32_t c = lexer->lookahead;
  lexer->mark_end(lexer);
  if (in_string_body(valid)) return scan_string_body(lexer, valid, c);
  if (valid[COMMENT_END]) return scan_comment_body(lexer, valid, c);
  if (valid[MISSING_ARRAY_SEPARATOR]) scanner->rejected_key = NO_REJECTED_KEY;
  const enum Base base = active_base(valid);

  enum Step result = scan_digits_marker(lexer, valid, c);
  if (result == STEP_NEXT && !valid_base_token(valid, DEC_CONTINUATION, base))
    result = scan_failure(scanner, lexer, valid, &c);
  if (result != STEP_NEXT) return result == STEP_ACCEPT;
  if ((valid[KEY_SPACE] || valid[DOTTED_SPACE]) && is_space(c))
    return scan_key_space(lexer, valid);
  if (
    valid[WORD_FRAGMENT] &&
    !valid[INTEGER_START] &&
    !valid[INVALID_SPECIAL_FLOAT] &&
    !at_eof(lexer) &&
    !is_scalar_boundary(c)
  )
    return scan_word(lexer, valid, c);
  if (valid[UNEXPECTED_CHARACTER])
    return take_unexpected_character(scanner, lexer, valid, c);
  if (in_rejected_text(scanner)) return begin_junk(lexer, valid);

  result = scan_date_time(scanner, lexer, valid, c);
  if (result == STEP_NEXT)
    result = scan_trailing_layout(scanner, lexer, valid, c);
  if (result == STEP_NEXT)
    result = scan_value_continuation(scanner, lexer, valid, base, c);
  if (
    result == STEP_NEXT &&
    in_value_text(valid) &&
    !at_eof(lexer) &&
    is_control(c)
  )
    return take_invalid_characters(lexer, valid, INVALID_CHARACTER);
  if (result == STEP_NEXT) result = scan_value_start(scanner, lexer, valid, c);
  if (result == STEP_NEXT)
    result = scan_number_element(scanner, lexer, valid, base, c);
  if (result != STEP_NEXT) return result == STEP_ACCEPT;
  if (!at_eof(lexer) && valid[INVALID_KEY_CHARACTER] && is_invalid_key_char(c))
    return take_invalid_characters(lexer, valid, INVALID_KEY_CHARACTER);
  if (c == '\r' && valid[INVALID_LINE_ENDING])
    return scan_partial_pair(lexer, valid, '\n', INVALID_LINE_ENDING);
  return !is_space(c) && scan_structure(scanner, lexer, valid, c);
}

void *tree_sitter_toml_external_scanner_create(void) {
  return ts_calloc(1, sizeof(struct Scanner));
}

void tree_sitter_toml_external_scanner_destroy(void *payload) {
  ts_free(payload);
}

unsigned
tree_sitter_toml_external_scanner_serialize(void *payload, char *buffer) {
  const struct Scanner *scanner = payload;
  if (!scanner) return 0;
  if (
    scanner->rejected_key == NO_REJECTED_KEY &&
    !scanner->unclosed_quote &&
    !scanner->arrays &&
    !scanner->inline_tables
  )
    return 0;
  buffer[0] = (char)(scanner->rejected_key | (scanner->unclosed_quote ? 8 : 0));
  for (unsigned i = 0; i < 4; i++) {
    buffer[1 + i] = (char)(scanner->arrays >> (8 * i));
    buffer[5 + i] = (char)(scanner->inline_tables >> (8 * i));
  }
  return 9;
}

void tree_sitter_toml_external_scanner_deserialize(
  void *payload,
  const char *buffer,
  unsigned length
) {
  struct Scanner *scanner = payload;
  if (!scanner) return;
  *scanner = (struct Scanner){0};
  if (length != 9) return;
  scanner->rejected_key = (enum RejectedKey)(buffer[0] & 7);
  scanner->unclosed_quote = (buffer[0] & 8) != 0;
  for (unsigned i = 0; i < 4; i++) {
    scanner->arrays |= (uint32_t)(uint8_t)buffer[1 + i] << (8 * i);
    scanner->inline_tables |= (uint32_t)(uint8_t)buffer[5 + i] << (8 * i);
  }
}

bool tree_sitter_toml_external_scanner_scan(
  void *payload,
  TSLexer *lexer,
  const bool *valid
) {
  struct Scanner *scanner = payload;
  if (!scanner || valid[ERROR_SENTINEL]) return false;
  const bool found = scan(scanner, lexer, valid);
  if (lexer->lookahead > 0x7f) lexer->advance(lexer, false);
  return found;
}
