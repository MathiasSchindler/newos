"""Compare observable behavior of small, defined C programs with a native compiler."""

import os
from pathlib import Path
import platform
import random
import re
import subprocess
import sys
import tempfile


CASES = {
    "pointers": "char *p[16]; return sizeof(p) + sizeof(p[0]) + ((char *)&p[1] - (char *)&p[0]);",
    "matrix": "int a[3][5]; return sizeof(a) + sizeof(a[1]) + sizeof(a[1][2]);",
    "sizes": "return sizeof(1U + 2U) + 10*sizeof(1U + 2ULL) + sizeof(1ULL < 2ULL);",
    "wrap": "unsigned i = 4294967295U; return i + 1U == 0U;",
    "division": "return (0U - 1U) / 2147483648U;",
    "mixed": "return -1 < 1U;",
    "mixed_long": "return -1L < 1U;",
    "complement": "return ~0U == 0xffffffffU;",
    "multiply": "return 0xffffffffU * 0xffffffffU == 1U;",
    "shift": "return (1ULL << 63) != 0;",
    "wide": "return (0x7fffffffffffffffULL + 1ULL) > 0ULL;",
    "wide_division": "return 0x8000000000000000ULL / 2ULL > 0ULL;",
    "narrow": "unsigned char x = 257; unsigned short y; y = 65537; return (x==1) + 2*(y==1);",
    "assignment_value": "unsigned char c; int y=(c=257); return y==1;",
    "address_in_return": "int x=5; return &x!=0;",
    "indirect_assignment_value": "unsigned char c; unsigned char *p=&c; int y=(*p=257); return y==1;",
    "enum_wrap": "enum E { v=(0xffffffffU+1U)==0 }; return v;",
    "shift_assignment": "int x=1; int y=(x<<=2); return x+y;",
    "postfix": "int x=3; int y=x++; return 10*y+x;",
    "alias": "int x=1; int *p=&x; x=2; *p=7; return x;",
    "conditional": "int x=0; int y=x++ ? 2:2; return x+y;",
    "comma": "int x=0; int y=(x=3,2); return x+y;",
    "short_circuit": "int x=3; if (0 && x++) return 1; return x;",
    "shadow": "int x=4; {int x=8; x++;} return x;",
    "volatile": "volatile unsigned int flag=1; flag=flag; return flag-flag;",
    "cast": "return ((unsigned long)-1 / 255U) == 0x0101010101010101UL;",
    "signed_cast": "return ((signed char)255 < 0) + 2*((short)65535 < 0) + 4*((int)4294967295U < 0);",
    "unsigned_cast": "return (unsigned)-1 == 4294967295U;",
    "hex_float": "double x=0x1.8p+3; return (int)x;",
    "strings": 'static const char names[][2][4]={{"abc","de"},{"xy","zz"}}; return names[1][0][1];',
    "sparse": r"""static const unsigned char table[] = {['^']=7, ['\n']=1, [3]=9};
                 return sizeof(table) + table['^'] + table['\n'] + table[3] + table[4];""",
    "cast_limit": "unsigned long n=3; if (n > (unsigned long)-1 / 2U) return 2; return 7;",
    "atomic": """
        unsigned x=0, expected=1;
        __atomic_store_n(&x, 5, 5);
        if (__atomic_fetch_add(&x, 3, 5)!=5) return 1;
        if (__atomic_compare_exchange_n(&x,&expected,10,0,5,5) || expected!=8) return 2;
        if (!__atomic_compare_exchange_n(&x,&expected,13,0,5,5)) return 3;
        return __atomic_load_n(&x,5);
    """,
}

