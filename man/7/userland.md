# USERLAND

## NAME

userland - current command surface and system-bringup priorities

## DESCRIPTION

The repository already contains a broad small-Unix-style userland under
`src/tools/`. The goal is not to clone every corner of GNU or BusyBox, but to
provide a practical, self-contained environment that stays useful in both the
hosted development build and the freestanding Linux target.

This page summarizes the current base and the highest-value missing pieces for a
more complete stand-alone system.

## CURRENT BASE

The project already has working coverage across several major tool families:

- shell and scripting: `sh`, `test`, the bracket alias for `test`, `env`,
  `printenv`, `timeout`, `which`, `true`, `false`, and `expr`
- filesystem and paths: `ls`, `cp`, `mv`, `rm`, `mkdir`, `mknod`, `ln`,
  `chmod`, `chown`, `chgrp`, `stat`, `du`, `df`, `touch`, `realpath`,
  `readlink`, `basename`, `dirname`, `mktemp`, `sync`, and `truncate`
- text and streams: `cat`, `grep`, `sed`, `awk`, `sort`, `cut`, `tr`, `wc`,
  `head`, `tail`, `join`, `comm`, `paste`, `split`, `csplit`, `xargs`, `tee`,
  `fmt`, `fold`, `column`, `nl`, `tac`, `rev`, `uniq`, `seq`, `shuf`, `expand`,
  `unexpand`, `ed`, `bc`, `stats`, `ripgrep`, and `rg`
- checksums: `md5sum`, `sha1sum`, `sha256sum`, `sha512sum`, and `shasum`
- system and reporting: `init`, `getty`, `login`, `dmesg`, `logger`, `stty`,
  `ps`, `pstree`, `top`, `free`, `uptime`, `who`, `users`, `groups`, `id`,
  `whoami`, `hostname`, `uname`, `date`, `sleep`, `watch`, `time`, `kill`,
  `pgrep`, `pkill`, `mount`, `umount`, and `shutdown`
- network and transfer: `ping`, `ping6`, `ip`, `dhcp`, `nslookup`, `dig`,
  `netcat`, `ssh`, `sshd`, `wget`, `wtf`, `mail`, `httpd`, and `service`
- archive, patching, and build: `tar`, `zip`, `unzip`, `gzip`, `gunzip`,
  `bzip2`, `bunzip2`, `xz`, `unxz`, `ar`, `patch`, `make`, and `ncc`
- binary and file inspection: `file`, `strings`, `readelf`, `objdump`, `strip`,
  `dd`, `od`, and `hexdump`
- media metadata: `imginfo`, `imgcheck`, `imgmeta`, and `c2pa` for lightweight
  image/file inspection, validation, metadata handling, and C2PA manifest checks
- XML processing: `xmltokens`, `xmlcheck`, `xmlfmt`, `xmlmin`, `xmlget`,
  `xmlcut`, `xmlgrep`, `xmlcount`, `xmlsafe`, `xmlstrip`, `xml2lines`,
  `xmlcanon`, `xmlnscheck`, `xmlvalidate`, `xmlrename`, `xmldel`, `xmlset`,
  `xml2json`, `xml2yaml`, `xml2csv`, `xmldiff`, `xmlstats`, `xmluniq`,
  `xmlsort`, `xmljoin`, `xmlsplit`, `xmltail`, `xmlhead`, `xmlquery`,
  `xmlrecode`, `xmldtdapply`, and `xmldtdinfo`
- interactive tools: `less`, `more`, and `editor`

That means the repo is already well beyond a bootstrap shell and a handful of
toy commands: it has enough surface for real development, testing, and tool
expansion inside the project itself.

## DESIGN RULES

When adding or extending userland tools:

- prefer statically linked, freestanding-friendly implementations whenever
  practical
- keep `make freestanding` outputs independent of the host C library: generic
  tool code should not call libc directly, and hosted POSIX conveniences belong
  behind the platform layer rather than in freestanding tool paths
- keep one public entry point per tool in `src/tools/`
- if a tool grows internal modules, place them in `src/tools/<tool>/`
- keep only genuinely reusable cross-tool behavior in `src/shared/`
- route OS interaction through the shared platform interface instead of pulling
  host APIs directly into generic tool code
- optimize for useful real-world behavior before chasing obscure compatibility
  edge cases

## SHARED PRIMITIVES

The project maintains shared implementation primitives in `src/shared/` that
multiple tools can reuse:

