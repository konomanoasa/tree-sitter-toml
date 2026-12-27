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
  bool word_continuation;
  bool unclosed_quote;
  uint32_t arrays;
  uint32_t inline_tables;
};

enum Base { DEC, HEX, OCT, BIN, NO_BASE };

static const struct {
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

static bool take_pair(TSLexer *lexer) {
  if (high_surrogate(split_character(lexer, lexer->lookahead))) return false;
  lexer->advance(lexer, false);
  return true;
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

static bool is_exponent(int32_t c, enum Base base) {
  return base == DEC && (c == 'e' || c == 'E');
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
      valid[base_token(DEC_JUNK_CONTINUATION, base)] ||
      valid[base_token(INVALID_DEC_CONTINUATION, base)] ||
      valid[base_token(INVALID_DEC_DIGIT, base)]
    )
      return base;
  return NO_BASE;
}

static bool
valid_base_token(const bool *valid, enum Token decimal, enum Base base) {
  return base != NO_BASE && valid[base_token(decimal, base)];
}

static bool valid_date_element_start(const bool *valid) {
  return valid[DATE_FULLYEAR_START] ||
    valid[DATE_MONTH_START] ||
    valid[DATE_MDAY_START] ||
    valid[TIME_HOUR_START] ||
    valid[TIME_MINUTE_START] ||
    valid[TIME_SECOND_START];
}

static bool emit(TSLexer *lexer, const bool *valid, enum Token token) {
  if (!valid[token]) return false;
  lexer->result_symbol = token;
  if (!lexer->eof(lexer)) lexer->advance(lexer, false);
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
  return emit_issue(lexer, valid, invalid, lexer->eof(lexer));
}

static bool take(TSLexer *lexer, const bool *valid, enum Token token) {
  lexer->advance(lexer, false);
  lexer->mark_end(lexer);
  return emit(lexer, valid, token);
}

static int32_t advance_spaces(TSLexer *lexer, bool skip) {
  while (is_space(lexer->lookahead)) lexer->advance(lexer, skip);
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

enum QuotedText { UNCLOSED_TEXT, BROKEN_TEXT, WHOLE_TEXT };

static enum QuotedText take_quoted_text(TSLexer *lexer, int32_t quote) {
  enum QuotedText text = WHOLE_TEXT;
  while (lexer->lookahead != quote) {
    if (quote == '"' && lexer->lookahead == '\\') lexer->advance(lexer, false);
    const int32_t c = lexer->lookahead;
    if (lexer->eof(lexer) || is_newline(c)) return UNCLOSED_TEXT;
    if (high_surrogate(c)) {
      if (!take_pair(lexer)) text = BROKEN_TEXT;
    } else {
      if (is_invalid_encoding(c)) text = BROKEN_TEXT;
      lexer->advance(lexer, false);
    }
  }
  lexer->advance(lexer, false);
  return text;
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

static bool keyval_ahead(TSLexer *lexer, int32_t c, bool has_key, bool bare) {
  for (;; bare = false) {
    if (!bare) pass_gap(lexer, &c);
    if (!bare && (c == '"' || c == '\'')) {
      lexer->advance(lexer, false);
      if (take_quoted_text(lexer, c) == UNCLOSED_TEXT) return false;
      c = lexer->lookahead;
      has_key = true;
    } else {
      for (;;) {
        if (is_key_char(c)) {
          c = advance(lexer);
          has_key = true;
        } else if (!pass_failures(lexer, &c, false)) {
          break;
        }
      }
    }
    pass_gap(lexer, &c);
    if (c == '=') return has_key;
    if (c != '.') return false;
    c = advance(lexer);
  }
}

static bool in_container(const struct Scanner *scanner) {
  return scanner->arrays || scanner->inline_tables;
}

static bool line_ends(TSLexer *lexer) {
  const int32_t c = lexer->lookahead;
  return lexer->eof(lexer) || is_newline(c) || c == '#';
}

static bool item_ends(TSLexer *lexer) {
  const int32_t c = lexer->lookahead;
  return line_ends(lexer) || c == ',' || c == ']' || c == '}';
}

static bool junk_ends(const struct Scanner *scanner, TSLexer *lexer) {
  const int32_t c = lexer->lookahead;
  if (c == '[') return true;
  return in_container(scanner) ? c == '{' || item_ends(lexer)
                               : line_ends(lexer);
}

static bool in_rejected_text(const struct Scanner *scanner) {
  return scanner->rejected_key == REJECTED_BASIC_TEXT ||
    scanner->rejected_key == REJECTED_LITERAL_TEXT;
}

static bool opens_quote(const struct Scanner *scanner, int32_t c) {
  return c == '\'' || (c == '"' && !scanner->unclosed_quote);
}

static enum RejectedKey
take_rejected_keys(struct Scanner *scanner, TSLexer *lexer) {
  enum RejectedKey next = REJECTED_KEY;
  for (bool first = true;; first = false) {
    const int32_t c = lexer->lookahead;
    if (c == '"' || c == '\'') {
      lexer->advance(lexer, false);
      if (first) lexer->mark_end(lexer);
      advance_spaces(lexer, false);
      const bool ends = first && junk_ends(scanner, lexer);
      const enum QuotedText text = take_quoted_text(lexer, c);
      if (text == UNCLOSED_TEXT)
        scanner->unclosed_quote =
          (c == '"' || scanner->unclosed_quote) && !ends;
      if (text == BROKEN_TEXT && first)
        return c == '"' ? REJECTED_BASIC_TEXT : REJECTED_LITERAL_TEXT;
      if (text != WHOLE_TEXT) return NO_REJECTED_KEY;
      next = REJECTED_DOT;
    } else if (is_key_char(c)) {
      while (is_key_char(advance(lexer))) continue;
      next = REJECTED_KEY_CONTINUATION;
    } else {
      return next;
    }
    lexer->mark_end(lexer);
    if (lexer->lookahead != '.') return next;
    lexer->advance(lexer, false);
    lexer->mark_end(lexer);
    next = REJECTED_KEY;
  }
}

static bool adjacent_keyval(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  int32_t c,
  bool bare
) {
  if (!keyval_may_follow(valid)) return false;
  if (scanner->rejected_key != NO_REJECTED_KEY) return false;
  if (keyval_ahead(lexer, c, bare, bare)) return true;
  scanner->rejected_key = REJECTED_KEY_CONTINUATION;
  return false;
}

static bool
end_before_keyval(struct Scanner *scanner, TSLexer *lexer, const bool *valid) {
  if (scanner->unclosed_quote) {
    lexer->advance(lexer, false);
    scanner->unclosed_quote =
      advance_spaces(lexer, false) == '\\' && advance(lexer) == '"';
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

static void resume_rejected_key(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  bool value_start,
  bool numeric
) {
  if (
    (!valid[UNEXPECTED_CHARACTER_START] &&
      !valid[UNEXPECTED_CHARACTER_CONTINUATION] &&
      !valid[UNEXPECTED_CHARACTER] &&
      !numeric) ||
    value_start ||
    is_newline(lexer->lookahead) ||
    lexer->eof(lexer) ||
    lexer->is_at_included_range_start(lexer)
  )
    scanner->rejected_key = NO_REJECTED_KEY;
  if (!is_space(lexer->lookahead))
    continue_rejected_key(scanner, lexer->lookahead, false);
}

static void end_junk(struct Scanner *scanner, TSLexer *lexer, int32_t c) {
  const enum RejectedKey rejected = scanner->rejected_key;
  if (rejected == NO_REJECTED_KEY && !scanner->unclosed_quote) return;
  const bool spaced = pass_gap(lexer, &c);
  if (junk_ends(scanner, lexer)) scanner->unclosed_quote = false;
  continue_rejected_key(scanner, c, spaced);
  update_rejected_key(scanner, rejected);
}

static void end_rejected_digit_chain(
  struct Scanner *scanner,
  TSLexer *lexer,
  enum Base base
) {
  if (scanner->rejected_key == NO_REJECTED_KEY) return;
  while (is_base_digit(lexer->lookahead, base)) lexer->advance(lexer, false);
  end_junk(scanner, lexer, lexer->lookahead);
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
    if (key && high_surrogate(c)) c = split_character(lexer, c);
  } while (
    !lexer->eof(lexer) && (key ? is_invalid_key_char(c) : is_control(c))
  );
  return emit(lexer, valid, token);
}

static int32_t advance_layout(TSLexer *lexer) {
  bool comment = false;
  for (;; lexer->advance(lexer, false)) {
    const int32_t c = lexer->lookahead;
    if (is_newline(c)) comment = false;
    else if (c == '#') comment = true;
    else if (lexer->eof(lexer) || (!comment && !is_space(c))) return c;
  }
}

static bool is_close(int32_t c) {
  return c == ']' || c == '}';
}

static bool closes_container(const struct Scanner *scanner, int32_t close) {
  return close == ']' ? scanner->arrays : scanner->inline_tables;
}

static bool
container_ends(const struct Scanner *scanner, TSLexer *lexer, int32_t c) {
  pass_failures(lexer, &c, false);
  while (is_space(c) || is_newline(c) || c == '#') {
    c = advance_layout(lexer);
    pass_failures(lexer, &c, false);
  }
  const bool ends =
    is_close(c) ? closes_container(scanner, c) : lexer->eof(lexer);
  if (!ends) lexer->advance(lexer, false);
  return ends;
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
      const bool incomplete = lexer->eof(lexer);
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
  advance_spaces(lexer, false);
  return item_ends(lexer);
}

static bool belong_to_key(TSLexer *lexer, const bool *valid, int32_t c) {
  if (!lexer->eof(lexer) && (is_key_char(c) || is_invalid_key_char(c)))
    return true;
  if (is_space(c)) c = advance_spaces(lexer, false);
  if (valid[INVALID_MISSING_KEY])
    return item_ends(lexer) || c == '=' || c == '.' || c == '[' || c == '{';
  return (c == '=' && valid[MISSING_PAIR_KEY]) ||
    (c == '.' && valid[MISSING_DOTTED_KEY] && !valid[KEY_SPACE]);
}

static enum Token failure_token(
  const struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  bool value_start,
  int32_t *c
) {
  if (in_rejected_text(scanner)) return UNEXPECTED_ENCODING;
  if (valid[INNER_ENCODING]) return INNER_ENCODING;
  if (!valid[INVALID_ENCODING]) return STRAY_ENCODING;
  if (!valid[STRAY_ENCODING]) return INVALID_ENCODING;
  if (value_start)
    return belong_to_value(scanner, lexer, valid, c) ? INVALID_ENCODING
                                                     : STRAY_ENCODING;
  if (!valid[INVALID_KEY_CHARACTER])
    return valid[UNEXPECTED_CHARACTER_START] ? STRAY_ENCODING
                                             : INVALID_ENCODING;
  if (belong_to_key(lexer, valid, *c)) return INVALID_ENCODING;
  return valid[UNEXPECTED_ENCODING] && separator_follows(scanner, lexer, c)
    ? UNEXPECTED_ENCODING
    : STRAY_ENCODING;
}

static enum Token layout_token(
  const struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  int32_t c
) {
  if (valid[KEY_SPACE] || valid[DOTTED_SPACE]) {
    pass_gap(lexer, &c);
    return c == '.' ? DOTTED_ENCODING : STRAY_ENCODING;
  }
  return valid[TRAILING_ENCODING] && container_ends(scanner, lexer, c)
    ? TRAILING_ENCODING
    : STRAY_ENCODING;
}

static enum Step scan_failure(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  bool value_start,
  int32_t *c
) {
  if (!pass_failures(lexer, c, true)) return STEP_NEXT;
  enum Token token = failure_token(scanner, lexer, valid, value_start, c);
  if (token == INNER_ENCODING) end_junk(scanner, lexer, *c);
  if (is_space(*c)) *c = advance_spaces(lexer, false);
  if (!in_rejected_text(scanner) && junk_ends(scanner, lexer))
    scanner->unclosed_quote = false;
  if (token == STRAY_ENCODING) token = layout_token(scanner, lexer, valid, *c);
  return decide(emit(lexer, valid, token));
}

static bool scan_key_space(TSLexer *lexer, const bool *valid) {
  int32_t c = advance_spaces(lexer, false);
  lexer->mark_end(lexer);
  pass_gap(lexer, &c);
  return emit(lexer, valid, c == '.' ? DOTTED_SPACE : KEY_SPACE);
}

static enum Step
scan_invalid_text(TSLexer *lexer, const bool *valid, int32_t *c) {
  if (pass_failures(lexer, c, true))
    return decide(emit(lexer, valid, INVALID_ENCODING));
  if (lexer->eof(lexer) || !is_control(*c)) return STEP_NEXT;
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
  if (lexer->eof(lexer) || is_newline(c))
    return emit(lexer, valid, COMMENT_END);
  do {
    c = advance(lexer);
    lexer->mark_end(lexer);
  } while (
    !lexer->eof(lexer) &&
    !is_newline(c) &&
    !is_control(c) &&
    !pass_failures(lexer, &c, false)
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
  return emit_issue(lexer, valid, invalid, lexer->eof(lexer));
}

static bool
scan_hex_escape(TSLexer *lexer, const bool *valid, unsigned remaining) {
  uint32_t value = 0;
  int32_t c = advance(lexer);
  for (; remaining && is_hex_digit(c); remaining--) {
    value = value * 16 + (uint32_t)(c <= '9' ? c - '0' : (c | 32) - 'a' + 10);
    c = advance(lexer);
  }
  const uint64_t lower = (uint64_t)value << (remaining * 4);
  const uint64_t upper = lower | ((UINT64_C(1) << (remaining * 4)) - 1);
  const bool scalar =
    lower <= 0x10ffff && !(lower >= 0xd800 && upper <= 0xdfff);
  const bool incomplete = scalar && lexer->eof(lexer);
  if (high_surrogate(c)) c = split_character(lexer, c);
  if (!remaining || is_invalid_encoding(c))
    return !scalar && emit(lexer, valid, INVALID_UNICODE_ESCAPE);
  return emit_issue(lexer, valid, INVALID_HEX_ESCAPE, incomplete);
}

static bool scan_escape(TSLexer *lexer, const bool *valid) {
  const int32_t c = advance(lexer);
  if (high_surrogate(c)) {
    if (!take_pair(lexer)) return false;
    lexer->mark_end(lexer);
    return emit(lexer, valid, INVALID_ESCAPE);
  }
  if (is_invalid_encoding(c)) return false;
  if (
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
  bool appendable = lexer->eof(lexer);
  if (is_space(c) || is_newline(c)) {
    lexer->mark_end(lexer);
    if (valid[MISSING_ML_BASIC_STRING_CLOSE]) {
      int32_t next = advance_spaces(lexer, false);
      if (high_surrogate(next)) next = split_character(lexer, next);
      if (is_newline(next) || is_invalid_encoding(next)) return false;
      if (lexer->eof(lexer)) {
        lexer->mark_end(lexer);
        appendable = true;
      }
    }
  } else {
    if (!lexer->eof(lexer)) lexer->advance(lexer, false);
    lexer->mark_end(lexer);
  }
  return emit_issue(lexer, valid, INVALID_ESCAPE, appendable);
}

static bool scan_quote(TSLexer *lexer, const bool *valid, int32_t quote) {
  lexer->advance(lexer, false);
  lexer->mark_end(lexer);
  unsigned count = 1;
  while (lexer->lookahead == quote && count < 5) {
    lexer->advance(lexer, false);
    count++;
  }
  if (count == 3) return false;
  return emit(lexer, valid, quote == '"' ? MLB_QUOTE : MLL_QUOTE);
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
    (lexer->eof(lexer) || is_newline(c)) &&
    (emit_missing(lexer, valid, INVALID_MISSING_BASIC_STRING_CLOSE) ||
      emit_missing(lexer, valid, INVALID_MISSING_LITERAL_STRING_CLOSE))
  )
    return true;
  return lexer->eof(lexer) &&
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

static bool take_month_and_day(TSLexer *lexer, int32_t *c) {
  for (unsigned element = 0; element < 2; element++) {
    if (*c != '-') return false;
    *c = advance(lexer);
    if (pass_digits(lexer, c) != 2) return false;
  }
  return true;
}

static bool scan_number_start(TSLexer *lexer, const bool *valid) {
  const bool keyval = valid[INVALID_MISSING_VALUE] || keyval_may_follow(valid);
  const int32_t first = lexer->lookahead;
  if (first == '.') return emit(lexer, valid, FLOAT_START);
  int32_t c = advance(lexer);
  bool digit = is_digit(first);
  if (digit) {
    const enum Base base = first == '0' ? prefix_base(c) : NO_BASE;
    if (base != NO_BASE) {
      c = advance(lexer);
      pass_failures(lexer, &c, false);
      const bool integer =
        !is_base_digit(c, base) && keyval && keyval_ahead(lexer, c, true, true);
      return emit(lexer, valid, integer ? INTEGER_START : RADIX_START);
    }
    unsigned count = 1;
    for (; is_digit(c); c = advance(lexer)) count++;
    const bool broken = pass_failures(lexer, &c, false);
    count += pass_digits(lexer, &c);
    if (c == ':') return emit(lexer, valid, DATE_START);
    if (c == '-' && count == 4) {
      const bool integer = !take_month_and_day(lexer, &c) &&
        keyval &&
        keyval_ahead(lexer, c, true, true);
      return emit(lexer, valid, integer ? INTEGER_START : DATE_START);
    }
    if (
      first == '0' && count >= 2 && count <= 4 && !broken && lexer->eof(lexer)
    )
      return emit(lexer, valid, INCOMPLETE_NUMERIC_VALUE);
  } else {
    pass_failures(lexer, &c, false);
    if (c == 'i' || c == 'n' || c == 'e' || c == 'E')
      return emit(lexer, valid, FLOAT_START);
  }
  bool floating = false, hyphen = false, key = false, separator = false;
  int32_t previous = first;
  while ((!floating || key) && !lexer->eof(lexer) && !is_scalar_boundary(c)) {
    if (pass_failures(lexer, &c, false)) continue;
    if (is_alpha(c)) {
      if (keyval && keyval_ahead(lexer, c, false, false)) floating = false;
      else if ((c == 'e' || c == 'E') && digit && !hyphen) floating = true;
      return emit(lexer, valid, floating ? FLOAT_START : INTEGER_START);
    }
    if (c == '=' && (key || is_digit(previous))) break;
    if (key && (is_digit(c) ? separator : !is_key_char(c) && c != '.'))
      key = false;
    if (is_digit(c)) digit = true;
    if (c == '.') floating = true;
    hyphen = c == '-' || (hyphen && !is_digit(c) && c != '.');
    const bool key_start =
      keyval && !key && digit && !floating && (c == '-' || c == '_');
    key = key || key_start;
    separator = key_start && c == '_';
    previous = c;
    c = advance(lexer);
  }
  if (key && keyval_ahead(lexer, c, true, previous != '.')) floating = false;
  return emit(lexer, valid, floating ? FLOAT_START : INTEGER_START);
}

static bool scan_word(TSLexer *lexer, const bool *valid, int32_t c) {
  const bool first_part = valid[INVALID_VALUE] || valid[INVALID_SPECIAL_FLOAT];
  const int32_t first = c;
  const char *const word = !first_part ? ""
    : first == 't'                     ? "true"
    : first == 'f'                     ? "false"
    : first == 'i'                     ? "inf"
    : first == 'n'                     ? "nan"
                                       : "";
  unsigned position = 0;
  bool prefix = word[0] != '\0', broken = false;
  while (!broken && !lexer->eof(lexer) && !is_scalar_boundary(c)) {
    prefix = prefix && c == word[position];
    position++;
    c = advance(lexer);
    if (prefix && !word[position])
      return (first == 'i' || first == 'n') && emit(lexer, valid, FLOAT_START);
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
    prefix && lexer->eof(lexer)
  );
}

static enum Step scan_value_start(
  TSLexer *lexer,
  const bool *valid,
  int32_t c,
  bool value_start
) {
  if (value_start && (c == '"' || c == '\'')) return STEP_REJECT;
  const bool scalar =
    value_start && !lexer->eof(lexer) && !is_scalar_boundary(c);
  const bool special_float =
    valid[INVALID_SPECIAL_FLOAT] && (c == 'i' || c == 'n');
  if (!scalar && !special_float) return STEP_NEXT;
  if (is_digit(c) || c == '+' || c == '-' || c == '.')
    return decide(scan_number_start(lexer, valid));
  return decide(scan_word(lexer, valid, c));
}

static enum Step
scan_digits_marker(TSLexer *lexer, const bool *valid, int32_t c) {
  if (lexer->eof(lexer) || is_scalar_boundary(c)) return STEP_NEXT;
  if (valid[FRACTION_DIGITS_START] && c != 'e' && c != 'E')
    return decide(emit(lexer, valid, FRACTION_DIGITS_START));
  if (valid[SIGNED_EXPONENT_DIGITS_START])
    return decide(emit(lexer, valid, SIGNED_EXPONENT_DIGITS_START));
  if (!valid[EXPONENT_DIGITS_START]) return STEP_NEXT;
  const bool broken = pass_failures(lexer, &c, false);
  if (c != '+' && c != '-')
    return decide(emit(lexer, valid, EXPONENT_DIGITS_START));
  lexer->mark_end(lexer);
  return decide(broken && emit(lexer, valid, INNER_ENCODING));
}

static void take_number_junk(
  struct Scanner *scanner,
  TSLexer *lexer,
  enum Base base,
  int32_t previous,
  int32_t c
) {
  bool word = scanner->word_continuation;
  scanner->word_continuation = false;
  while (!lexer->eof(lexer)) {
    word = word || (is_key_char(previous) && previous != '_');
    if (pass_failures(lexer, &c, false)) break;
    if (
      is_key_char(c) &&
      !is_base_digit(c, base) &&
      (!is_key_char(previous) || (is_exponent(c, base) && !word))
    ) {
      end_junk(scanner, lexer, c);
      scanner->word_continuation = word &&
        base == DEC &&
        (scanner->arrays > 0 || !keyval_ahead(lexer, c, false, false));
      return;
    }
    if (
      is_scalar_boundary(c) ||
      is_base_digit(c, base) ||
      (c == '.' && base == DEC)
    )
      break;
    update_rejected_key(
      scanner,
      is_key_char(c) ? REJECTED_KEY_CONTINUATION
        : c == '.'   ? REJECTED_KEY
                     : NO_REJECTED_KEY
    );
    previous = c;
    c = advance(lexer);
    if (previous == '_' && is_base_digit(c, base)) break;
    if (previous != '_' || !is_invalid_encoding(c)) lexer->mark_end(lexer);
  }
  end_junk(scanner, lexer, c);
}

enum Separator { NO_SEPARATOR, BROKEN_SEPARATOR, DIGIT_SEPARATOR };

static enum Separator pass_separator(
  struct Scanner *scanner,
  TSLexer *lexer,
  enum Base base,
  int32_t *c
) {
  if (*c != '_') return NO_SEPARATOR;
  *c = advance(lexer);
  const bool broken = pass_failures(lexer, c, false);
  if (!is_base_digit(*c, base)) return broken ? BROKEN_SEPARATOR : NO_SEPARATOR;
  end_rejected_digit_chain(scanner, lexer, base);
  return DIGIT_SEPARATOR;
}

static bool take_invalid_digits(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  enum Base base,
  int32_t c
) {
  const bool separator = c == '_' && valid[INCOMPLETE_NUMBER];
  update_rejected_key(
    scanner,
    is_key_char(c) ? REJECTED_KEY_CONTINUATION : REJECTED_KEY
  );
  int32_t next = advance(lexer);
  if (
    separator &&
    (is_base_digit(next, base) || pass_failures(lexer, &next, false))
  )
    return false;
  lexer->mark_end(lexer);
  const bool incomplete = separator && lexer->eof(lexer);
  take_number_junk(scanner, lexer, base, c, next);
  return emit(
    lexer,
    valid,
    incomplete ? INCOMPLETE_NUMBER : base_token(INVALID_DEC_DIGIT, base)
  );
}

static bool continue_invalid_digits(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  enum Base base,
  int32_t c
) {
  if (
    lexer->eof(lexer) ||
    is_invalid_encoding(c) ||
    is_scalar_boundary(c) ||
    is_base_digit(c, base)
  )
    return false;
  const bool word = scanner->word_continuation;
  scanner->word_continuation = false;
  const enum Token continuation = base_token(DEC_CONTINUATION, base);
  int32_t next = c;
  const enum Separator separator = pass_separator(scanner, lexer, base, &next);
  if (separator == DIGIT_SEPARATOR && emit(lexer, valid, continuation))
    return true;
  if (
    valid[NUMBER_END] &&
    is_key_char(c) &&
    adjacent_keyval(scanner, lexer, valid, next, c == '_')
  )
    return emit(lexer, valid, NUMBER_END);
  if (separator == BROKEN_SEPARATOR && emit(lexer, valid, continuation))
    return true;
  if (
    (base == DEC && c == '.' && valid[FLOAT_FRACTION_START]) ||
    (is_exponent(c, base) &&
      valid[EXPONENT_START] &&
      valid[NUMBER_END] &&
      !word)
  )
    return false;
  scanner->word_continuation = word;
  return emit(lexer, valid, base_token(INVALID_DEC_CONTINUATION, base));
}

static enum Step continue_number_junk(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  enum Base base,
  int32_t c
) {
  if (lexer->eof(lexer) || (!is_key_char(c) && c != '.')) return STEP_NEXT;
  int32_t next = c;
  const enum Separator separator = pass_separator(scanner, lexer, base, &next);
  if (is_base_digit(c, base)) end_rejected_digit_chain(scanner, lexer, base);
  else if (
    valid[NUMBER_END] &&
    separator != DIGIT_SEPARATOR &&
    is_key_char(c) &&
    adjacent_keyval(scanner, lexer, valid, next, c == '_')
  )
    return decide(emit(lexer, valid, NUMBER_END));
  return decide(
    (is_exponent(c, base) &&
      emit_element_start(scanner, lexer, valid, EXPONENT_START)) ||
    emit(lexer, valid, base_token(DEC_JUNK_CONTINUATION, base))
  );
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
  const enum Separator separator = pass_separator(scanner, lexer, base, &next);
  if (separator == DIGIT_SEPARATOR) return emit(lexer, valid, continuation);
  if (!is_base_digit(c, base) && is_key_char(c) && keyval_may_follow(valid)) {
    if (adjacent_keyval(scanner, lexer, valid, next, c == '_'))
      return emit(lexer, valid, NUMBER_END);
    if (
      separator == NO_SEPARATOR &&
      !is_exponent(c, base) &&
      emit(lexer, valid, base_token(DEC_JUNK_START, base))
    )
      return true;
  }
  if (
    is_exponent(c, base) &&
    emit_element_start(scanner, lexer, valid, EXPONENT_START)
  )
    return true;
  if (
    base == DEC &&
    c == '.' &&
    emit_element_start(scanner, lexer, valid, FLOAT_FRACTION_START)
  )
    return true;
  if (is_base_digit(c, base)) end_rejected_digit_chain(scanner, lexer, base);
  return emit(lexer, valid, continuation);
}

static bool scan_leading_zero(TSLexer *lexer, const bool *valid) {
  int32_t c = advance(lexer);
  if (c == '_') {
    do {
      while (c == '_') c = advance(lexer);
    } while (pass_failures(lexer, &c, false));
  }
  return emit(lexer, valid, is_digit(c) ? LEADING_ZERO : DEC_CONTINUATION);
}

static enum Step scan_value_continuation(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  enum Base base,
  int32_t c,
  bool trailing_junk
) {
  const bool end = lexer->eof(lexer);
  const bool radix_digits =
    base != DEC && valid_base_token(valid, INVALID_DEC_DIGIT, base);
  if (
    (end ||
      is_scalar_boundary(c) ||
      ((c == '.' || c == 'e' || c == 'E') && !radix_digits)) &&
    emit_missing(lexer, valid, INVALID_MISSING_DIGITS)
  ) {
    if (c == 'e' || c == 'E') scanner->rejected_key = REJECTED_KEY_CONTINUATION;
    return STEP_ACCEPT;
  }
  if (c == '=') {
    if (valid[UNEXPECTED_CHARACTER_START] && emit(lexer, valid, NUMBER_END))
      return STEP_ACCEPT;
    if (
      valid[INVALID_CHARACTER] &&
      !trailing_junk &&
      !valid_base_token(valid, INVALID_DEC_DIGIT, base)
    )
      return decide(take(lexer, valid, INVALID_CHARACTER));
  }
  if (valid_base_token(valid, INVALID_DEC_CONTINUATION, base)) {
    if (high_surrogate(c)) c = split_character(lexer, c);
    if (continue_invalid_digits(scanner, lexer, valid, base, c))
      return STEP_ACCEPT;
  }
  if (c == '0' && valid[LEADING_ZERO])
    return decide(scan_leading_zero(lexer, valid));
  if (valid_base_token(valid, DEC_JUNK_CONTINUATION, base)) {
    const enum Step result =
      continue_number_junk(scanner, lexer, valid, base, c);
    if (result != STEP_NEXT) return result;
  }
  if (
    valid_base_token(valid, DEC_CONTINUATION, base) &&
    !end &&
    !is_scalar_boundary(c)
  )
    return decide(continue_number(scanner, lexer, valid, base, c));
  return STEP_NEXT;
}

static enum Step scan_control_character(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  enum Base base,
  int32_t c,
  bool trailing_junk
) {
  if (lexer->eof(lexer) || !is_control(c)) return STEP_NEXT;
  if (valid_base_token(valid, INVALID_DEC_DIGIT, base))
    return decide(take_invalid_digits(scanner, lexer, valid, base, c));
  const enum Token token = valid[INVALID_KEY_CHARACTER] ? INVALID_KEY_CHARACTER
    : valid[INVALID_CHARACTER] && !trailing_junk        ? INVALID_CHARACTER
                                                        : UNEXPECTED_CHARACTER;
  if (!valid[token]) return STEP_NEXT;
  return decide(take_invalid_characters(lexer, valid, token));
}

static enum Step scan_number_element(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  enum Base base,
  int32_t c
) {
  if ((c == 'e' || c == 'E') && valid[EXPONENT_START]) {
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
    !lexer->eof(lexer) &&
    !is_scalar_boundary(c)
  )
    return decide(
      !is_base_digit(c, base) &&
      take_invalid_digits(scanner, lexer, valid, base, c)
    );
  return STEP_NEXT;
}

static bool scan_date_element(TSLexer *lexer, const bool *valid) {
  unsigned count = 0, value = 0;
  int32_t c = lexer->lookahead;
  for (; is_digit(c); c = advance(lexer)) {
    if (count == 5) continue;
    value = value * 10 + (unsigned)(c - '0');
    count++;
  }
  const bool broken = pass_failures(lexer, &c, false);
  if (valid[DATE_FULLYEAR_START]) {
    pass_digits(lexer, &c);
    if (c != ':') return emit(lexer, valid, DATE_FULLYEAR_START);
  }
  unsigned index = 0;
  while (!valid[date_elements[index].start]) index++;
  const unsigned minimum = date_elements[index].minimum;
  const unsigned maximum = date_elements[index].maximum;
  const bool appendable = count == 1 && value * 10 <= maximum;
  if (
    (count == 2 && value >= minimum && value <= maximum) ||
    (appendable && broken)
  )
    return emit(lexer, valid, date_elements[index].start);
  return emit_issue(
    lexer,
    valid,
    date_elements[index].invalid,
    appendable && lexer->eof(lexer)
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
    if (
      (count == 2 && c == ':') || (count > 0 && count <= 2 && lexer->eof(lexer))
    )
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
  if (c == ':') return emit(lexer, valid, TIME_SECONDS_START);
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
  if (is_digit(c) && emit(lexer, valid, DATE_DIGITS_START)) return STEP_ACCEPT;
  if (c != '-' && valid[INVALID_MISSING_DATE_SEPARATOR])
    return decide(emit_missing(lexer, valid, INVALID_MISSING_DATE_SEPARATOR));
  if (c != ':' && valid[INVALID_MISSING_TIME_SEPARATOR])
    return decide(emit_missing(lexer, valid, INVALID_MISSING_TIME_SEPARATOR));
  if (
    !is_digit(c) &&
    (valid_date_element_start(valid) || valid[DATE_DIGITS_START]) &&
    valid[INVALID_MISSING_DIGITS]
  )
    return decide(emit_missing(lexer, valid, INVALID_MISSING_DIGITS));
  if (is_digit(c) && valid_date_element_start(valid))
    return decide(scan_date_element(lexer, valid));
  if (valid[DATE_END]) return decide(scan_date_end(scanner, lexer, valid, c));
  return STEP_NEXT;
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

static bool take_stray_close(TSLexer *lexer, const bool *valid, int32_t c) {
  if (emit(lexer, valid, UNEXPECTED_CHARACTER_CONTINUATION)) return true;
  do {
    lexer->advance(lexer, false);
  } while (lexer->lookahead == c);
  lexer->mark_end(lexer);
  return emit(lexer, valid, STRAY_CLOSE);
}

static bool scan_missing_close(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  int32_t c,
  bool end
) {
  if (
    (end || c == '#' || c == '[' || c == '=') &&
    (emit_missing(lexer, valid, INVALID_MISSING_STD_TABLE_CLOSE) ||
      emit_missing(lexer, valid, INVALID_MISSING_ARRAY_TABLE_CLOSE))
  )
    return true;
  return lexer->eof(lexer) &&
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

static enum Step scan_closer(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  int32_t c,
  bool spaced
) {
  const bool array = c == ']';
  uint32_t *opened = array ? &scanner->arrays : &scanner->inline_tables;
  const enum Token close = array ? ARRAY_CLOSE : INLINE_TABLE_CLOSE;
  if (valid[close]) {
    --*opened;
    scanner->unclosed_quote = false;
    return decide(take(lexer, valid, close));
  }
  if (
    *opened &&
    emit_missing_close(
      array ? &scanner->inline_tables : &scanner->arrays,
      lexer,
      valid,
      array ? INVALID_MISSING_INLINE_TABLE_CLOSE : INVALID_MISSING_ARRAY_CLOSE
    )
  )
    return STEP_ACCEPT;
  if (
    !*opened && (valid[STRAY_CLOSE] || valid[UNEXPECTED_CHARACTER_CONTINUATION])
  )
    return decide(!spaced && take_stray_close(lexer, valid, c));
  return STEP_NEXT;
}

static enum Step scan_opener(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  int32_t c,
  bool spaced
) {
  if (valid[UNEXPECTED_VALUE])
    return decide(emit(lexer, valid, UNEXPECTED_VALUE));
  const bool array = c == '[';
  const enum Token open = array ? ARRAY_OPEN : INLINE_TABLE_OPEN;
  if (!valid[open]) return STEP_NEXT;
  if (spaced) return STEP_REJECT;
  ++*(array ? &scanner->arrays : &scanner->inline_tables);
  scanner->unclosed_quote = false;
  return decide(take(lexer, valid, open));
}

static enum Step scan_keyval_part(
  TSLexer *lexer,
  const bool *valid,
  int32_t c,
  bool spaced,
  bool end
) {
  if (
    (end || c == '#' || c == ']' || c == '}' || c == ',') &&
    (emit_missing(lexer, valid, INVALID_MISSING_VALUE) ||
      emit_missing(lexer, valid, INVALID_MISSING_ASSIGNMENT_OPERATOR) ||
      emit_missing(lexer, valid, INVALID_MISSING_KEY))
  )
    return STEP_ACCEPT;
  if (c == '=' && valid[MISSING_PAIR_KEY])
    return decide(emit(lexer, valid, MISSING_PAIR_KEY));
  if (c == '.' && valid[DOT_SEPARATOR])
    return decide(take(lexer, valid, DOT_SEPARATOR));
  if (c == '.' && valid[MISSING_DOTTED_KEY])
    return decide(!spaced && emit(lexer, valid, MISSING_DOTTED_KEY));
  if (
    (c == '=' || c == '.' || c == '[' || c == '{' || c == ',') &&
    emit_missing(lexer, valid, INVALID_MISSING_KEY)
  )
    return STEP_ACCEPT;
  if (
    !end &&
    c != '.' &&
    c != '=' &&
    (spaced || !is_key_char(c) || !valid[INVALID_KEY_CHARACTER]) &&
    emit_missing(lexer, valid, INVALID_MISSING_ASSIGNMENT_OPERATOR)
  )
    return STEP_ACCEPT;
  return STEP_NEXT;
}

static bool
scan_missing_separator(TSLexer *lexer, const bool *valid, int32_t c) {
  return emit(lexer, valid, MISSING_ARRAY_SEPARATOR) ||
    ((c == '[' || c == '{') &&
      emit(lexer, valid, MISSING_INLINE_TABLE_SEPARATOR));
}

static bool
starts_junk(const struct Scanner *scanner, const bool *valid, int32_t c) {
  return (!in_container(scanner) && (c == ']' || c == '}' || c == ',')) ||
    c == '{' ||
    (keyval_may_follow(valid) &&
      (c == '"' || c == '\'' || !is_scalar_boundary(c)));
}

static bool begin_junk(TSLexer *lexer, const bool *valid, bool spaced) {
  return (!spaced && emit(lexer, valid, UNEXPECTED_CHARACTER_CONTINUATION)) ||
    emit(lexer, valid, UNEXPECTED_CHARACTER_START);
}

static bool scan_junk_start(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  int32_t c,
  bool spaced
) {
  if (
    (is_key_char(c) || c == '.' || opens_quote(scanner, c)) &&
    scanner->rejected_key == NO_REJECTED_KEY
  ) {
    if (keyval_ahead(lexer, c, false, false))
      return end_before_keyval(scanner, lexer, valid);
    scanner->rejected_key =
      is_key_char(c) ? REJECTED_KEY_CONTINUATION : REJECTED_KEY;
  }
  return begin_junk(lexer, valid, spaced);
}

static bool scan_rejected_text(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  int32_t c
) {
  if (!valid[UNEXPECTED_CHARACTER]) return begin_junk(lexer, valid, false);
  const bool basic = scanner->rejected_key == REJECTED_BASIC_TEXT;
  const int32_t quote = basic ? '"' : '\'';
  bool escaped = false, closed = false;
  while (
    !closed && !lexer->eof(lexer) && !is_newline(c) && !is_invalid_encoding(c)
  ) {
    closed = c == quote && !escaped;
    escaped = basic && c == '\\' && !escaped;
    c = advance(lexer);
    lexer->mark_end(lexer);
    if (!closed && high_surrogate(c)) c = split_character(lexer, c);
  }
  if (closed) {
    scanner->rejected_key = REJECTED_DOT;
    end_junk(scanner, lexer, c);
  }
  return emit(lexer, valid, UNEXPECTED_CHARACTER);
}

static bool take_unexpected_character(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  int32_t c
) {
  if (is_key_char(c) || opens_quote(scanner, c)) {
    const enum RejectedKey rejected = take_rejected_keys(scanner, lexer);
    update_rejected_key(scanner, rejected);
    if (rejected == NO_REJECTED_KEY)
      return emit(lexer, valid, UNEXPECTED_CHARACTER);
  } else {
    update_rejected_key(scanner, REJECTED_KEY);
    lexer->advance(lexer, false);
    lexer->mark_end(lexer);
  }
  end_junk(scanner, lexer, lexer->lookahead);
  return emit(lexer, valid, UNEXPECTED_CHARACTER);
}

static bool scan_after_layout(
  struct Scanner *scanner,
  TSLexer *lexer,
  const bool *valid,
  int32_t c
) {
  const bool spaced = is_space(c);
  if (spaced) {
    if (valid[MISSING_PAIR_KEY]) return false;
    c = advance_spaces(lexer, true);
    lexer->mark_end(lexer);
    if (valid[STRAY_ENCODING] && pass_failures(lexer, &c, false)) return false;
  }
  continue_rejected_key(scanner, c, spaced);
  const bool end = lexer->eof(lexer) || is_newline(c);

  if (c == '[' && !spaced && valid[ARRAY_TABLE_SECOND_OPEN])
    return take(lexer, valid, ARRAY_TABLE_SECOND_OPEN);
  if (scan_missing_close(scanner, lexer, valid, c, end)) return true;
  if (c == ']' && valid[INVALID_ARRAY_TABLE_CLOSE])
    return scan_partial_pair(lexer, valid, ']', INVALID_ARRAY_TABLE_CLOSE);
  enum Step result = STEP_NEXT;
  if (c == ']' || c == '}')
    result = scan_closer(scanner, lexer, valid, c, spaced);
  else if (c == '[' || c == '{')
    result = scan_opener(scanner, lexer, valid, c, spaced);
  if (result == STEP_NEXT)
    result = scan_keyval_part(lexer, valid, c, spaced, end);
  if (result != STEP_NEXT) return result == STEP_ACCEPT;

  if (!item_ends(lexer) && scan_missing_separator(lexer, valid, c)) return true;
  if (
    !end &&
    (valid[UNEXPECTED_CHARACTER_START] ||
      (!spaced && valid[UNEXPECTED_CHARACTER_CONTINUATION])) &&
    starts_junk(scanner, valid, c)
  )
    return scan_junk_start(scanner, lexer, valid, c, spaced);
  if (!end && valid[UNEXPECTED_CHARACTER])
    return take_unexpected_character(scanner, lexer, valid, c);
  if (
    valid[EXPRESSION_END] && (end || (keyval_may_follow(valid) && c != '#'))
  ) {
    if (end) scanner->unclosed_quote = false;
    return emit(lexer, valid, EXPRESSION_END);
  }
  return !end && emit(lexer, valid, MISSING_NEWLINE);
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
    !scanner->word_continuation &&
    !scanner->unclosed_quote &&
    !scanner->arrays &&
    !scanner->inline_tables
  )
    return 0;
  buffer[0] = (char)(scanner->rejected_key |
    (scanner->word_continuation ? 8 : 0) |
    (scanner->unclosed_quote ? 16 : 0));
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
  scanner->word_continuation = (buffer[0] & 8) != 0;
  scanner->unclosed_quote = (buffer[0] & 16) != 0;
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
  const enum Base base = active_base(valid);
  const bool value_start = valid[INTEGER_START];
  const bool numeric =
    base != NO_BASE || valid[EXPONENT_START] || valid[INNER_ENCODING];
  resume_rejected_key(scanner, lexer, valid, value_start, numeric);
  int32_t c = lexer->lookahead;
  lexer->mark_end(lexer);
  if (in_string_body(valid)) return scan_string_body(lexer, valid, c);
  if (valid[COMMENT_END]) return scan_comment_body(lexer, valid, c);
  const bool trailing_junk = !value_start &&
    valid[INVALID_CHARACTER] &&
    valid[UNEXPECTED_CHARACTER_START];

  enum Step result = scan_digits_marker(lexer, valid, c);
  if (result == STEP_NEXT && !valid_base_token(valid, DEC_CONTINUATION, base))
    result = scan_failure(scanner, lexer, valid, value_start, &c);
  if (result != STEP_NEXT) return result == STEP_ACCEPT;
  if ((valid[KEY_SPACE] || valid[DOTTED_SPACE]) && is_space(c))
    return scan_key_space(lexer, valid);
  if (
    valid[WORD_FRAGMENT] &&
    !value_start &&
    !valid[INVALID_SPECIAL_FLOAT] &&
    !lexer->eof(lexer) &&
    !is_scalar_boundary(c)
  )
    return scan_word(lexer, valid, c);
  if (in_rejected_text(scanner))
    return scan_rejected_text(scanner, lexer, valid, c);

  result = scan_date_time(scanner, lexer, valid, c);
  if (result == STEP_NEXT)
    result = scan_trailing_layout(scanner, lexer, valid, c);
  if (result == STEP_NEXT)
    result =
      scan_value_continuation(scanner, lexer, valid, base, c, trailing_junk);
  if (result == STEP_NEXT)
    result =
      scan_control_character(scanner, lexer, valid, base, c, trailing_junk);
  if (result == STEP_NEXT)
    result = scan_value_start(lexer, valid, c, value_start);
  if (result == STEP_NEXT && scan_time_suffix(scanner, lexer, valid, c))
    result = STEP_ACCEPT;
  if (result == STEP_NEXT)
    result = scan_number_element(scanner, lexer, valid, base, c);
  if (result != STEP_NEXT) return result == STEP_ACCEPT;
  if (
    !lexer->eof(lexer) && valid[INVALID_KEY_CHARACTER] && is_invalid_key_char(c)
  )
    return take_invalid_characters(lexer, valid, INVALID_KEY_CHARACTER);
  if (c == '\r' && valid[INVALID_LINE_ENDING])
    return scan_partial_pair(lexer, valid, '\n', INVALID_LINE_ENDING);
  return scan_after_layout(scanner, lexer, valid, c);
}
