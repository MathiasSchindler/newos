# GREP

## NAME

grep - search text for matching lines

## SYNOPSIS

```
grep [OPTIONS] PATTERN [FILE ...]
grep [OPTIONS] -e PATTERN [-e PATTERN ...] [FILE ...]
```

## DESCRIPTION

`grep` searches each FILE (or standard input) for lines matching PATTERN and
prints matching lines to standard output. PATTERN is a POSIX basic regular
expression by default; use `-E` for extended syntax.

With `-e`, all remaining operands are files. Multiple patterns, including
patterns separated by newlines, select a line if **any** pattern matches.
Case-sensitive nonempty literal sets without `-w` share a single search
automaton. `-o` and color output still select the leftmost, longest match.
`-v` inverts the combined result. A matching line contributes only once to
`-c`. Use `-e` or `--` when a pattern starts with a dash.

Lines can span input buffers. A final unterminated line is processed normally.
For short, case-sensitive nonempty literal patterns, plain `-q` can search
across buffers without retaining a whole line. It still checks the matching
line for NUL bytes before reporting success.
Overlapping or adjacent context ranges are merged, and `--` separates
disjoint groups. Before-context storage grows as lines are encountered.

## CURRENT CAPABILITIES

- BRE (basic) and ERE (extended with `-E`) regular expression matching
- Case-insensitive matching with `-i`
- Inverted matching with `-v`
- Recursive directory search with `-r`/`-R`
- Fixed-string matching with `-F`
- Whole-word matching with `-w`
- Print only matched portion with `-o`
- Before/after context lines with `-B`, `-A`, `-C`
- Line number output with `-n`
- Count-only output with `-c`
- Parallel per-file counting for explicit multi-file `-c` searches; set
	`NEWOS_GREP_WORKERS` to override the worker count (default maximum 4).
	Results remain in argument order. Other search modes remain serial.
- Quiet mode (exit code only) with `-q`
- List matching file names with `-l`
- Multiple patterns with `-e PATTERN`
- optional colored match highlighting with `--color=WHEN`

## OPTIONS

- `-n` — prefix each matching line with its line number
- `-i` — case-insensitive matching
- `-v` — invert match; print non-matching lines
- `-r`, `-R` — recurse into directories
- `-c` — print a count of matching lines per file
- `-q` — suppress normal output and stop at the first selected line
- `-l` — print the name of each matching file once and stop reading that file
- `-F` — treat PATTERN as a fixed string, not a regex
- `-E` — use extended regular expressions (ERE)
- `-o` — print nonempty, nonoverlapping matches, one per line. Empty matches
  can select a line but do not generate blank fragments.
- `-w` — use the project's Unicode word boundaries, including combining marks
  and apostrophes within words
- `-A N` — print N lines of context after each match
- `-B N` — print N lines of context before each match
- `-C N` — print N lines of context before and after each match
- `-e PATTERN` — specify an additional pattern
- `--color[=WHEN]` — highlight matches and prefixes using `auto`, `always`, or `never`

## EXIT STATUS

- `0` — a line was selected.
- `1` — no line was selected and no error occurred.
- `2` — invalid arguments or pattern, an input/output error, or a resource
  limit. With `-q`, a selected line takes precedence over earlier file errors.

## LIMITATIONS

- No support for Perl-compatible regular expressions (PCRE).
- No `-P` flag.
- This is a text search tool. A NUL byte in the input is reported as an error.
  For literal searches without line numbers, inversion or context, the
  scanner can skip complete lines that lack a possible match start. It
  still checks for NUL and retains partial lines across input buffers.
  For non-inverted `-c` and `-q` with nonempty case-sensitive literals of
  at most 256 bytes, the scanner needs only a bounded overlap, even for
  very long records. Multiple matches on one line still count only once.
- Patterns are limited to 64 KiB, including the normalized form of a BRE.
  Nesting is limited to 64 groups. Each regex search has a bounded work
  budget and at most 192 active backtracking frames. Repetition of individual
  characters is iterative.
- Context separators are `--` (standard) but no `--group-separator` option.

Color output follows the shared project behavior documented in `output-style`.

## EXAMPLES

```
grep "error" log.txt
grep -i "warning" *.log
grep -e warning -e error log.txt
grep -rn "TODO" src/
grep -v "^#" config.txt
grep -E "^[0-9]+" data.txt
grep -o "[0-9]\+" file.txt
```

## JSON Output

JSON mode limitation: full structured output for this tool is not implemented yet. Until a tool-specific event schema is added, callers should treat normal stdout as the documented text or binary output and use `--json` only where the implementation accepts it for shared usage and diagnostic events. See `json-output` for the common envelope and compatibility rules.

## SEE ALSO

sed, awk, find, ripgrep, rg, output-style