- **math/** - binary64 helpers in `math.{c,h}` and freestanding
  arbitrary-precision signed integer arithmetic in `bignum.{c,h}`. The latter is
  used by `bc`, `expr`, and `seq` to provide high-range numeric support without
  libc or heap allocation. The implementation uses base-1000000000
  representation with `BN_MAX_DIGITS` fixed-capacity limbs; the default is 8192
  limbs, or approximately 73728 decimal digits. It supports addition,
  subtraction, multiplication, division, modulo, comparisons, conversions,
  integer power, decimal scaling, square root, greatest common divisor, least
  common multiple, and factorial operations.

- **platform.h** - OS abstraction for syscalls and platform-specific features

- **runtime.{c,h}** - freestanding runtime helpers (string, memory, I/O,
  UTF-8, Unicode classification, display width, and terminal text segment
  scanning) that work without libc. The text segment helpers keep ANSI CSI/OSC
  escapes width-neutral and centralize tab, carriage-return, backspace,
  invalid UTF-8, incomplete UTF-8, wide, and zero-width character handling for
  wrapping and table-oriented tools.

- **fontrender/** - TrueType parsing, glyph caching, and rasterization for
  render-oriented tools and UI work. Uses the shared runtime directly for
  allocation and memory operations, and `platform.h` for file I/O and mutexes;
  no renderer-specific platform hooks or initialization step are required.
  Array growth uses checked runtime allocation helpers. Each font owns a
  reusable arena for raster sample-event and scanline buffers, reset after
  each render under the font mutex and destroyed at font close. Glyph-cache
  bitmaps and outlines remain separately heap-owned.

- **tool_util.h** - common tool argument parsing, error reporting, and small
  direct mechanics that recur across tools, such as byte-order loads/stores,
  fixed printable byte copies, hex digit parsing, token equality, ASCII string
  predicates, byte-array equality, base64/hex digit decoding, ASCII/UTF-8 byte
  predicates, Unicode word-boundary checks, tabstop-list parsing and stepping,
  mount-table field decoding/iteration, Unicode-space probing, compact duration
  formatting, civil-date arithmetic, decimal digit counting, HTTP header
  delimiter scanning, buffered output, whole-input reads, whole-file writes,
  terminal raw-mode cleanup, and path-name tests. Keep these helpers boring and
  dependency-free; avoid moving command-specific policy or callback/context
  abstractions into the shared layer.
  Implementations are grouped by their actual responsibility in `tool_*.c`;
  see `project-layout(7)` for the map. XML parser, stream, DTD, and XML-specific
  tool helpers live together under `xml/`, with their own headers.

- **simple_config.{c,h}** and **server_log.{c,h}** - small shared config and
  escaped logging helpers used by `httpd`, `service`, and related daemon-style
  tools.

- **tui.{c,h}** - terminal UI helpers for interactive full-screen and mail/editor
  workflows.

- **image/** - safe metadata probing and structural validation for common image
  containers, currently used by `imginfo`, `imgcheck`, and `imgmeta` without
  decoding pixels or allocating image-sized buffers for normal metadata probes.
  C2PA helpers build on the same image and crypto base where appropriate.

- **compression/** - reusable compression-adjacent primitives shared by archive,
  compression, and media tools. CRC32, LZSS, zlib, and zstd support now live in
  the shared layer, so archive, metadata, and media code can reuse the same
  core primitives instead of each carrying separate implementations.

Other shared components include archive utilities, crypto, TLS, hash functions,
regex, path manipulation, XML parsing/streaming/DTD support, font rendering,
and shell infrastructure.

## HIGH-VALUE REMAINING GAPS

For a fuller self-hosted or stand-alone OS environment, the most valuable
missing tools are now concentrated in system bringup and administration:

- account-management tools such as `passwd`, `su`, and shadow-file helpers
- richer service supervision, dependency handling, and boot orchestration around `init` and `service`
- deeper DHCP renewal, IPv6 address changes, and network autoconfiguration
- package/archive maintenance tools beyond the current tar/compression/patch base
- auditing and diagnostics around permissions, sessions, and startup logs
- broader mail, TLS, SSH server, and service-management hardening for long-lived hosted or freestanding use

Those are now more strategically important than adding yet another text filter,
because they unlock more of the "boot into the project and live there" story.

## BRING-UP PRIORITIES

If the goal is to move toward a more self-sufficient operating environment, a
practical order is:

1. add password/account management around the new `login` helper
2. deepen console/session tracking so `who` and `login` can share records
3. improve service supervision, restart policy, and boot orchestration
4. extend networking with DHCP renewal, IPv6 mutation, and richer diagnostics

## LIMITATIONS

- Many existing tools still intentionally implement the practical subset rather than full POSIX or GNU parity
- The system-management layer is thinner than the text/filter/file tool layer
- Networking, packaging, and boot orchestration remain less complete than the day-to-day development userland

## SEE ALSO

project-layout, platform, build, testing, shell, compiler
