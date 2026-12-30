# BASE64

## NAME

base64 - encode or decode RFC 4648 base64 data

## SYNOPSIS

```
base64 [-d] [--strict] [-w COLS] [FILE]
```

## DESCRIPTION

`base64` encodes FILE, or standard input if FILE is omitted or `-`, using the
RFC 4648 section 4 alphabet (`+` and `/`) and `=` padding. By default it wraps
at 76 columns and ends each nonempty line with a newline. Use `--strict` or
`-w 0` for an unbroken encoding with no trailing newline.

Decoding requires complete four-character groups with padding where needed.
Padding ends the stream. By default the decoder ignores ASCII whitespace and
accepts nonzero unused pad bits. It rejects other non-alphabet bytes, including
the base64url characters `-` and `_`. With `--strict`, it also rejects whitespace
and nonzero pad bits.

The command streams its output. On a short input read, the encoder writes
complete groups without waiting for end of input. It retains up to two bytes
for the next read and adds padding only at end of input. If decoding fails,
a prefix may already have been written. Check the exit status before using
the result.

## OPTIONS

- `-d`, `--decode` - decode input.
- `--strict` - encode without line breaks or require canonical RFC 4648 input
  when decoding. Cannot be combined with a nonzero wrap width.
- `-w COLS`, `-wCOLS` - wrap encoded output after COLS columns (0 to 4096).
  Zero disables wrapping and the final newline.
- `-h`, `--help` - show usage.

## JSON Output

JSON mode limitation: `base64` does not implement `--json` because its primary output is encoded or
decoded byte data. Diagnostics and usage remain plain text.

## SEE ALSO

cat, hexdump, od
