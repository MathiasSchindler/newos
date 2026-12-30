# JOIN

## NAME

join - join lines of two files on a common field

## SYNOPSIS

```
join [-i] [--nocheck-order] [-a1|-a 1] [-a2|-a 2] [-v1|-v 1] [-v2|-v 2]
	[-1 FIELD] [-2 FIELD] [-j FIELD] [-t CHAR] [-e EMPTY] [-o LIST]
	file1 file2
```

## DESCRIPTION

join reads two files sorted on a join field and writes one line per matching pair. Unmatched lines may optionally be included with `-a` or `-v`.

One input may be `-` for standard input. Keys must be in nondecreasing byte order, or in Unicode simple-fold order with `-i`. An absent key compares as an empty field. Disorder in either input, including an unmatched tail, is an error. Output already written cannot be retracted.

For duplicate keys, each left record is paired with every matching right record in input order. By default, join prints the key, the remaining left fields, then the remaining right fields. With `-i`, a matched key retains the left spelling.

## CURRENT CAPABILITIES

- inner join of two pre-sorted files on a configurable field
- printing unmatched lines from either or both files
- case-insensitive matching
- custom field delimiter
- custom output field list
- substitution string for empty and missing fields

## OPTIONS

- `-i` / `--ignore-case` — compare join fields case-insensitively
- `--nocheck-order` — skip the disorder diagnostic; inputs must still be sorted for correct results
- `-a1` / `-a 1` — also print unmatched lines from file1
- `-a2` / `-a 2` — also print unmatched lines from file2
- `-v1` / `-v 1` — print only unmatched lines from file1 (suppress joined output)
- `-v2` / `-v 2` — print only unmatched lines from file2
- `-1 FIELD` — join on field FIELD in file1 (1-based)
- `-2 FIELD` — join on field FIELD in file2 (1-based)
- `-j FIELD` — shorthand for `-1 FIELD -2 FIELD`
- `-t CHAR` — split on one UTF-8 character or `\t`, preserving empty fields. By default, runs of Unicode whitespace separate fields and output uses single spaces.
- `-e EMPTY` — substitute EMPTY for empty or missing output fields
- `-o LIST` — select fields separated by commas or whitespace. `0` means the join key, `1.N` and `2.N` mean field N of the respective input (e.g. `0,1.2,2.3`).

## LIMITATIONS

- the merge streams both files, but a repeated left key may require buffering its matching right group for replay
- comparison does not implement locale collation or Unicode normalization; field parsing does not interpret CSV quoting
- output formatting supports the documented common cases, not the full GNU
  `-o FORMAT` grammar

## EXAMPLES

- `join names.txt scores.txt` — join on the first field
- `join -1 2 -2 1 a.txt b.txt` — join on field 2 of a and field 1 of b
- `join -t: names.sorted scores.sorted` — join sorted colon-delimited files
- `join -a1 -e N/A -o 1.1,2.2 a.txt b.txt` — left join with a fill value

## JSON Output

JSON mode limitation: full structured output for this tool is not implemented yet. Until a tool-specific event schema is added, callers should treat normal stdout as the documented text or binary output and use `--json` only where the implementation accepts it for shared usage and diagnostic events. See `json-output` for the common envelope and compatibility rules.

## SEE ALSO

sort, paste, cut, comm
