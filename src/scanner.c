#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#include "tree_sitter/parser.h"

#define DEL_SPACE 512
// The open delimiters, each a strip mark, the text and a NUL, share what is left of the serialization buffer.
#define HEREDOC_SPACE (TREE_SITTER_SERIALIZATION_BUFFER_SIZE - 5)

typedef struct {
    bool in_heredoc;
    // A comment line inside a continued instruction was just read: its newline does not end it.
    bool comment_newline;
    // The file opened with the `# escape=\`` parser directive.
    bool backtick;
    // A line behind which there can be no parser directive has been read.
    bool directives_done;
    // A delimiter did not fit, so no later one may be kept either.
    bool overflow;
    uint16_t length;
    char heredocs[HEREDOC_SPACE];
} scanner_state;

enum TokenType {
    HEREDOC_MARKER,
    HEREDOC_LINE,
    HEREDOC_END,
    HEREDOC_NL,
    ERROR_SENTINEL,
    EOF_INSTRUCTION_END,
    COMMENT,
    COMMENT_NEWLINE,
    LITERAL_DOLLAR,
    SPACED_EXPANSION_SEPARATOR,
    // Never returned: it is valid only where the file starts.
    FILE_START,
    // The four below are returned only in a file that escapes with a backtick.
    LINE_CONTINUATION,
    REQUIRED_LINE_CONTINUATION,
    BACKTICK_SHELL_TEXT,
    LITERAL_BACKSLASH,
    BACKTICK_ESCAPE,
    WORD_SEPARATOR,
};

void *tree_sitter_dockerfile_external_scanner_create() {
    scanner_state *state = malloc(sizeof(scanner_state));
    memset(state, 0, sizeof(scanner_state));
    return state;
}

void tree_sitter_dockerfile_external_scanner_destroy(void *payload) { free(payload); }

unsigned tree_sitter_dockerfile_external_scanner_serialize(void *payload,
                                                           char *buffer) {
    scanner_state *state = payload;

    buffer[0] = state->in_heredoc;
    buffer[1] = state->comment_newline;
    buffer[2] = state->backtick;
    buffer[3] = state->directives_done;
    buffer[4] = state->overflow;
    memcpy(&buffer[5], state->heredocs, state->length);
    return 5 + state->length;
}

void tree_sitter_dockerfile_external_scanner_deserialize(void *payload,
                                                         const char *buffer,
                                                         unsigned length) {
    scanner_state *state = payload;
    memset(state, 0, sizeof(scanner_state));
    if (length < 5)
        return;

    state->in_heredoc = buffer[0];
    state->comment_newline = buffer[1];
    state->backtick = buffer[2];
    state->directives_done = buffer[3];
    state->overflow = buffer[4];
    state->length = length - 5;
    memcpy(state->heredocs, &buffer[5], state->length);
}

