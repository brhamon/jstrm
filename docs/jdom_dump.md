# jdom_dump

`jdom_dump` reads JSON, parses it with [jdom](jdom.md), and writes each
document back out as JSON, one per line. You can use it to check, reformat, or
normalize JSON, or to see what jdom makes of an input. `make` builds it (as
`out/make/debug/jdom_dump`), and so does CMake, on Windows as well.

The examples use a POSIX shell, with `jdom_dump` on the `PATH`. On Windows, put the JSON in a file and pass
its name, or redirect it with `<`. Command Prompt passes single quotes
through as text, and Windows PowerShell 5.1 re-encodes piped text (see
[Windows](../README.md#windows)). Input and output are bytes on every
platform: CRLF input works, and output uses LF unless you give `-w crlf`.

## Usage

```
jdom_dump [-p] [-i indent] [-a] [-w option,...] [-q] [-b bufsize] [-x flag,...]
          [-c depth] [FILE|-]
```

It reads `FILE`, or standard input if you give `-` or no file. It handles only
one file per run. Options come before the file name.

| Option | Effect |
|---|---|
| `-p` | pretty-print: one element or member per line, indented by 2 spaces |
| `-i N` | like `-p`, indented by `N` spaces (1-8), or by tabs with `-i t`; `-i 0` is compact |
| `-a` | ASCII output: write every non-ASCII character as a `\uXXXX` escape |
| `-w options` | writer options, comma-separated (see [Writer options](#writer-options--w)) |
| `-q` | quiet: parse only, with no output; useful as a validator |
| `-b N` | read the input `N` bytes at a time (default 4096) |
| `-x flags` | parser flags, comma-separated (see [Flags](#flags--x)) |
| `-c depth` | write a clone of each document that keeps only `depth` container levels |

## Exit status

- `0`: the input parsed.
- `1`: there was a parse error, or a write failed.
- `2`: there was a usage error, such as an unknown option or flag, or a file
  that can't be opened.

Errors go to standard error, giving the error code, byte offset, line, column,
and message:

```
$ echo '[1,' | jdom_dump -q
error 7 at offset 4 (line 2, column 1): unexpected end of input
```

The error codes are listed in [jstrm.md](jstrm.md#error-codes) and
[jdom.md](jdom.md#errors).

Each document is written as soon as it is complete. So in a multi-document
input, the documents before an error are still written.

## Output

Output is strict JSON, written the same way as
[`jdom_write`](jdom.md#writing-json):

- Numbers keep their original significant digits: `2.50` becomes `2.5`.
- A double always stays recognizable as a double: `1e2` becomes `1e+02`.
- `NaN` and `Infinity` become `null`.
- Duplicate keys are kept unless a `dup-` flag says otherwise.

```
$ echo '{"name":"café","n":[1,2.50,1e2]}' | jdom_dump -a
{"name":"café","n":[1,2.5,1e+02]}
```

Without `-a`, the `é` is written as raw UTF-8.

## Writer options (`-w`)

`-w` takes names separated by commas, such as `-w sort-keys,shortest`, and
may be given more than once. They are the
[write options](jdom.md#write-options) of `jdom_write`.

| Option | Effect |
|---|---|
| `sort-keys` | write members in bytewise key order (duplicates keep their order) |
| `shortest` | write every double in the shortest form that reads back exactly, instead of with its original digits |
| `nonfinite-error` | fail on `NaN` and `Infinity` instead of writing `null` |
| `nonfinite-json5` | write `NaN`, `Infinity`, and `-Infinity` (JSON5, not strict JSON) |
| `escape-slash` | write `/` as `\/` |
| `escape-html` | write `<`, `>`, and `&` as `\u003c`, `\u003e`, and `\u0026` |
| `escape-js` | write U+2028 and U+2029 as `\u2028` and `\u2029` |
| `crlf` | end lines with `\r\n`, including the line after each document |

```
$ echo '{"b":0.10000000000000001,"a":"</x>"}' | jdom_dump -w sort-keys,shortest,escape-slash
{"a":"<\/x>","b":0.1}
```

## Flags (`-x`)

Without flags, the input must be exactly one RFC 8259 document. `-x` takes
names separated by commas, such as `-x jsonl,comments`, and may be given more
than once.

### Input format

| Flag | Effect |
|---|---|
| `multi` | accept any number of documents, such as concatenated JSON |
| `jsonl` | JSON Lines: one document per line |
| `recover` | JSON Lines, but skip bad lines and report how many were skipped |
| `comments` | allow `//` and `/* */` comments |
| `trailing-commas` | allow a comma after the last element or member |
| `nan-inf` | allow `NaN`, `Infinity`, and `-Infinity` |
| `json5-syntax` | allow the rest of JSON5: single quotes, unquoted keys, hex numbers, and so on |
| `strict-unicode` | treat invalid UTF-8 as an error instead of replacing it with U+FFFD |
| `jsonc` | shorthand for `comments,trailing-commas` |
| `json5` | all of JSON5 |

These are jstrm's flags; [jstrm.md](jstrm.md#flags) describes them in full.

### Duplicate keys

If you give more than one of these, the last one counts.

| Flag | Effect |
|---|---|
| `dup-keep-last` | keep every member (the default) |
| `dup-keep-first` | keep every member; this only affects lookups, so the output is the same as the default |
| `dup-last-wins` | keep one member per key, with the last value |
| `dup-first-wins` | keep one member per key, with the first value |
| `dup-error` | treat a duplicate key as an error |

See [Duplicate keys](jdom.md#duplicate-keys) in jdom.md.

## Examples

Format a file for reading:

```sh
jdom_dump -p config.json
```

Normalize a file so that it can be compared with `diff` (sorted keys, tab
indentation):

```sh
jdom_dump -i t -w sort-keys config.json > config.normalized.json
```

Validate a file without printing it, using only the exit status:

```sh
jdom_dump -q data.json && echo valid
```

Turn concatenated JSON into JSON Lines:

```
$ printf '[1] {"a":2}\n"x"' | jdom_dump -x multi
[1]
{"a":2}
"x"
```

Strip comments and trailing commas from a VS Code-style config:

```
$ printf '// cfg\n{"a":[1,2,],}' | jdom_dump -x jsonc
{"a":[1,2]}
```

Clean up a JSON Lines log, dropping the bad lines (the count goes to standard
error):

```
$ printf '{"ok":1}\n{"bad":}\n[2]\n' | jdom_dump -x recover
{"ok":1}
[2]
1 lines skipped
```

Reject duplicate keys (the offset is the colon after the repeated key):

```
$ echo '{"a":1,"a":2}' | jdom_dump -x dup-error
error 100 at offset 10 (line 1, column 11): duplicate object key
```

Keep one value per key:

```
$ echo '{"a":1,"b":2,"a":3}' | jdom_dump -x dup-last-wins
{"a":3,"b":2}
```

Preview the top of large or deeply nested documents. With `-c 2`, containers
more than two levels down become `null`, and standard error reports how many
were cut:

```
$ echo '{"a":{"b":{"c":1}},"d":[[1]]}' | jdom_dump -c 2
document 0: 2 containers truncated
{"a":{"b":null},"d":[null]}
```

Convert JSON5 to strict JSON:

```sh
jdom_dump -x json5 settings.json5 > settings.json
```

## Read size

`-b` doesn't change the results, because the parser gives the same output
however the input is split. It exists for testing: `make jsonts` runs
[JSONTestSuite](https://github.com/nst/JSONTestSuite) through `jdom_dump`
with `-b 1` as well as the default.
