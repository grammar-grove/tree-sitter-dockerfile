module.exports = grammar({
  name: "dockerfile",

  extras: ($) => [/\s+/, $.line_continuation, $.comment, $._comment_newline],
  externals: ($) => [
    $.heredoc_marker,
    $.heredoc_line,
    $.heredoc_end,
    $.heredoc_nl,
    $.error_sentinel,
    $._eof_instruction_end,
    $.comment,
    $._comment_newline,
    $._literal_dollar,
    $._spaced_expansion_separator,
    $._file_start,
    // Matched by their rules below, and by the scanner in a file that escapes with a backtick.
    $.line_continuation,
    $.required_line_continuation,
    $._backtick_shell_text,
    $._literal_backslash,
    $._backtick_escape,
    $._word_separator,
  ],

  rules: {
    // The start mark is never there; it tells the scanner that the parser directives may still come.
    source_file: ($) => seq(optional($._file_start), repeat(seq($._instruction, choice("\n", $._eof_instruction_end)))),

    _instruction: ($) =>
      choice(
        $.from_instruction,
        $.run_instruction,
        $.cmd_instruction,
        $.label_instruction,
        $.expose_instruction,
        $.env_instruction,
        $.add_instruction,
        $.copy_instruction,
        $.entrypoint_instruction,
        $.volume_instruction,
        $.user_instruction,
        $.workdir_instruction,
        $.arg_instruction,
        $.onbuild_instruction,
        $.stopsignal_instruction,
        $.healthcheck_instruction,
        $.shell_instruction,
        $.maintainer_instruction,
        $.cross_build_instruction,
      ),

    from_instruction: ($) =>
      seq(
        alias(/[fF][rR][oO][mM]/, "FROM"),
        optional($.param),
        $.image_spec,
        optional(seq(alias(/[aA][sS]/, "AS"), field("as", $.image_alias))),
      ),

    run_instruction: ($) =>
      seq(
        alias(/[rR][uU][nN]/, "RUN"),
        repeat(choice($.param, $.mount_param)),
        optional(alias(token(/--[ \t]+/), "--")),
        choice($.json_string_array, $.shell_command),
        repeat($.heredoc_block),
      ),

    cmd_instruction: ($) => seq(alias(/[cC][mM][dD]/, "CMD"), choice($.json_string_array, $.shell_command)),

    label_instruction: ($) =>
      seq(
        alias(/[lL][aA][bB][eE][lL]/, "LABEL"),
        choice(repeat1($.label_pair), alias($._spaced_label_pair, $.label_pair)),
      ),

    expose_instruction: ($) =>
      seq(
        alias(/[eE][xX][pP][oO][sS][eE]/, "EXPOSE"),
        repeat1(
          choice(
            seq($.expose_port, optional(seq($._port_range_end, optional(token.immediate(/\/[a-zA-Z]+/))))),
            seq($.expansion, optional($._port_range_end), optional(token.immediate(/\/[a-zA-Z]+/))),
          ),
        ),
      ),

    _port_range_end: ($) => seq(token.immediate("-"), choice($._immediate_expansion, token.immediate(/\d+/))),

    env_instruction: ($) =>
      seq(alias(/[eE][nN][vV]/, "ENV"), choice(repeat1($.env_pair), alias($._spaced_env_pair, $.env_pair))),

    add_instruction: ($) =>
      seq(
        alias(/[aA][dD][dD]/, "ADD"),
        repeat($.param),
        repeat1(seq(alias($.path_with_heredoc, $.path), $._separator)),
        alias($.path_with_heredoc, $.path),
        repeat($.heredoc_block),
      ),

    copy_instruction: ($) =>
      seq(
        alias(/[cC][oO][pP][yY]/, "COPY"),
        repeat($.param),
        repeat1(seq(alias($.path_with_heredoc, $.path), $._separator)),
        alias($.path_with_heredoc, $.path),
        repeat($.heredoc_block),
      ),

    entrypoint_instruction: ($) =>
      seq(
        alias(/[eE][nN][tT][rR][yY][pP][oO][iI][nN][tT]/, "ENTRYPOINT"),
        choice($.json_string_array, $.shell_command),
      ),

    volume_instruction: ($) =>
      seq(
        alias(/[vV][oO][lL][uU][mM][eE]/, "VOLUME"),
        choice($.json_string_array, seq($.path, repeat(seq($._separator, $.path)))),
      ),

    user_instruction: ($) =>
      seq(
        alias(/[uU][sS][eE][rR]/, "USER"),
        field("user", alias($._user_name_or_group, $.unquoted_string)),
        optional(seq(token.immediate(":"), field("group", alias($._immediate_user_name_or_group, $.unquoted_string)))),
      ),

    _user_name_or_group: ($) =>
      seq(choice(/([a-zA-Z][-A-Za-z0-9_]*|[0-9]+)/, $.expansion), repeat($._immediate_user_name_or_group_fragment)),

    // same as _user_name_or_group but sticks to previous token
    _immediate_user_name_or_group: ($) => repeat1($._immediate_user_name_or_group_fragment),

    _immediate_user_name_or_group_fragment: ($) =>
      choice(token.immediate(/([a-zA-Z][-a-zA-Z0-9_]*|[0-9]+)/), $._immediate_expansion, $._literal_dollar),

    workdir_instruction: ($) => seq(alias(/[wW][oO][rR][kK][dD][iI][rR]/, "WORKDIR"), alias($._spaced_path, $.path)),

    // WORKDIR takes the rest of the line, spaces included.
    _spaced_path: ($) =>
      seq(
        choice(/[^-\s\$<]/, /<[^<]/, $.expansion, $._literal_backslash),
        repeat(
          choice(
            token.immediate(/[^\s\$]+/),
            token.immediate(/[ \t]+[^\s\$\\]+/),
            $._immediate_expansion,
            $._literal_dollar,
            $._literal_backslash,
            seq($._spaced_expansion_separator, choice($._immediate_expansion, $._literal_dollar)),
          ),
        ),
      ),

    arg_instruction: ($) => seq(alias(/[aA][rR][gG]/, "ARG"), repeat1($._arg)),

    _arg: ($) =>
      prec.right(
        seq(
          field("name", alias(/[a-zA-Z0-9_]+/, $.unquoted_string)),
          optional(seq(token.immediate("="), optional(field("default", $._value)))),
        ),
      ),

    _value: ($) =>
      choice(
        $.double_quoted_string,
        $.single_quoted_string,
        $.unquoted_string,
        alias($._quoted_word, $.unquoted_string),
      ),

    // A word that starts with a quoted part and goes on: `"${PATH}:"/opt/bin`.
    _quoted_word: ($) => seq(choice($.double_quoted_string, $.single_quoted_string), repeat1($._word_part)),

    onbuild_instruction: ($) => seq(alias(/[oO][nN][bB][uU][iI][lL][dD]/, "ONBUILD"), $._instruction),

    stopsignal_instruction: ($) =>
      seq(alias(/[sS][tT][oO][pP][sS][iI][gG][nN][aA][lL]/, "STOPSIGNAL"), $._stopsignal_value),

    _stopsignal_value: ($) =>
      seq(
        choice(/[A-Za-z0-9+\-]+/, $.expansion),
        repeat(choice(token.immediate(/[A-Za-z0-9+\-]+/), $._immediate_expansion)),
      ),

    healthcheck_instruction: ($) =>
      seq(
        alias(/[hH][eE][aA][lL][tT][hH][cC][hH][eE][cC][kK]/, "HEALTHCHECK"),
        choice("NONE", seq(repeat($.param), $.cmd_instruction)),
      ),

    shell_instruction: ($) => seq(alias(/[sS][hH][eE][lL][lL]/, "SHELL"), $.json_string_array),

    maintainer_instruction: () => seq(alias(/[mM][aA][iI][nN][tT][aA][iI][nN][eE][rR]/, "MAINTAINER"), /.*/),

    cross_build_instruction: () =>
      seq(alias(/[cC][rR][oO][sS][sS]_[bB][uU][iI][lL][dD][a-zA-Z_]*/, "CROSS_BUILD"), /.*/),

    heredoc_block: ($) =>
      seq(
        // A heredoc block starts with a line break after the instruction it
        // belongs to. The herdoc_nl token is a special token that only matches
        // \n if there's at least one open heredoc to avoid conflicts.
        // We also alias this token to hide it from the output like all other
        // whitespace.
        alias($.heredoc_nl, "_heredoc_nl"),
        repeat(seq($.heredoc_line, "\n")),
        $.heredoc_end,
      ),

    path: ($) =>
      seq(
        choice(
          /[^-\s\$<]/, // cannot start with a '-' to avoid conflicts with params
          /<[^<]/, // cannot start with a '<<' to avoid conflicts with heredocs (a single < is fine, though)
          $.expansion,
          $._literal_backslash,
        ),
        repeat(choice(token.immediate(/[^\s\$]+/), $._immediate_expansion, $._literal_dollar)),
      ),

    path_with_heredoc: ($) =>
      choice(
        $.heredoc_marker,
        seq(
          choice(
            /[^-\s\$<]/, // cannot start with a '-' to avoid conflicts with params
            /<[^-\s\$<]/,
            $.expansion,
            $._literal_backslash,
          ),
          repeat(choice(token.immediate(/[^\s\$]+/), $._immediate_expansion, $._literal_dollar)),
        ),
      ),

    expansion: ($) => seq("$", $._expansion_body),

    // we have 2 rules b/c aliases don't work as expected on seq() directly
    _immediate_expansion: ($) => alias($._imm_expansion, $.expansion),
    _imm_expansion: ($) => seq(token.immediate("$"), $._expansion_body),

    _expansion_body: ($) => choice($.variable, seq(token.immediate("{"), $._braced, token.immediate("}"))),

    // `${name}`, `${name:-word}` and the other shell operators; anything else is kept whole.
    _braced: ($) =>
      choice(
        seq(
          $.variable,
          optional(
            seq(
              token.immediate(/:?[-+?=]|##?|%%?|\/\/?|[:\[^,@]/),
              repeat(choice(token.immediate(/[^\}\$]+/), $._immediate_expansion, token.immediate("$"))),
            ),
          ),
        ),
        alias(token.immediate(/[^a-zA-Z_\}\$][^\}]*/), $.variable),
      ),

    variable: () => token.immediate(/[a-zA-Z_][a-zA-Z0-9_]*/),

    env_pair: ($) => seq(field("name", $._env_key), token.immediate("="), optional(field("value", $._value))),

    _spaced_env_pair: ($) =>
      seq(
        field("name", $._env_key),
        $._separator,
        field("value", choice($._value, alias($._spaced_env_value, $.unquoted_string))),
      ),

    _spaced_env_value: ($) => seq($._value, repeat1(seq($._separator, $._value))),

    // Whitespace between words, possibly on both sides of a line continuation.
    // The scanner matches it: blanks that only end a line separate nothing.
    _separator: ($) => prec.right(repeat1($._word_separator)),

    _env_key: ($) => alias(/[a-zA-Z_][a-zA-Z0-9_]*/, $.unquoted_string),

    expose_port: () =>
      seq(
        /\d+(-\d+)?/,
        optional(
          choice(
            "/tcp",
            "/udp",
            "/sctp",
            alias(token.immediate(/\/([tT][cC][pP]|[uU][dD][pP]|[sS][cC][tT][pP])/), "/proto"),
          ),
        ),
      ),

    label_pair: ($) =>
      prec.right(
        seq(
          field("key", choice(alias($._label_key, $.unquoted_string), $.double_quoted_string, $.single_quoted_string)),
          token.immediate("="),
          optional(field("value", $._value)),
        ),
      ),

    _spaced_label_pair: ($) =>
      seq(
        field("key", alias($._label_key, $.unquoted_string)),
        $._separator,
        field("value", choice($._value, alias($._spaced_env_value, $.unquoted_string))),
      ),

    _label_key: () => /[^\s="'\\$]+/,

    image_spec: ($) =>
      seq(
        field("name", $.image_name),
        seq(field("tag", optional($.image_tag)), field("digest", optional($.image_digest))),
      ),

    image_name: ($) =>
      seq(choice(/[^@:\s\$-]/, $.expansion), repeat(choice(token.immediate(/[^@:\s\$]+/), $._immediate_expansion))),

    image_tag: ($) =>
      seq(
        token.immediate(":"),
        repeat1(choice(token.immediate(/[^@\s\$]+/), $._immediate_expansion, $._literal_dollar)),
      ),

    image_digest: ($) =>
      seq(token.immediate("@"), repeat1(choice(token.immediate(/[a-zA-Z0-9:]+/), $._immediate_expansion))),

    // Generic parsing of options passed right after an instruction name.
    param: () =>
      seq(
        "--",
        field("name", token.immediate(/[a-z][-a-z]*/)),
        optional(seq(token.immediate("="), field("value", token.immediate(/[^\s]+/)))),
      ),

    // Specific parsing of the --mount option e.g.
    //
    //   --mount=type=cache,target=/root/.cache/go-build
    //
    mount_param: ($) =>
      seq(
        "--",
        field("name", token.immediate("mount")),
        token.immediate("="),
        field("value", seq($.mount_param_param, repeat(seq(token.immediate(","), $.mount_param_param)))),
      ),

    mount_param_param: () =>
      seq(token.immediate(/[^\s=,]+/), optional(seq(token.immediate("="), token.immediate(/[^\s=,]+/)))),

    image_alias: ($) =>
      seq(
        choice(/[-a-zA-Z0-9_][-a-zA-Z0-9_.]*/, $.expansion),
        repeat(choice(token.immediate(/[-a-zA-Z0-9_.]+/), $._immediate_expansion)),
      ),

    shell_command: ($) =>
      seq($.shell_fragment, repeat(seq(alias($.required_line_continuation, $.line_continuation), $.shell_fragment))),

    shell_fragment: ($) =>
      repeat1(
        choice(
          // A shell fragment is broken into the same tokens as other
          // constructs because the lexer prefers the longer tokens
          // when it has a choice. The example below shows the tokenization
          // of the --mount parameter.
          //
          //   RUN --mount=foo=bar,baz=42 ls --all
          //       ^^     ^   ^   ^   ^
          //         ^^^^^ ^^^ ^^^ ^^^ ^^
          //       |--------param-------|
          //                              |--shell_command--|
          //
          seq($.heredoc_marker, /[ \t]*/),
          $._backtick_shell_text,
          /[,=-]/,
          // Plain text. As in Docker, `<<` opens a heredoc only at the start of a word, after
          // optional digits, so `$((1<<2))` stays text.
          /[^\\\[\n#\s,=\-"'<]([^\\\n<"']|[^\\\n<"'\s0-9][0-9]*<+)*/,
          // Quoted text, in which `<<` opens nothing; the second form is an unpaired quote.
          /("[^"\\\n]*"|'[^'\\\n]*')[^\\\n<"']*/,
          /["'][^\\\n<"']*/,
          // A `[` that cannot open an exec-form array: `[ -f x ]`, `[[ ... ]]`, `[ "$a" = b ]`.
          /\[\[?[ \t]*([^\]\[" \t\n\\<]|"([^"\\\n]|\\.)*"[ \t]*[^,\] \t\n])[^\\\n<"']*/,
          // A here-string, and `<<` with no word behind it.
          /<<<+/,
          /<<-?[ \t]+/,
          /\\[^\r\n]/,
          /<[^<]/,
        ),
      ),

    // Empty lines behind a continuation belong to it.
    line_continuation: () => /\\[ \t]*\r*\n([ \t]*\r*\n)*/,
    required_line_continuation: () => token(prec(1, /\\[ \t]*\r*\n([ \t]*\r*\n)*/)),

    json_string_array: ($) => seq("[", optional(seq($.json_string, repeat(seq(",", $.json_string)))), "]"),

    // Note that JSON strings are different from the other double-quoted
    // strings. They don't support $-expansions.
    // Convenient reference: https://www.json.org/
    json_string: ($) =>
      seq('"', repeat(choice(token.immediate(/[^"\\]+/), alias($.json_escape_sequence, $.escape_sequence))), '"'),

    json_escape_sequence: () => token.immediate(/\\(?:["\\/bfnrt]|u[0-9A-Fa-f]{4})/),

    double_quoted_string: ($) =>
      seq(
        '"',
        repeat(
          choice(
            token.immediate(/[^"\n\\\$`]+/),
            token.immediate("`"),
            alias($.double_quoted_escape_sequence, $.escape_sequence),
            alias($._backtick_escape, $.escape_sequence),
            "\\",
            $._literal_backslash,
            $._immediate_expansion,
            $._literal_dollar,
          ),
        ),
        '"',
      ),

    // same as double_quoted_string but without $-expansions:
    single_quoted_string: ($) =>
      seq(
        "'",
        repeat(choice(token.immediate(/[^'\n\\]+/), alias($.single_quoted_escape_sequence, $.escape_sequence), "\\")),
        "'",
      ),

    unquoted_string: ($) => prec.right(seq(choice($._word_chunk, $._immediate_expansion), repeat($._word_part))),

    _word_chunk: ($) =>
      choice(
        token.immediate(/[^\s\n\"'\\\$]+/),
        token.immediate("\\ "),
        token.immediate(/\\[^\s]/),
        $._literal_dollar,
        $._literal_backslash,
      ),

    // Past its first part a word may hold quoted text: `a"b c"d`.
    _word_part: ($) => choice($._word_chunk, $._immediate_expansion, token.immediate(/"[^"\n]*"|'[^'\n]*'/)),

    double_quoted_escape_sequence: () => token.immediate(choice("\\\\", '\\"')),

    single_quoted_escape_sequence: () => token.immediate(choice("\\\\", "\\'")),
  },
});
