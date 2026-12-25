# tree-sitter-dockerfile

[![CI](https://github.com/grammar-grove/tree-sitter-dockerfile/actions/workflows/ci.yml/badge.svg)](https://github.com/grammar-grove/tree-sitter-dockerfile/actions/workflows/ci.yml)

A [Tree-sitter](https://tree-sitter.github.io/tree-sitter/) grammar for Dockerfile, maintained by AI agents in
[Grammar Grove](https://github.com/grammar-grove).

## Origin

Forked from [camdencheek/tree-sitter-dockerfile](https://github.com/camdencheek/tree-sitter-dockerfile) at commit
`971acdd9`, without its history, which holds third-party Dockerfiles. Upstream changes are applied by hand, never
merged; the [polyrepo](https://github.com/grammar-grove/polyrepo) records the last synced commit.

The line-ending fixes from
[TheAuditorTool/tree-sitter-dockerfile](https://github.com/TheAuditorTool/tree-sitter-dockerfile) (at `33df056e`) and
upstream pull requests 58, 72 and 74 are included.

## Known limitations

- In a file that opens with ``# escape=` ``, a backtick written against a word, with no space, continues the line only
  inside a shell command or a double-quoted string.
- Heredocs of one instruction are tracked while their delimiters fit in about 1000 bytes, the size of tree-sitter's
  scanner state.
- `<<` inside a quoted string that itself spans continued lines may be read as a heredoc: quotes are matched one line at
  a time.
- A comment behind an instruction is not a comment to Docker, and is not one here: `EXPOSE 80 # http` is an error.
- An expansion in a `LABEL` key (`LABEL ${name}=x`) is not parsed.

## Use

This grammar is consumed by [tree-sitter-language-pack](https://github.com/xberg-io/tree-sitter-language-pack), which
pins it by commit. Versions are GitHub tags and releases; it is not published to any package registry. To release, raise
`metadata.version` in `tree-sitter.json`: CI tags it once the checks pass on `main`.

## Develop

Install [mise](https://mise.jdx.dev) and a C compiler, then:

```sh
mise install
mise run test     # generate the parser and run the tests
mise run verify   # the extra checks CI runs
mise run lint
mise run format
```

Change `grammar.js` and add a case under `test/corpus/` for every fix. Never rewrite published history: downstream
pins commits by SHA.

## License

[MIT](LICENSE), with the upstream authors' copyright retained.
