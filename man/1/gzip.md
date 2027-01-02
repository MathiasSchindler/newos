# GZIP

## NAME

gzip - compress files in gzip format

## SYNOPSIS

```
gzip [-c] [-d] [-f] [-k] [-1 ... -9] [file ...]
```

## DESCRIPTION

`gzip` compresses one or more files using the project's built-in gzip/deflate
support. The encoder processes up to 65,535 bytes at a time, using LZ77
matches and Huffman codes or stored blocks for incompressible data. It
retains the last 32 KiB of history across blocks, including stored blocks.
`gzip -d` uses the same built-in streaming decoder as `gunzip`.

## CURRENT CAPABILITIES

- gzip compression of regular files and standard input
- decompression mode with `-d`
- write to standard output with `-c`
- keep the input file with `-k`
- overwrite output when forced with `-f`
- process multiple input files in one invocation

## OPTIONS

- `-c` write compressed or decompressed output to standard output
- `-d` decompress instead of compress
- `-1` through `-9` select compression effort (default `-6`). Some levels
  share a search strategy and may produce identical output.
- `-f` force output replacement
- `-k` keep the original input file

## LIMITATIONS

- only gzip streams are handled; this is not a general `.zip` extractor
- no recursive directory compression mode, test mode (`-t`), or listing mode (`-l`) is implemented
- directory trees usually need to be packed first with `tar`
- strategy tuning, rsyncable mode, and name/timestamp policy flags are not implemented
- `zcat`/`gzcat` compatibility entry points are not provided

## EXAMPLES

```
gzip file.txt
gzip -c file.txt > file.txt.gz
gzip -d archive.gz
tar -cf backup.tar src && gzip backup.tar
```

## JSON Output

JSON mode limitation: full structured output for this tool is not implemented yet. Until a tool-specific event schema is added, callers should treat normal stdout as the documented text or binary output and use `--json` only where the implementation accepts it for shared usage and diagnostic events. See `json-output` for the common envelope and compatibility rules.

## SEE ALSO

gunzip, bzip2, xz, tar
