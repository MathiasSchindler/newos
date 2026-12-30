# CMP

## NAME

cmp - compare two files byte by byte

## SYNOPSIS

```
cmp [-s] [-l] [-i SKIP1[:SKIP2]] [-n LIMIT] file1 file2
```

## DESCRIPTION

`cmp` compares FILE1 and FILE2 byte by byte. By default it reports the first
position where they differ. Exit status is 0 if identical, 1 if different,
or 2 for invalid arguments and I/O errors. A short read from a pipe does
not imply end of input.

## CURRENT CAPABILITIES

- Report first differing byte position and line number (default mode)
- Silent mode (exit code only) with `-s`
- List all differing byte positions with `-l`
- Skip a number of bytes at the start of each file with `-i`
- Limit comparison to N bytes with `-n`

## OPTIONS

- `-s` — stop at the first difference without printing it. The newos shell
  also implements `cmp -s FILE1 FILE2` as a builtin.
- `-l` — list all differing bytes: offset, FILE1 octal value, FILE2 octal value
- `-i SKIP1[:SKIP2]` — skip SKIP1 bytes of FILE1 and SKIP2 bytes of FILE2
  before comparing (SKIP2 defaults to SKIP1 if omitted)
- `-n LIMIT` — compare at most LIMIT bytes

## LIMITATIONS

- `-l` and `-s` cannot be combined.
- No verbose (`-v`) flag.
- No `--ignore-initial=SKIP1:SKIP2` long-option spelling or human-readable
  size suffixes are implemented.
- Diagnostics are intentionally compact; byte numbering and EOF messages may not
  exactly match GNU or BSD wording.

## EXAMPLES

```
cmp file1.bin file2.bin
cmp -s a.out b.out && echo "identical"
cmp -l image1.iso image2.iso | head
cmp -i 512 disk1.img disk2.img
```

## JSON Output

JSON mode limitation: full structured output for this tool is not implemented yet. Until a tool-specific event schema is added, callers should treat normal stdout as the documented text or binary output and use `--json` only where the implementation accepts it for shared usage and diagnostic events. See `json-output` for the common envelope and compatibility rules.

## SEE ALSO

diff, hexdump
