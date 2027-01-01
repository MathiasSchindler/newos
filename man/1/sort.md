# SORT

## NAME

sort - sort text lines

## SYNOPSIS

```
sort [-bCcdfiMmnrsuV] [--normalize] [-o FILE] [-t CHAR] [-k FIELD[,FIELD]]... [file ...]
sort --human-numeric-sort [-bCcfmnrsu] [-o FILE] [-t CHAR]
  [-k FIELD[,FIELD]] [file ...]
sort -h
sort --help
```

## DESCRIPTION

The sort tool orders text lines lexically or numerically. It reads one or more
files, or standard input when no file is named or `-` is used. It supports
reverse order, deduplication, case-folding, dictionary filtering, sortedness
checks, month/version/human-size ordering, field-based keys, direct output to a
file, and memory-friendlier merge operation for already sorted inputs.

## CURRENT CAPABILITIES

- sort lines lexically by default
- sort numerically with `-n`, including values larger than machine-sized integers
- sort human-readable sizes with `--human-numeric-sort`
- sort month names with `-M` and version-like strings with `-V`
- reverse output or keep only unique lines with `-r` and `-u`
- ignore leading blanks with `-b`, ASCII case with `-f`, non-dictionary
  characters with `-d`, and non-printing bytes with `-i`
- preserve input order for equal keys with `-s`
- compare canonically equivalent Latin-1 and Hangul text with `--normalize`
- use blank-separated fields, or a custom field separator and key range
- merge already sorted input sets with `-m` using streaming input
- check whether input is already sorted with `-c` or quiet `-C`
- write output directly to a chosen file with `-o FILE`
- read from one or more files or standard input
- print the usage line with `-h` or `--help`

## OPTIONS

| Flag | Description |
|------|-------------|
| `-b` | Ignore leading blanks in comparisons. |
| `-c` | Check whether input is sorted; exit non-zero on the first disorder. |
| `-C` | Like `-c`, but stay quiet unless a read error occurs. |
| `-d` | Compare only ASCII letters, digits, spaces, and tabs. |
| `-f` | Fold ASCII lower/upper case together during comparisons. |
| `-i` | Ignore non-printing ASCII bytes during comparisons. |
| `-M` | Compare the first three non-blank letters as month names. |
| `-m` | Merge sorted inputs into sorted output. |
| `-n` | Compare according to numeric value. |
| `-r` | Reverse the sort order. |
| `-s`, `--stable` | Preserve input order for equal keys. |
| `-u` | Keep the first input line for each distinct comparison key. |
| `-V` | Compare embedded digit runs as version numbers. |
| `-o FILE` | Write the sorted result to FILE instead of standard output. |
| `-t CHAR` | Use `CHAR` as the field separator. |
| `-k FIELD[,FIELD]` | Sort by a 1-based field range. Repeat to add secondary keys. |
| `--dictionary-order` | Long form of `-d`. |
| `--human-numeric-sort` | Compare scaled values such as `950`, `1K`, `1.5M`, or `2GiB`. |
| `--ignore-nonprinting` | Long form of `-i`. |
| `--month-sort` | Long form of `-M`. |
| `--normalize` | Compare text after compact canonical decomposition; combine with `-f` for folded comparison. |
| `--version-sort` | Long form of `-V`. |
| `-h`, `--help` | Print a short usage line. |

Without `-t`, fields are runs of non-blank text separated by spaces or tabs.
With `-t`, every instance of `CHAR` separates fields. `-k2` extends from field
2 through the end of the line; `-k2,2` selects just field 2. Keys are compared
in argument order using the global comparison options. Missing fields are
empty. Overflowing, zero, or descending key ranges are rejected.

Numeric comparisons use the decimal prefix after optional leading blanks and
an optional sign. The prefix may contain a fractional part. Remaining text is
ignored. A missing numeric prefix compares as zero. Thus `2`, `02.0` and
`+2 items` have the same numeric value.

Human-size comparisons accept the same numeric prefix followed by optional
binary scale suffixes `K`, `M`, `G`, `T`, `P`, or `E`, with optional `i` and `B`
suffix letters. Scaling is exact even for very large or fractional sizes.
Version comparisons compare digit runs by numeric value, so
`file-2` sorts before `file-10`. Month comparisons recognize English month names
by their first three letters after leading blanks. Unrecognized months sort
before January.

When all numeric keys compare equal, `-n` compares the full original lines
bytewise as a last resort. `-r` reverses that comparison as well. `-s` and
`-u` disable the last resort. Other modes retain input order for equal keys.
The same comparison applies to `-m`, `-c`, and `-C`. With `-u`, checks also
reject equal adjacent keys. A final line without a newline is included and
terminated on output.

## EXIT STATUS

- `0` — successful sort, merge, or check.
- `1` — `-c` or `-C` found disorder or a disallowed duplicate.
- `2` — invalid arguments or an operational error. Check mode cannot be
  combined with `-m` or `-o`.

## LIMITATIONS

- Default comparisons are bytewise rather than locale-aware. `--normalize` handles canonical equivalence, not locale collation.
- Normal sorting targets a 24 MiB working budget per run, accounting for
  stored text, line descriptors, both ordering arrays and prepared keys.
  This is not a process memory limit: allocation rounding, worker arenas
  and a single oversized record can require more memory. Larger inputs
  spill to temporary files, keeping the final run in memory for the merge.
- Large numeric runs can use stable radix sorting when each prepared key
  fits in seven digits. Secondary keys are sorted before primary keys;
  adjacent identical field specifications are redundant. Longer keys retain
  exact decimal comparison.
- Large text runs can be partitioned by their cached byte prefixes. Equal
  prefixes still require the full comparison, including secondary fields.
  Plain records can skip a prefix shared by every line in a chunk; the
  original prefixes are restored before merging independently sorted chunks.
- With one or two numeric keys, `-n` packs integer prefixes of magnitude
  below one billion into a single sortable value. With `-u`, a bounded table
  filters exact duplicates during input. Collisions leave deduplication to the
  final stable pass. Nonzero fractions, larger magnitudes and spill merges
  use full comparison keys.
- `--normalize` copies ASCII spans directly and reorders combining marks
  within their Unicode sequences; mixed keys need not be decoded in full
  into an intermediate code-point array.
- Temporary runs are merged eight at a time, using additional passes when
  necessary. `-m` expects already sorted inputs and opens the supplied files
  together. With `-o`, a merge stages output in a temporary file before
  opening the destination, including when an input aliases that destination.
- No `--parallel` command-line mode or locale collation is implemented. Large in-memory chunks may be sorted with the project task pool, using `NEWOS_SORT_WORKERS` as a debugging and benchmark knob; small chunks run inline without creating a pool.

## EXAMPLES

```
sort names.txt
sort -n scores.txt
sort --human-numeric-sort sizes.txt
sort -c already.sorted
sort -f names.txt
sort --normalize -u names.txt
sort -d dictionary.txt
sort -M months.txt
sort -V releases.txt
sort -u words.txt
sort large-input.txt > sorted.txt
sort -t : -k 3,3 /etc/passwd
sort -n -t : -k 3,3 /etc/passwd
sort -t : -k 1,1 -k 3,3 records.txt
sort -m part1.sorted part2.sorted
sort -o final.txt input.txt
```

## JSON Output

JSON mode limitation: full structured output for this tool is not implemented yet. Until a tool-specific event schema is added, callers should treat normal stdout as the documented text or binary output and use `--json` only where the implementation accepts it for shared usage and diagnostic events. See `json-output` for the common envelope and compatibility rules.

## SEE ALSO

cut, uniq, wc
