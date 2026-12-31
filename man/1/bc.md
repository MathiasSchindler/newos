# BC

## NAME

bc - line-oriented calculator with decimal arithmetic and variables

## SYNOPSIS

```
bc [-l] [--json] [--] [expression]
```

## DESCRIPTION

`bc` evaluates arithmetic expressions supplied either as a single command-line
argument or through standard input. It is now a practical scripting calculator
for the newos userland, covering arbitrary-precision integer arithmetic,
scale-aware decimal arithmetic, variables, comparisons, boolean logic, base
conversion, and simple control flow.

Each top-level statement is compiled and executed before reading the next.
Loops reuse compiled expressions, but evaluate numeric literals under the
current `ibase` on each iteration. Simple binary expressions can use bound
variables and cached literals directly when their values fit inline.
Small integer operations promote to arbitrary precision when needed.
Large products accumulate up to sixteen base-10^9 digit products at a time
before carrying into the next decimal position.

Input is line-oriented. Separate expressions with newlines or semicolons; each
non-assignment result is written on its own line. In stdin mode, `#`, `//`,
and `/* ... */` comments are ignored. The calculator reads the program through
EOF before evaluating it. Program storage grows with the input.

## DECIMAL ARITHMETIC

`scale` sets the number of fractional decimal places for division and negative
powers. Results are truncated toward zero, not rounded. For example, `1.9/2`
is `0` at the default scale, and `scale=3; -1/8` prints `-0.125`. Decimal
output includes a leading zero when needed and preserves trailing zeros.

- Addition and subtraction keep the larger operand scale. Multiplication uses
  the smaller of the sum of operand scales and the largest of `scale` and
  the two operand scales.
- `a % b` is `a - q*b`, with `q` the quotient truncated at the current scale.
  The remainder keeps the larger of `scale(a)` and `scale + scale(b)`.
- Positive powers truncate only after exponentiation. `sqrt(x)` uses the
  larger of `scale` and `scale(x)`.
- `length(x)` counts digits of the stored decimal magnitude, including
  trailing fractional zeros but not the sign, decimal point or leading zeros.
- `^` and assignment associate right to left. Assignment binds more tightly
  than comparisons, so use `x=(a<b)` to store a comparison result.

For nondecimal input, use uppercase digits `A` through `F`. A single digit
retains its value regardless of `ibase`, so `ibase=A` restores decimal input.
Fractional input keeps as many decimal places as there were fractional input
digits. Fractional output uses enough digits in `obase` to represent that
precision, truncating if the conversion is inexact.
Integer output in bases 2, 4, 8 and 16 extracts groups of digits with
shifts and masks. This does not limit the result to a machine integer.

## CURRENT CAPABILITIES

- arbitrary-precision integer literals and fixed-scale decimal literals
- arithmetic operators `+`, `-`, `*`, `/`, `%`, and `^`
- comparison operators `==`, `!=`, `<`, `<=`, `>`, and `>=`
- boolean operators `!`, `&&`, and `||`
- parentheses for grouping
- unary `+` and unary `-`
- variable assignment and reuse within the current input
- the special variables `scale` (division precision, 0 through 256; default 0,
  or 32 with `-l`) and `last`
  (previous result)
- base conversion via `ibase` and `obase` (2 through 16)
- built-in functions `sqrt(x)`, `length(x)`, `scale(x)`, `abs(x)`,
  `min(x, y)`, `max(x, y)`, `gcd(x, y)`, `lcm(x, y)`, and `fact(x)` /
  `factorial(x)`
- math-library functions `s(x)`/`sin(x)`, `c(x)`/`cos(x)`,
  `a(x)`/`atan(x)`, `l(x)`/`ln(x)`/`log(x)`, `e(x)`/`exp(x)`, and
  `j(n, x)`/`bessel(n, x)`
- `if`, `while`, and `for` statements with `{}` blocks
- explicit output with the `print` keyword
- multiple expressions via standard input, separated by newline or `;`
- inline expression via command-line argument

## OPTIONS

`bc` accepts an optional `-l` mode plus an expression argument and `--help`.

- `-l` enables higher-precision math mode with `scale=32`, predefines the
  constants `pi` and `e` to 72 fractional digits, and makes the traditional
  math-library names convenient to use
- `--json` writes each printed result as a newline-delimited JSON event
- `--` ends option parsing, for example `bc -l -- '-pi'`. Negative numeric
  literals and negated parenthesized expressions do not require `--`.

## LIMITATIONS

- The shared arithmetic in `src/shared/math/bignum.{c,h}` supports up to
  73,728 decimal digits by default. Intermediate results, including exact
  powers before truncation, must also fit.
- `scale` and the fractional part of a literal are limited to 256 decimal
  places. Derived results such as remainders can have more fractional places.
- Math-library functions use finite decimal series and range reduction.
  Angles too large for the available reduction precision are rejected.
- The parser limits nesting to 128 levels, identifiers to 31 bytes, and the
  variable table to 128 entries including predefined variables. Each loop
  may execute its body at most 10,000 times.
- Bessel function order is currently limited to -64 through 64
- no `define`, `auto`, arrays, or string values

## EXAMPLES

```
echo "3 * (4 + 5)" | bc
printf 'scale=4; 22 / 7\n' | bc
printf 'radius=12; radius^2\n' | bc
printf '5 + 7; last * 2\n' | bc
printf '999999999999999999999999999999 + 1\n' | bc
printf 'sum=0; for (i=0; i<4; i=i+1) sum=sum+i; sum\n' | bc
printf 'sum=0; for (i=0; i<10; i=i+1) { if (i==3) continue; if (i==6) break; sum=sum+i }; sum\n' | bc
printf 'obase=16; 255\n' | bc
printf 'sqrt(81); abs(-12.5); max(3, 7); 5 <= 3\n' | bc
printf 'gcd(48, 18); lcm(21, 6); fact(10)\n' | bc
bc -l 'scale=10; s(pi/2); c(pi); a(1); e(1); l(1); j(0,0)'
```

## JSON Output

With `--json`, `bc` writes JSON Lines using the common envelope documented in `json-output`. Each result that would normally print a line is emitted as a `bc_result` event. The `data` object contains:

- `text`: the formatted result string using the current `obase`
- `scale`: the result scale before output formatting
- `obase`: the output base in effect for the result

Assignments that do not normally print still do not emit result events. Diagnostics and usage errors are emitted on stderr using the shared JSON diagnostic envelope when JSON mode is enabled.

## SEE ALSO

expr, solve, awk, seq
