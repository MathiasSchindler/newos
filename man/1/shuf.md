# SHUF

## NAME

shuf - shuffle lines or generate random permutations

## SYNOPSIS

```
shuf [-n COUNT] [-r] [-z] [-o FILE] [--random-source=FILE] [file]
shuf -e [-n COUNT] [-r] [-z] [-o FILE] [--random-source=FILE] [--] arg ...
shuf -i LO-HI [-n COUNT] [-r] [-z] [-o FILE] [--random-source=FILE]
```

## DESCRIPTION

shuf randomly permutes its input lines and writes the result to standard output. With `-e` it treats its command-line arguments as lines; with `-i` it generates numbers in a range.

## CURRENT CAPABILITIES

- shuffling lines from a file or standard input
- shuffling command-line arguments as lines (`-e`)
- generating a shuffled range of integers (`-i LO-HI`)
- limiting output to at most N items (`-n`)
- sampling with replacement (`-r`)
- NUL-delimited output (`-z`)
- writing output to a file (`-o`)
- drawing from an external random source (`--random-source`)

## OPTIONS

- `-n COUNT`, `--head-count=COUNT` — output at most COUNT records without
  replacement. With `-r`, request exactly COUNT draws.
- `-r`, `--repeat` — sample with replacement. Without `-n` this is finite:
  one draw per input item, not an endless stream.
- `-z` / `--zero-terminated` — use NUL instead of newline for both input
  and output. In newline mode, embedded NUL bytes are preserved.
- `-o FILE` / `--output FILE` — write to FILE after collecting input.
  The input and output may be the same file. Empty output truncates FILE.
- `--random-source=FILE` — read random bytes from FILE instead of the default source
- `-e`, `--echo` — treat operands as input records. Use `--` before
  operands that look like options.
- `-i LO-HI`, `--input-range=LO-HI` — signed 64-bit inclusive endpoints,
  e.g. `-i -5--1`. Small samples use storage proportional to the requested
  count, not the range. The entire signed 64-bit domain requires `-n`.

## RANDOM SOURCES

The default uses buffered platform random bytes. Bounded draws reject the
incomplete final bucket instead of reducing every value modulo the bound.
For repeatable results, supply the same byte stream and options. A short
seekable source cycles at EOF. An empty or exhausted non-seekable source
fails when bytes are needed. Repeatedly rejected draws also fail rather
than hanging or silently switching sources. The output order for a given
source can differ from older newos versions.

## LIMITATIONS

- input records are retained in memory, so maximum input size depends on available memory
- no support for reading from multiple files
- randomness comes from the project's available platform source and is not
  intended for cryptographic selection
- no weighted sampling or stable seeding compatibility with GNU coreutils is implemented

## EXIT STATUS

Zero on success, one on invalid options, unavailable randomness, allocation
or I/O errors, or a request for positive repeat draws from an empty input.

## EXAMPLES

- `shuf file.txt` — randomly permute lines
- `shuf -n 3 file.txt` — pick 3 random lines
- `shuf -i 1-100 -n 5` — pick 5 random numbers between 1 and 100
- `shuf -e alpha beta gamma` — shuffle three words

## JSON Output

JSON mode limitation: full structured output for this tool is not implemented yet. Until a tool-specific event schema is added, callers should treat normal stdout as the documented text or binary output and use `--json` only where the implementation accepts it for shared usage and diagnostic events. See `json-output` for the common envelope and compatibility rules.

## SEE ALSO

sort, awk, seq