// Not <ctype.h>: wasm32 builds link no libc. ~keep
static bool is_ascii_alpha(int32_t c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

static char ascii_lower(int32_t c) { return (char)(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c); }

static void skip_whitespace(TSLexer *lexer) {
    while (lexer->lookahead != '\0' && lexer->lookahead != '\n' &&
           iswspace(lexer->lookahead))
        lexer->advance(lexer, true);
}

// The rest of a marker, behind its first `<`.
static bool scan_marker_rest(scanner_state *state, TSLexer *lexer) {
    if (lexer->lookahead != '<')
        return false;
    lexer->advance(lexer, false);

    bool stripping = false;
    if (lexer->lookahead == '-') {
        stripping = true;
        lexer->advance(lexer, false);
    }

    // `<<<` is a here-string.
    if (lexer->lookahead == '<')
        return false;

    int32_t quote = 0;
    if (lexer->lookahead == '"' || lexer->lookahead == '\'') {
        quote = lexer->lookahead;
        lexer->advance(lexer, false);
    }

    // Reserve a reasonable amount of space for the heredoc delimiter string.
    // Most heredocs (like EOF, EOT, EOS, FILE, etc.) are pretty short so we'll
    // usually only need a few bytes. We're also limited to less than 1024 bytes
    // by tree-sitter since our state has to fit in
    // TREE_SITTER_SERIALIZATION_BUFFER_SIZE.
    char delimiter[DEL_SPACE];

    // We start recording the actual string at position 1 since we store whether
    // it's a stripping heredoc in the first position (with either a dash or a
    // space).
    unsigned del_idx = 1;

    while (lexer->lookahead != '\0' &&
           (quote ? lexer->lookahead != quote : !iswspace(lexer->lookahead))) {
        if (lexer->lookahead == '\\') {
            lexer->advance(lexer, false);

            if (lexer->lookahead == '\0') {
                return false;
            }
        }

        // Delimiters are stored and compared by their low byte, which must not end the string.
        if ((char)lexer->lookahead == '\0')
            return false;

        if (del_idx > 0) {
            delimiter[del_idx++] = (char)lexer->lookahead;
        }
        lexer->advance(lexer, false);

        // If we run out of space, stop recording the delimiter but keep
        // advancing the lexer to ensure that we at least parse the marker
        // correctly. Reserve two bytes: one for the strip indicator and
        // one for the terminating null byte.
        if (del_idx >= DEL_SPACE - 2) {
            del_idx = 0;
        }
    }

    if (quote) {
        if (lexer->lookahead != quote) {
            return false;
        }
        lexer->advance(lexer, false);
    }

    // `<<` followed by a space or by nothing opens no heredoc.
    if (del_idx == 1)
        return false;

    if (del_idx == 0) {
        lexer->result_symbol = HEREDOC_MARKER;
        return true;
    }

    delimiter[0] = stripping ? '-' : ' ';
    delimiter[del_idx] = '\0';

    if (!state->overflow && state->length + del_idx + 1 <= HEREDOC_SPACE) {
        memcpy(&state->heredocs[state->length], delimiter, del_idx + 1);
        state->length += del_idx + 1;
    } else {
        state->overflow = true;
    }

    lexer->result_symbol = HEREDOC_MARKER;
    return true;
}

static bool scan_marker(scanner_state *state, TSLexer *lexer) {
    skip_whitespace(lexer);

    if (lexer->lookahead != '<')
        return false;
    lexer->advance(lexer, false);
    return scan_marker_rest(state, lexer);
}

static bool scan_content(scanner_state *state, TSLexer *lexer,
                         const bool *valid_symbols) {
    if (state->length == 0) {
        state->in_heredoc = false;
        return false;
    }

    state->in_heredoc = true;

    // `<<-` strips leading tabs only.
    if (state->heredocs[0] == '-') {
        while (lexer->lookahead == '\t')
            lexer->advance(lexer, true);
    }

    if (valid_symbols[HEREDOC_END]) {
        unsigned delim_idx = 1;
        // Look for the current heredoc delimiter.
        while (state->heredocs[delim_idx] != '\0' &&
               lexer->lookahead != '\0' &&
               (char)lexer->lookahead == state->heredocs[delim_idx]) {
            lexer->advance(lexer, false);
            delim_idx++;
        }

        // The delimiter must be the whole line.
        if (state->heredocs[delim_idx] == '\0' &&
            (lexer->lookahead == '\n' || lexer->lookahead == '\r' || lexer->eof(lexer))) {
            lexer->result_symbol = HEREDOC_END;

            // Shift the first heredoc off the list.
            state->length -= delim_idx + 1;
            memmove(state->heredocs, &state->heredocs[delim_idx + 1], state->length);
            if (state->length == 0) {
                state->in_heredoc = false;
                state->overflow = false;
            }

            return true;
        }
    }

    if (!valid_symbols[HEREDOC_LINE])
        return false;

    lexer->result_symbol = HEREDOC_LINE;

    for (;;) {
        switch (lexer->lookahead) {
        case '\0':
            if (lexer->eof(lexer)) {
                state->in_heredoc = false;
                return true;
            }
            lexer->advance(lexer, false);
            break;

        case '\n':
            return true;

        default:
            lexer->advance(lexer, false);
        }
    }
}

// A comment is a `#` that is the first thing on its line.
static bool scan_comment(scanner_state *state, TSLexer *lexer, const bool *valid_symbols, uint32_t blanks) {
    bool newline_skipped = false;
    // Where the instruction can end, a newline is its terminator and must not be skipped here.
    // Behind a heredoc marker the next newline starts the body.
    bool pending = state->length > 0;
    bool skip_newlines = !valid_symbols[EOF_INSTRUCTION_END] && !pending;

    while (lexer->lookahead == ' ' || lexer->lookahead == '\t' || lexer->lookahead == '\r' ||
           lexer->lookahead == 0xfeff || (skip_newlines && lexer->lookahead == '\n')) {
        if (lexer->lookahead == '\n') {
            newline_skipped = true;
            blanks = 0;
        } else {
            blanks++;
        }
        lexer->advance(lexer, true);
    }

    if (lexer->lookahead != '#')
        return false;

    // get_column rescans the line, so it is asked only at a `#`.
    bool line_start = lexer->get_column(lexer) <= blanks || (newline_skipped && blanks == 0);

    // The other comment is the shell comment behind a heredoc marker.
    if (!(line_start || pending))
        return false;

    // Parser directives are the first lines of the file, with no blank line before or between them.
    bool may_be_directive = valid_symbols[FILE_START] && !valid_symbols[ERROR_SENTINEL] && !state->directives_done;
    char text[24];
    unsigned length = 0;
    while (lexer->lookahead != '\n' && !lexer->eof(lexer)) {
        // The directive's name and value, without blanks and in lower case.
        int32_t c = lexer->lookahead;
        if (may_be_directive && c != ' ' && c != '\t' && c != '\r' && length < sizeof(text) - 1)
            text[length++] = c < 128 ? ascii_lower(c) : '?';
        lexer->advance(lexer, false);
    }
    if (may_be_directive) {
        text[length] = '\0';
        if (newline_skipped) {
            state->directives_done = true;
        } else if (strcmp(text, "#escape=`") == 0) {
            state->backtick = true;
        } else if (strcmp(text, "#escape=\\") != 0 && strncmp(text, "#syntax=", 8) != 0 &&
                   strncmp(text, "#check=", 7) != 0) {
            state->directives_done = true;
        }
    }

    // The newline of a comment line never ends an instruction: one that is still open here was continued.
    state->comment_newline = line_start && !valid_symbols[ERROR_SENTINEL];
    lexer->result_symbol = COMMENT;
    return true;
}

// The continuation behind a backtick that has been read, if the line ends there.
static bool scan_backtick_continuation(TSLexer *lexer, const bool *valid_symbols) {
    while (lexer->lookahead == ' ' || lexer->lookahead == '\t' || lexer->lookahead == '\r')
        lexer->advance(lexer, false);
    if (lexer->lookahead != '\n')
        return false;
    // Empty lines behind a continuation belong to it.
    while (lexer->lookahead == ' ' || lexer->lookahead == '\t' || lexer->lookahead == '\r' ||
           lexer->lookahead == '\n') {
        bool newline = lexer->lookahead == '\n';
        lexer->advance(lexer, false);
        if (newline)
            lexer->mark_end(lexer);
    }
    lexer->result_symbol = valid_symbols[REQUIRED_LINE_CONTINUATION] ? REQUIRED_LINE_CONTINUATION : LINE_CONTINUATION;
    return true;
}

// Shell text up to the end of the line, a continuation or a heredoc marker. A backslash is an ordinary character
// here. `word_start` says whether a `<<` at the current position would open a heredoc.
static bool scan_backtick_shell_text(TSLexer *lexer, bool has_content, bool word_start) {
    int32_t quote = 0;
    lexer->result_symbol = BACKTICK_SHELL_TEXT;
    while (lexer->lookahead != '\n' && !lexer->eof(lexer)) {
        int32_t c = lexer->lookahead;
        if (c == '`') {
            lexer->mark_end(lexer);
            lexer->advance(lexer, false);
            while (lexer->lookahead == ' ' || lexer->lookahead == '\t' || lexer->lookahead == '\r')
                lexer->advance(lexer, false);
            if (lexer->lookahead == '\n' || lexer->eof(lexer))
                return has_content;
            // It escapes the next character.
            lexer->advance(lexer, false);
            has_content = true;
            word_start = false;
            continue;
        }
        if (c == '<' && word_start && !quote) {
            lexer->mark_end(lexer);
            lexer->advance(lexer, false);
            if (lexer->lookahead == '<') {
                lexer->advance(lexer, false);
                if (lexer->lookahead == '-')
                    lexer->advance(lexer, false);
                if (lexer->lookahead != '<' && lexer->lookahead != ' ' && lexer->lookahead != '\t' &&
                    lexer->lookahead != '\n' && !lexer->eof(lexer))
                    return has_content;
                while (lexer->lookahead == '<')
                    lexer->advance(lexer, false);
            }
            has_content = true;
            word_start = false;
            continue;
        }
        if (quote) {
            if (c == quote)
                quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        }
        word_start = c == ' ' || c == '\t' || (word_start && c >= '0' && c <= '9');
        lexer->advance(lexer, false);
        has_content = true;
    }
    lexer->mark_end(lexer);
    return has_content;
}

// What differs in a file that escapes with a backtick. Sets `handled` when the result is final; otherwise only
// blanks have been skipped, and their number is returned.
static uint32_t scan_backtick_file(scanner_state *state, TSLexer *lexer, const bool *valid_symbols, bool *handled) {
    *handled = true;
    if (valid_symbols[LITERAL_BACKSLASH] && lexer->lookahead == '\\') {
        lexer->advance(lexer, false);
        lexer->mark_end(lexer);
        // Blanks that only end the line belong to the word, as in `c:\ `.
        while (lexer->lookahead == ' ' || lexer->lookahead == '\t')
            lexer->advance(lexer, false);
        if (lexer->lookahead == '\n' || lexer->eof(lexer))
            lexer->mark_end(lexer);
        lexer->result_symbol = LITERAL_BACKSLASH;
        return 1;
    }

    uint32_t blanks = 0;
    while (lexer->lookahead == ' ' || lexer->lookahead == '\t') {
        lexer->advance(lexer, true);
        blanks++;
    }

    // In a double-quoted string, `" and `` are escapes.
    bool escape = blanks == 0 && valid_symbols[BACKTICK_ESCAPE] && lexer->lookahead == '`';

    bool text = valid_symbols[BACKTICK_SHELL_TEXT];
    switch (lexer->lookahead) {
    case '`':
        lexer->mark_end(lexer);
        lexer->advance(lexer, false);
        if (escape && (lexer->lookahead == '"' || lexer->lookahead == '`')) {
            lexer->advance(lexer, false);
            lexer->mark_end(lexer);
            lexer->result_symbol = BACKTICK_ESCAPE;
            return 1;
        }
        bool continued = scan_backtick_continuation(lexer, valid_symbols);
        // With nothing behind it, the backtick ends the instruction.
        if (lexer->eof(lexer) && valid_symbols[EOF_INSTRUCTION_END] && state->length == 0) {
            lexer->mark_end(lexer);
            lexer->result_symbol = EOF_INSTRUCTION_END;
            return 1;
        }
        if (continued)
            return 1;
        return text && scan_backtick_shell_text(lexer, true, false);
    case '<':
        if (!text)
            break;
        lexer->advance(lexer, false);
        if (lexer->lookahead == '<')
            return scan_marker_rest(state, lexer);
        return scan_backtick_shell_text(lexer, true, false);
    case '[': {
        if (!text)
            break;
        lexer->advance(lexer, false);
        while (lexer->lookahead == ' ' || lexer->lookahead == '\t')
            lexer->advance(lexer, false);
        // Left to the lexer: it may open an exec-form array.
        if (lexer->lookahead == '"' || lexer->lookahead == ']')
            return 0;
        return scan_backtick_shell_text(lexer, true, false);
    }
    case '-':
        if (!text)
            break;
        lexer->advance(lexer, false);
        // Left to the lexer: it may be a flag of the instruction.
        if (lexer->lookahead == '-')
            return 0;
        return scan_backtick_shell_text(lexer, true, false);
    case '#':
        if (!text || state->length > 0 || lexer->get_column(lexer) <= blanks)
            break;
        return scan_backtick_shell_text(lexer, false, false);
    case '\n':
    case '\r':
        break;
    default:
        if (!text || lexer->eof(lexer))
            break;
        return scan_backtick_shell_text(lexer, false, true);
    }
    *handled = false;
    return blanks;
}

bool tree_sitter_dockerfile_external_scanner_scan(void *payload, TSLexer *lexer,
                                                  const bool *valid_symbols) {
    scanner_state *state = payload;

    if (state->comment_newline && lexer->lookahead == '\n') {
        state->comment_newline = false;
        unsigned newlines = 0;
        lexer->advance(lexer, false);
        lexer->mark_end(lexer);
        // Blank lines behind the comment do not end the instruction either.
        while (lexer->lookahead == ' ' || lexer->lookahead == '\t' || lexer->lookahead == '\r' ||
               lexer->lookahead == '\n') {
            bool newline = lexer->lookahead == '\n';
            lexer->advance(lexer, false);
            if (newline) {
                newlines++;
                lexer->mark_end(lexer);
            }
        }
        if (newlines > 0 && valid_symbols[FILE_START])
            state->directives_done = true;
        lexer->result_symbol = COMMENT_NEWLINE;
        return true;
    }

    if (valid_symbols[ERROR_SENTINEL]) {
        if (state->in_heredoc) {
            return scan_content(state, lexer, valid_symbols);
        }
        if (scan_comment(state, lexer, valid_symbols, 0))
            return true;
        return scan_marker(state, lexer);
    }

    // A `$` that opens no expansion: `"^a$"`, `$$`, `$1`.
    if (valid_symbols[LITERAL_DOLLAR] && lexer->lookahead == '$') {
        lexer->advance(lexer, false);
        if (lexer->lookahead == '{' || lexer->lookahead == '_' ||
            (lexer->lookahead < 128 && is_ascii_alpha(lexer->lookahead))) {
            return false;
        }
        lexer->result_symbol = LITERAL_DOLLAR;
        return true;
    }

    // The blanks before an expansion in a path that runs to the end of the line.
    if (valid_symbols[SPACED_EXPANSION_SEPARATOR] && (lexer->lookahead == ' ' || lexer->lookahead == '\t')) {
        while (lexer->lookahead == ' ' || lexer->lookahead == '\t') {
            lexer->advance(lexer, false);
        }
        if (lexer->lookahead == '$') {
            lexer->result_symbol = SPACED_EXPANSION_SEPARATOR;
            return true;
        }
        if (!lexer->eof(lexer)) {
            return false;
        }
    }

    // The blanks between two words. At the end of a line there is no second word, so they are left as space.
    if (valid_symbols[WORD_SEPARATOR] && (lexer->lookahead == ' ' || lexer->lookahead == '\t')) {
        while (lexer->lookahead == ' ' || lexer->lookahead == '\t') {
            lexer->advance(lexer, false);
        }
        while (lexer->lookahead == '\r') {
            lexer->advance(lexer, false);
        }
        if (lexer->eof(lexer)) {
            lexer->result_symbol = EOF_INSTRUCTION_END;
            return valid_symbols[EOF_INSTRUCTION_END] && state->length == 0;
        }
        if (lexer->lookahead == '\n') {
            // A heredoc body starts here; otherwise the newline ends the instruction.
            if (!valid_symbols[HEREDOC_NL] || state->length == 0) {
                return false;
            }
            lexer->advance(lexer, false);
            lexer->result_symbol = HEREDOC_NL;
            return true;
        }
        lexer->result_symbol = WORD_SEPARATOR;
        return true;
    }

    bool in_body = valid_symbols[HEREDOC_LINE] || valid_symbols[HEREDOC_END];
    uint32_t blanks = 0;
    if (state->backtick && !in_body) {
        bool handled;
        uint32_t result = scan_backtick_file(state, lexer, valid_symbols, &handled);
        if (handled)
            return result;
        blanks = result;
    }
    if (!in_body && valid_symbols[COMMENT]) {
        if (scan_comment(state, lexer, valid_symbols, blanks))
            return true;
        // It stopped at a `#` in the middle of a line, which is text.
        if (lexer->lookahead == '#')
            return false;
    }

    // The last instruction of a file may end at EOF instead of a linebreak.
    if (valid_symbols[EOF_INSTRUCTION_END] && !state->in_heredoc &&
        state->length == 0 && lexer->eof(lexer)) {
        lexer->result_symbol = EOF_INSTRUCTION_END;
        return true;
    }

    // So may a continuation with nothing behind it.
    if (valid_symbols[EOF_INSTRUCTION_END] && !state->in_heredoc && state->length == 0 &&
        lexer->lookahead == (state->backtick ? '`' : '\\')) {
        lexer->mark_end(lexer);
        lexer->advance(lexer, false);
        bool has_newline = false;
        while (lexer->lookahead == ' ' || lexer->lookahead == '\t' || lexer->lookahead == '\r' ||
               lexer->lookahead == '\n') {
            has_newline = has_newline || lexer->lookahead == '\n';
            lexer->advance(lexer, false);
        }
        if (!lexer->eof(lexer)) {
            return false;
        }
        // With a newline the continuation is a token of its own behind an empty end; without one it is the end.
        if (!has_newline) {
            lexer->mark_end(lexer);
        }
        lexer->result_symbol = EOF_INSTRUCTION_END;
        return true;
    }

    // HEREDOC_NL only matches a linebreak if there are open heredocs. This is
    // necessary to avoid a conflict in the grammar since a normal line break
    // could either be the start of a heredoc or the end of an instruction.
    if (valid_symbols[HEREDOC_NL]) {
        if (state->length > 0 && lexer->lookahead == '\n') {
            lexer->result_symbol = HEREDOC_NL;
            lexer->advance(lexer, false);
            return true;
        }
    }

    if (valid_symbols[HEREDOC_MARKER]) {
        return scan_marker(state, lexer);
    }

    if (valid_symbols[HEREDOC_LINE] || valid_symbols[HEREDOC_END]) {
        return scan_content(state, lexer, valid_symbols);
    }

    return false;
}
