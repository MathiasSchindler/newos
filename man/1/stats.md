# STATS

## NAME

stats - summarize a series of numbers

## SYNOPSIS

```
stats [-s] [-p P[,P...]] [--json] [FILE ...]
```

## DESCRIPTION

Read whitespace-separated decimal numbers from standard input or combine
all named files into one series. `-` reads standard input. Signs, decimal
points and scientific notation are accepted. Blank lines are ignored.

The default report has one `name value` pair per line: `count`, `min`,
`max`, `mean`, `median`, `p90`, `p95`, `p99` and `stddev`.
The default standard deviation is for the population (divisor `n`).

Percentiles use linear interpolation at zero-based position
`(n - 1) * P / 100` in the sorted data. The median is the 50th percentile.
For example, the 25th percentile of `1 3 5 7` is `2.5`.

## OPTIONS

- `-p P`, `--percentile P` - replace the default percentiles with one
  or more comma-separated integers from 0 to 100. May be repeated.
  Duplicates are printed once, in increasing order.
- `-s`, `--sample` - use sample standard deviation (divisor `n - 1`).
  Requires at least two observations.
- `--json` - print the summary as JSON Lines.
- `-h`, `--help` - show usage. `--` ends option processing.

## JSON Output

`--json` emits one `summary` event using the `newos.tool.v1` JSON Lines
envelope. The `data` object contains the numeric report fields, including
the selected percentiles, and a `sample` boolean indicating whether `-s`
was used.

## EXAMPLES

```
printf '1 3 5 7\n' | stats -p 25,75
stats --sample --json run1.txt run2.txt
```

## LIMITS AND EXIT STATUS

Calculations use binary64 floating point, not exact decimal arithmetic.
The command stores and sorts the observations in memory. Each input number
may contain up to 1,024 bytes. Empty input, invalid or nonfinite numbers,
range errors, invalid options and I/O failures return 1. Success returns 0.

## SEE ALSO

awk, bc, sort, time
