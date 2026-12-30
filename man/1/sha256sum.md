# SHA256SUM

## NAME

sha256sum - compute or verify SHA-256 checksums

## SYNOPSIS

```
sha256sum [-c] [-q] [-s] [-z] [FILE ...]
```

## DESCRIPTION

The sha256sum tool computes SHA-256 digests for files or standard input and can verify checksum manifests.

## CURRENT CAPABILITIES

- compute SHA-256 hashes for files or standard input
- verify checksum manifests with `-c`
- support quiet and status-only verification modes
- emit NUL-delimited records with `-z`

## OPTIONS

| Flag | Description |
|------|-------------|
| `-c`, `--check` | Read checksum lines from a file and verify them. |
| `-q`, `--quiet` | Suppress `OK` lines for verified files. |
| `-s`, `--status` | Produce no output; use the exit status only. |
| `-z`, `--zero` | End output lines with NUL instead of newline. |

## LIMITATIONS

- BSD-style `--tag` output is not implemented.
- Check-file parsing is focused on standard `sha256sum` lines; escaped
  filenames, binary/text mode markers, and GNU warning modes are limited.
- No recursive directory mode or automatic manifest discovery is provided.

## EXAMPLES

```
sha256sum image.tar
sha256sum -c checksums.sha256
```

## JSON Output

JSON mode limitation: full structured output for this tool is not implemented yet. Until a tool-specific event schema is added, callers should treat normal stdout as the documented text or binary output and use `--json` only where the implementation accepts it for shared usage and diagnostic events. See `json-output` for the common envelope and compatibility rules.

## SEE ALSO

md5sum, sha1sum, sha512sum, shasum
