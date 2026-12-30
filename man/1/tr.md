# TR

## NAME

tr - translate or delete characters

## SYNOPSIS

```
tr [-c] [-d] [-s] SET1 [SET2]
```

## DESCRIPTION

`tr` reads from standard input, applies character translation, deletion, or
squeeze operations, and writes to standard output.

In the `C` and `POSIX` locales, `tr` treats input and sets as raw bytes.
For example, `LC_ALL=C tr '\000' '\377'` replaces each zero byte with
one `FF` byte. Other locales use UTF-8 code points. The first nonempty
value of `LC_ALL`, `LC_CTYPE` and `LANG` selects the mode. With none set,
the default is UTF-8.

## CURRENT CAPABILITIES

- Translate characters in SET1 to corresponding characters in SET2
- Delete characters in SET1 with `-d`
- Squeeze repeated characters in SET1 with `-s`
- Complement SET1 with `-c`
- POSIX character classes: `[:alpha:]`, `[:digit:]`, `[:lower:]`, `[:upper:]`,
  `[:alnum:]`, `[:space:]`, `[:blank:]`, `[:xdigit:]`, `[:cntrl:]`, `[:print:]`,
  `[:graph:]`, `[:punct:]`
- Ranges (e.g. `a-z`), octal escapes (`\000`–`\377`), hex escapes (`\xNN`),
  and named escapes (`\n`, `\t`, `\r`, etc.)

## OPTIONS

- `-c` — complement SET1 (operate on characters not in SET1)
- `-d` — delete characters in SET1; SET2 not used
- `-s` — squeeze consecutive repeated characters in the resulting output

## LIMITATIONS

- No repeat (`[c*n]`) notation.
- No equivalence classes (`[=c=]`).
- Character classes use ASCII definitions in both modes.
- Each expanded set is limited to 512 elements. Translation requires a
  nonempty second set.

## EXAMPLES

```
echo "Hello World" | tr 'a-z' 'A-Z'
echo "hello   world" | tr -s ' '
echo "abc123" | tr -d '0-9'
cat file | tr -cd '[:print:]\n'
```

## JSON Output

JSON mode limitation: full structured output for this tool is not implemented yet. Until a tool-specific event schema is added, callers should treat normal stdout as the documented text or binary output and use `--json` only where the implementation accepts it for shared usage and diagnostic events. See `json-output` for the common envelope and compatibility rules.

## SEE ALSO

sed, awk
