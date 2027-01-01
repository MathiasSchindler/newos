# SHASUM

## NAME

shasum - print or verify SHA-1, SHA-256 and SHA-512 checksums

## SYNOPSIS

```
shasum [-a 1|256|512] [-b|-t] [--tag] [-z] [FILE ...]
shasum -c [-qsw] [--strict] [-z] [MANIFEST ...]
```

## DESCRIPTION

`shasum` is a compatibility frontend to the same streaming digest routines
as `sha1sum`, `sha256sum` and `sha512sum`. With no file or with `-`, it
reads standard input. Options precede file names. Use `--` before names
that start with a dash.

SHA-1 is the default for compatibility. Prefer `-a 256` or `-a 512` for
new checksums. A checksum does not authenticate its source.

## OPTIONS

- `-a N`, `--algorithm=N` - select `1`, `256` or `512` for generation.
  Attached short options such as `-a256` are accepted.
- `-b`, `--binary` - mark each file with `*` rather than a space.
- `-t`, `--text` - use the default text marker. Both modes hash the
  original bytes without newline conversion.
- `--tag` - print `SHA256 (filename) = digest` or the equivalent for
  the selected algorithm.
- `-c`, `--check` - read manifests and verify files relative to the current
  working directory. As with macOS `shasum`, the digest length or BSD tag
  selects the algorithm on each line, even if `-a` is present.
- `-q`, `--quiet` - suppress successful verification lines.
- `-s`, `--status` - suppress verification results and use the exit status.
- `-w`, `--warn` - warn for each malformed entry rather than once per list.
- `--strict` - fail if any checksum entry is malformed. Without this option,
  malformed entries are warned about and skipped. A manifest with no
  recognized entries always fails.
- `-z`, `--zero` - newos extension: use NUL-delimited checksum records and
  literal file names for generation and checking.
- `-h`, `--help` - show usage.

Ordinary records contain the hexadecimal digest, one space, the mode
marker and the exact file name. A leading backslash indicates that newlines
and backslashes in the name are written as `\n` and `\\`. Blank lines and
lines beginning with `#` are ignored when checking.

## JSON Output

JSON mode limitation: `shasum` does not accept `--json`. Use the checksum
records described above, or `-c --status` to check a manifest silently.

## EXAMPLES

```
printf abc | shasum
shasum -a 256 image.bin archive.tar > checksums
shasum -c --strict checksums
shasum --tag -a512 image.bin
```

## LIMITS AND EXIT STATUS

This is a subset of the Perl `shasum` interface. Other SHA variants,
universal-newline and bit-string modes, and `--ignore-missing` are not
supported. Returns 0 on success and 1 for invalid usage, unreadable
input, a failed check or a write error.

## SEE ALSO

sha1sum, sha256sum, sha512sum
