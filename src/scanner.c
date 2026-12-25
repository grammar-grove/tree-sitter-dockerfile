#include <ctype.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#include "tree_sitter/parser.h"

#define MAX_HEREDOCS 10
#define DEL_SPACE 512

typedef struct {
    bool in_heredoc;
    bool stripping_heredoc;
    // A comment line inside a continued instruction was just read: its newline does not end it.
    bool comment_newline;
    unsigned heredoc_count;
    char *heredocs[MAX_HEREDOCS];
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
};

void *tree_sitter_dockerfile_external_scanner_create() {
    scanner_state *state = malloc(sizeof(scanner_state));
    memset(state, 0, sizeof(scanner_state));
    return state;
}

void tree_sitter_dockerfile_external_scanner_destroy(void *payload) {
    if (!payload)
        return;

    scanner_state *state = payload;
    for (unsigned i = 0; i < MAX_HEREDOCS; i++) {
        if (state->heredocs[i]) {
            free(state->heredocs[i]);
        }
    }

    free(state);
}

unsigned tree_sitter_dockerfile_external_scanner_serialize(void *payload,
                                                           char *buffer) {
    scanner_state *state = payload;

    unsigned pos = 0;
    buffer[pos++] = state->in_heredoc;
    buffer[pos++] = state->stripping_heredoc;
    buffer[pos++] = state->comment_newline;

    for (unsigned i = 0; i < state->heredoc_count; i++) {
        // Add the ending null byte to the length since we'll have to copy it as
        // well.
        unsigned len = strlen(state->heredocs[i]) + 1;

        // If we run out of space, just drop the heredocs that don't fit.
        // We need at least len + 1 bytes space since we'll copy len bytes below
        // and later add a null byte at the end.
        if (pos + len + 1 > TREE_SITTER_SERIALIZATION_BUFFER_SIZE) {
            break;
        }

        memcpy(&buffer[pos], state->heredocs[i], len);
        pos += len;
    }

    // Add a null byte at the end to make it easy to detect.
    buffer[pos++] = 0;
    return pos;
}

void tree_sitter_dockerfile_external_scanner_deserialize(void *payload,
                                                         const char *buffer,
                                                         unsigned length) {
    scanner_state *state = payload;
    // Free all current heredocs to avoid leaking memory when we overwrite the
    // array later.
    for (unsigned i = 0; i < state->heredoc_count; i++) {
        free(state->heredocs[i]);
        state->heredocs[i] = NULL;
    }

    if (length == 0) {
        state->in_heredoc = false;
        state->stripping_heredoc = false;
        state->comment_newline = false;
        state->heredoc_count = 0;
    } else {
        unsigned pos = 0;
        state->in_heredoc = buffer[pos++];
        state->stripping_heredoc = buffer[pos++];
        state->comment_newline = buffer[pos++];

        unsigned heredoc_count = 0;
        for (unsigned i = 0; i < MAX_HEREDOCS; i++) {
            unsigned len = strlen(&buffer[pos]);

            // We found the ending null byte which means that we're done.
            if (len == 0)
                break;

            // Account for the ending null byte in strings (again).
            len++;
            char *heredoc = malloc(len);
            memcpy(heredoc, &buffer[pos], len);
            state->heredocs[i] = heredoc;
            heredoc_count++;

            pos += len;
        }

        state->heredoc_count = heredoc_count;
    }
}

static void skip_whitespace(TSLexer *lexer) {
    while (lexer->lookahead != '\0' && lexer->lookahead != '\n' &&
           iswspace(lexer->lookahead))
        lexer->advance(lexer, true);
}

static bool scan_marker(scanner_state *state, TSLexer *lexer) {
    skip_whitespace(lexer);

    if (lexer->lookahead != '<')
        return false;
    lexer->advance(lexer, false);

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

    // We copy the delimiter string to the heap here since we can't store our
    // stack-allocated string in our state (which is stored on the heap).
    char *del_copy = malloc(del_idx + 1);
    memcpy(del_copy, delimiter, del_idx + 1);

    if (state->heredoc_count == 0) {
        state->heredoc_count = 1;
        state->heredocs[0] = del_copy;
        state->stripping_heredoc = stripping;
    } else if (state->heredoc_count >= MAX_HEREDOCS) {
        free(del_copy);
    } else {
        state->heredocs[state->heredoc_count++] = del_copy;
    }

    lexer->result_symbol = HEREDOC_MARKER;
    return true;
}

