# GUNZIP

## NAME

gunzip - decompress gzip-compressed files

## SYNOPSIS

```
gunzip [-c] [-f] [-k] [file.gz ...]
```

## DESCRIPTION

`gunzip` expands gzip-compressed files and performs integrity checks while
decoding the stream.

## CURRENT CAPABILITIES

- read `.gz` files
- decode stored, fixed-Huffman and dynamic-Huffman DEFLATE blocks
- read concatenated gzip members, checking each header, CRC and stored size
- write to standard output with `-c`
- keep the compressed input with `-k`
- replace existing output when forced with `-f`
- decompress multiple archives in one invocation

## OPTIONS

- `-c` send decompressed data to standard output
- `-f` force overwrite behavior
- `-k` keep the input archive

## LIMITATIONS

- only gzip-formatted streams are accepted
- no archive listing or test-only modes are implemented
- unsupported or malformed deflate blocks are rejected explicitly rather than guessed around
- name/timestamp restoration controls and recursive operation are not implemented
- `zcat`/`gzcat` compatibility entry points are not provided yet

## EXAMPLES

```
gunzip logs.gz
gunzip -c logs.gz > logs.txt
gunzip -k backup.tar.gz
```

## JSON Output

JSON mode limitation: full structured output for this tool is not implemented yet. Until a tool-specific event schema is added, callers should treat normal stdout as the documented text or binary output and use `--json` only where the implementation accepts it for shared usage and diagnostic events. See `json-output` for the common envelope and compatibility rules.

## SEE ALSO

gzip, bzip2, bunzip2
