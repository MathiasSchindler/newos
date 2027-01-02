"""Keep host selection out of portable C. Target formats are not host checks."""

from pathlib import Path
import re
import sys


ROOT = Path(__file__).resolve().parents[2]
CAPABILITIES = {"src/platform/common/compiler_features.h", "src/arch/features.h"}
VENDOR = re.compile(r"\b(?:__NCC_\w+|__GNUC__|__clang__|_MSC_VER|__TINYC__|__INTEL_COMPILER)\b")
HOST = re.compile(r"\b(?:__APPLE__|__linux__|__FreeBSD__|_WIN32|_WIN64|__CYGWIN__|__MSYS__|"
                  r"__aarch64__|__arm64__|__x86_64__|__i386__|_M_ARM64|_M_X64|__riscv|"
                  r"__ARM_NEON(?:__)?|__SSE2__|__AVX\w*__)\b")


def violations(path):
    name = path.relative_to(ROOT).as_posix()
    portable = name.startswith(("src/tools/", "src/shared/"))
    text = path.read_text(encoding="utf-8")
    text = re.sub(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
                  lambda m: "\n" * m[0].count("\n") if m[0].startswith("/") else m[0], text, flags=re.S)
    pending = ""
    for i, line in enumerate(text.splitlines(), 1):
        if not pending:
            start = i
        pending += line
        if pending.endswith("\\"):
            pending = pending[:-1]
            continue
        directive = pending.lstrip()
        pending = ""
        if re.match(r"#\s*(?:if|ifdef|ifndef|elif|elifdef|elifndef)\b", directive):
            if name not in CAPABILITIES and VENDOR.search(directive):
                yield f"{name}:{start}: select a compiler capability in a common feature header"
            if portable and HOST.search(directive):
                yield f"{name}:{start}: select the host in src/platform or src/arch"
        if portable and re.match(r'#\s*include\s*["<][^">]*platform/(linux|macos|windows|posix)/', directive):
            yield f"{name}:{start}: include a portable platform interface instead"


if __name__ == "__main__":
    files = sorted(p for p in (ROOT / "src").rglob("*") if p.suffix in {".c", ".h", ".S"})
    errors = [error for path in files for error in violations(path)]
    if errors:
        sys.exit("\n".join(errors))
    print(f"Portability checks passed for {len(files)} production source files")