PROGRAMS = {
    "register_loop": """
        unsigned tally(const unsigned *a,unsigned n) {
            unsigned s=3;
            for (unsigned i=0;i<n;++i) {
                if (a[i]>10U) ++s;
                s = s*31U + a[i];
            }
            return s;
        }
        int main(void) {
            unsigned a[4]={1U,4294967295U,10U,11U};
            return (tally(a,0)==3U) + (tally(a,4)%193U);
        }
    """,
    "saved_registers": """
        int update(int *slot) { *slot += 5; return *slot; }
        int main(void) {
            int s=0, k=0;
            for(int i=0;i<6;++i) {
                if (i==1) continue;
                s+=update(&k);
                if (i==4) break;
            }
            return s + k;
        }
    """,
    "typed_scope": """
        static unsigned mix(unsigned x, unsigned y) {return x*3U + y;}
        int main(void) {
            unsigned x = mix(4294967295U, 5U);
            { unsigned x=33; if (x!=33) return 1; }
            { x <<= 3; }
            return x;
        }
    """,
    "inline_side_effects": """
        static int twice(int x) {return x+x;}
        int main(void) {int x=4; int n=twice(x++); return n+x;}
    """,
    "byte_initializer": """
        static const unsigned char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
        int main(void) {return alphabet[0] + alphabet[25] + alphabet[26];}
    """,
    "branch_compaction": """
        int select(int x) {
            int n=3;
            if (0) { n=7; if (x) return 91; }
            if (x) { int n=8; if (1) return n; n=20; }
            while (n<6) { n++; if (n==4) continue; x+=n; }
            return x;
        }
        int main(void) { return select(0)+select(1); }
    """,
    "inline_conversion": """
        static int neg(int x) {return x<0;}
        int main(void) {unsigned int x=4294967295U; return neg(x);}
    """,
    "wide_product": """
        int check(__int128 a, __int128 b, int c) {
            if (a < 0 || b >= 0) return 1;
            if (a <= 9223372036854775807LL) return 2;
            if (a != -b) return 3;
            return c;
        }
        int multiply(long x, long y) {
            __int128 product=(__int128)x*y;
            return check(product, (__int128)y * -x, 43);
        }
        int main(void) { return multiply(4294967296L, 4294967296L); }
    """,
    "wide_shift": """
        int check(unsigned long x) {
            unsigned __int128 product = (unsigned __int128)x*x;
            unsigned long high = (unsigned long)(product >> 64);
            return high == 1;
        }
        int main(void) {return check(4294967297UL);}
    """,
    "mixed_branch": """
        int check(int x, unsigned y, long z) {
            if (x != y) return 1;
            if (x < 1U) return 2;
            if (z >= y) return 3;
            return 4;
        }
        int main(void) {return check(-1,4294967295U,-3L);}
    """,
    "designators": """
        typedef struct {unsigned a,b,c,d; unsigned char e;} Node;
        int main(void) {
            Node n[2]; n[0].a=22; n[1].d=123;
            n[1]=(Node){.e=3,.b=n[0].a};
            return n[1].b+n[1].e+n[1].d;
        }
    """,
    "nested": """
        typedef struct {long a,b;} Pair;
        typedef struct {Pair p; long n; int k;} Item;
        Item item(long n) {return (Item){{2,3},n,4};}
        int main(void) {Item x=item(5); return x.p.a+x.p.b+x.n+x.k;}
    """,
    "packed": """
        typedef struct {
            union { unsigned digit; unsigned *digits; };
            unsigned length:31; unsigned negative:1; int scale;
        } Value;
        int main(void) {
            Value v={0}; v.digit=2; v.negative=1; v.length=7; v.scale=4;
            return sizeof(v)+v.digit+v.length+v.negative*20+v.scale;
        }
    """,
    "dynamic": """
        int check(int x,unsigned y,long z) {
            return (x < y) + 2*(x == y) + 4*(z < y) + 8*(x < 1U) + 16*(x / y == 1U);
        }
        int main(void) { return check(-1,4294967295U,-3L); }
    """,
}


def programs():
    for name, body in CASES.items():
        yield name, "int main(void) {" + body + "}"
    yield from PROGRAMS.items()
    rng = random.Random(4648)
    for i in range(8):
        a, b, c = (rng.getrandbits(32) for _ in range(3))
        shift = rng.randrange(1, 32)
        t = (a*b + c) & 0xffffffff
        expected = ((t >> shift) ^ (t << (32-shift))) & 0xffffffff
        yield f"generated_{i}", f"""
            unsigned mix(unsigned x, unsigned y) {{
                unsigned t=x*y+{c}U;
                return (t >> {shift}) ^ (t << {32-shift});
            }}
            int main(void) {{
                unsigned v=mix({a}U,{b}U);
                return v == {expected}U ? 73 : 1;
            }}
        """


def run(args):
    return subprocess.run(args, capture_output=True, text=True, timeout=30)


def result(args, binary):
    build = run([*args, "-o", binary])
    if build.returncode:
        raise RuntimeError(build.stderr or f"compiler exit {build.returncode}")
    program = run([binary])
    if program.returncode < 0:
        raise RuntimeError(f"signal {-program.returncode}")
    return program.returncode, program.stdout, program.stderr


def assembly(args, source):
    output = source.with_suffix(".s")
    build = run([*args, "-S", source, "-o", output])
    if build.returncode:
        sys.exit(f"assembly failed: {build.stderr}")
    return output.read_text()


def main():
    target = {("Darwin", "arm64"): "macos-aarch64",
              ("Linux", "x86_64"): "linux-x86_64"}.get((platform.system(), platform.machine()))
    if not target:
        sys.exit("Native differential tests require macOS arm64 or Linux x86-64")
    reference = os.environ.get("REFERENCE_CC", "cc")
    ncc = [sys.argv[1], "--target", target]
    failures = 0
    count = 0
    Path("tests/tmp").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir="tests/tmp") as root:
        directory = Path(root).resolve()
        for name, text in programs():
            source = directory / (name + ".c")
            source.write_text(text + "\n")
            expected = result([reference, "-std=gnu11", "-O2", source], directory / "reference")
            for flags in ([], ["-fno-inline"], ["-fno-constant-propagation"]):
                count += 1
                try:
                    actual = result([*ncc, *flags, source], directory / f"test{count}")
                    if actual != expected:
                        raise RuntimeError(f"expected {expected!r}, got {actual!r}")
                except (RuntimeError, subprocess.TimeoutExpired) as error:
                    print(name, *flags, error, text, file=sys.stderr)
                    failures += 1
            if name == "volatile":
                asm = assembly(ncc, source)
                loads = r"\bld(?:ur|r) w\d+," if target == "macos-aarch64" else r"\bmovl\s+[^,\n]*\("
                if len(re.findall(loads, asm)) < 3:
                    print("missing volatile reads", asm, file=sys.stderr)
                    failures += 1
            if name == "wrap":
                default = assembly(ncc, source)
                for level in ("-O0", "-O2", "-Os"):
                    other = assembly([*ncc, level], source)
                    if not default or default != other:
                        sys.exit(f"{level} assembly differs from default")
    print(f"{count} native comparisons against {reference}; {failures} failures")
    return int(failures != 0)


if __name__ == "__main__":
    sys.exit(main())