static bool scan_content(scanner_state *state, TSLexer *lexer,
                         const bool *valid_symbols) {
    if (state->heredoc_count == 0) {
        state->in_heredoc = false;
        return false;
    }

    state->in_heredoc = true;

    // `<<-` strips leading tabs only.
    if (state->stripping_heredoc) {
        while (lexer->lookahead == '\t')
            lexer->advance(lexer, true);
    }

    if (valid_symbols[HEREDOC_END]) {
        unsigned delim_idx = 1;
        // Look for the current heredoc delimiter.
        while (state->heredocs[0][delim_idx] != '\0' &&
               lexer->lookahead != '\0' &&
               (char)lexer->lookahead == state->heredocs[0][delim_idx]) {
            lexer->advance(lexer, false);
            delim_idx++;
        }

        // The delimiter must be the whole line.
        if (state->heredocs[0][delim_idx] == '\0' &&
            (lexer->lookahead == '\n' || lexer->lookahead == '\r' || lexer->eof(lexer))) {
            lexer->result_symbol = HEREDOC_END;

            // Shift the first heredoc off the list.
            free(state->heredocs[0]);

            for (unsigned i = 1; i < state->heredoc_count; i++) {
                state->heredocs[i - 1] = state->heredocs[i];
            }
            state->heredocs[state->heredoc_count - 1] = NULL;
            state->heredoc_count--;

            if (state->heredoc_count > 0) {
                state->stripping_heredoc = state->heredocs[0][0] == '-';
            } else {
                state->in_heredoc = false;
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
static bool scan_comment(scanner_state *state, TSLexer *lexer, const bool *valid_symbols) {
    bool newline_skipped = false;
    uint32_t blanks = 0;
    // Where the instruction can end, a newline is its terminator and must not be skipped here.
    // Behind a heredoc marker the next newline starts the body.
    bool pending = state->heredoc_count > 0;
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

    while (lexer->lookahead != '\n' && !lexer->eof(lexer))
        lexer->advance(lexer, false);

    // The newline of a comment line never ends an instruction: one that is still open here was continued.
    state->comment_newline = line_start && !valid_symbols[ERROR_SENTINEL];
    lexer->result_symbol = COMMENT;
    return true;
}

bool tree_sitter_dockerfile_external_scanner_scan(void *payload, TSLexer *lexer,
                                                  const bool *valid_symbols) {
    scanner_state *state = payload;

    if (state->comment_newline && lexer->lookahead == '\n') {
        state->comment_newline = false;
        lexer->advance(lexer, false);
        lexer->mark_end(lexer);
        // Blank lines behind the comment do not end the instruction either.
        while (lexer->lookahead == ' ' || lexer->lookahead == '\t' || lexer->lookahead == '\r' ||
               lexer->lookahead == '\n') {
            bool newline = lexer->lookahead == '\n';
            lexer->advance(lexer, false);
            if (newline)
                lexer->mark_end(lexer);
        }
        lexer->result_symbol = COMMENT_NEWLINE;
        return true;
    }

    if (valid_symbols[ERROR_SENTINEL]) {
        if (state->in_heredoc) {
            return scan_content(state, lexer, valid_symbols);
        }
        if (scan_comment(state, lexer, valid_symbols))
            return true;
        return scan_marker(state, lexer);
    }

    // A `$` that opens no expansion: `"^a$"`, `$$`, `$1`.
    if (valid_symbols[LITERAL_DOLLAR] && lexer->lookahead == '$') {
        lexer->advance(lexer, false);
        if (lexer->lookahead == '{' || lexer->lookahead == '_' ||
            (lexer->lookahead < 128 && isalpha((int)lexer->lookahead))) {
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

    bool in_body = valid_symbols[HEREDOC_LINE] || valid_symbols[HEREDOC_END];
    if (!in_body && valid_symbols[COMMENT]) {
        if (scan_comment(state, lexer, valid_symbols))
            return true;
        // It stopped at a `#` in the middle of a line, which is text.
        if (lexer->lookahead == '#')
            return false;
    }

    // The last instruction of a file may end at EOF instead of a linebreak.
    if (valid_symbols[EOF_INSTRUCTION_END] && !state->in_heredoc &&
        state->heredoc_count == 0 && lexer->eof(lexer)) {
        lexer->result_symbol = EOF_INSTRUCTION_END;
        return true;
    }

    // So may a continuation with nothing behind it.
    if (valid_symbols[EOF_INSTRUCTION_END] && !state->in_heredoc && state->heredoc_count == 0 &&
        lexer->lookahead == '\\') {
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
        if (state->heredoc_count > 0 && lexer->lookahead == '\n') {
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
