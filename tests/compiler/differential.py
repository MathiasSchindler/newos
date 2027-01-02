"""Compare observable behavior of small, defined C programs with a native compiler."""

import os
from pathlib import Path
import platform
import random
import re
import select
import subprocess
import sys
import tempfile


CASES = {
    "switch_match": "int x=0; switch(3){case 1:x=1;break;case 3:x=7;break;default:x=11;}return x;",
    "switch_continue": """
        int n=0;
        for(int i=0;i<4;++i) {
            switch(i) {
                case 0: continue;
                case 1: n+=2;
                case 2: switch(i) {case 2:n+=4;break;default:n+=8;} break;
                default: ++n;
            }
            ++n;
        }
        return n;
    """,
    "ptr_inc": "int a[4]; int *p=a; p++; return p==&a[1];",
    "ptr_prefix": "int a[3]; int *p=a; ++p; return p==&a[1];",
    "ptr_add": "int a[4]; int *p=a; p+=2; return p==&a[2];",
    "ptr_compound": "long a[5]; long *p=&a[2]; p-=2; return p==a;",
    "ptr_arith": "long a[5]; long *p=a; int n=2; return p+n==&a[2];",
    "ptr_right": "int a[5]; return 2+a==&a[2];",
    "ptr_sub": "int a[4]; return &a[3]-&a[0];",
    "alias_update": "int x=3; int *p=&x; x=4; (*p)++; return x;",
    "alias_compound": "int x=3; int *p=&x; x=4; int y=(*p+=2); return x+y;",
    "array_designators": "int x[6]={[3]=7,[1]=2}; return x[3]+x[1];",
    "array_partial": "int x[2][3]={{1,2},{3}}; return x[1][0]+x[0][2];",
    "align": "struct A {char a; int b;}; return sizeof(struct A);",
    "bool": "_Bool x=42; return x;",
    "pre_wrap": "unsigned char x=255; int y=++x; return (y==0)*2+(x==0);",
    "post_wrap": "unsigned char x=255; int y=x++; return (y==255)*2+(x==0);",
    "signed_bitfield": "struct A{int x:4;}; struct A a={-1}; return a.x<0;",
    "bitfield_assignment": "struct A{int x:4;};struct A a={0};return (a.x=-1)<0;",
    "bool_update": "_Bool x=1; ++x; return x;",
    "mixed_compound": "int x=3; x*=1.5; return x;",
    "double_array": "double a[2]={1,2}; return a[1]==2.0;",
    "embedded_nul": r'char a[3]="a\0b";return a[2];',
    "conditional_type": "int x=1; return (x ? -1 : 1U)>0;",
    "sizeof_no_eval": "int x=7; int n=sizeof(x++); return x+n;",
    "sizeof_cast": "return sizeof((unsigned char)123);",
    "sizeof_string": r'return sizeof("a\0b");',
    "joined_strings": r'static char digits[]="01" "23" "\0" "45";return sizeof(digits)+digits[6]+digits[7];',
    "alias_width": """
        typedef unsigned char Byte;
        unsigned char bytes[8]={1,2,3,4,5,6,7,8};
        *(volatile Byte *)bytes=42;
        return sizeof(Byte)+bytes[0]+bytes[1]+bytes[7];
    """,
    "sizeof_unary": "return sizeof -1;",
    "sizeof_promote": "unsigned char x=7; return sizeof(x+1);",
    "sizeof_comparison": "long x=7; return sizeof(x<0);",
    "array_bound": "int a[1+2*3]; return sizeof(a);",
    "double_assign": "double d=3; return d==3.0;",
    "double_cmp": "double d=-1.0; return d<0;",
    "fp_int": "double d=4294967296.0; return (unsigned long)d==4294967296UL;",
    "fp_not": "double d=-0.0; return !d;",
    "fp_zero": "double d=-0.0; return d?3:4;",
    "fp_logic": "double d=-0.0; return (d||0)+2*(1&&d)+4*(1||d);",
    "literal_double": "double x=1.25; return (int)(x+2);",
    "volatile_read": "volatile int x=1; (void)x; return 2;",
    "compound_wrap": "unsigned x=4294967295U; x+=1; return x==0;",
    "compact_cast": "unsigned x=256; return (unsigned char)(x+3);",
    "shift_promote": "unsigned char x=1; return (x<<16)==65536;",
    "zero_mul": "int x=0; int y=0*x++; return x+y;",
    "zero_trip": "int s=1; for(int i=1;i<1;i++)s++; return s;",
    "remainder": "int x=-9; int y=4; return x%y==-1;",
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
    "shadow_lifetime": "int x=4; int *p=&x; {long x=9; *p=x+2;} {int x=2; x++;} return x;",
    "branch_precedence": "int a=2,b=3; if (a & b == 3) return 1; if (a | b == 4) return 2; return 3;",
    "branch_groups": 'int i=0; if ((++i==1 && (i+=2)) && ("a&&b"[1]==38 || i++)) return i; return 9;',
    "long_expression": "volatile int v=1; int x=v; return " + "+".join(["x"] * 180) + ";",
    "odd_zero_tail": """
        unsigned char a[4099]={0}; unsigned sum=0;
        for(int i=0;i<4099;i++)sum+=a[i];
        return sum!=0;
    """,
    "partial_literal": """
        char a[67]="0123456789abcdef\\0ABCD";
        char b[19]="0123456789abcdef\\0AB";
        a[0]='z';
        return b[0]=='0' && b[18]=='B' && a[16]==0 && a[20]=='D' && !a[21] && !a[66];
    """,
    "integer_template": """
        unsigned a[37]={0xffffffffU,2,3,4,0x12345678U,0,19};
        unsigned b[37]={0xffffffffU,2,3,4,0x12345678U,0,19};
        a[4]=7;return a[0]==0xffffffffU && b[4]==0x12345678U && a[6]==19 && !b[36];
    """,
    "initializer_side_effect": "int i=1; int a[80]={2,i++,4}; return i+a[0]+a[1]+a[2]+a[79];",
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
    "segment_size": """
        unsigned size(unsigned count) {
            enum {header=72, entry=80};
            return header + entry * count;
        }
        int main(void){return size(3)==312;}
    """,
    "switch_call": """
        int f(int v) {int n=0; switch(v){case 3:n=7;break;default:n=1;} return n;}
        int main(void){return 11+f(3)+f(2);}
    """,
    "switch_unsigned": """
        int f(unsigned v){switch(v){case -1:return 5;case 2+3:return 2;}return 3;}
        int main(void){return 10*f(-1)+f(5);}
    """,
    "pointer_index": """
        int f(int *p,int n){int s=0;for(int i=0;i<n;++i)s+=*p++;return s;}
        int main(void){int a[3]={1,2,3};return f(a,3);}
    """,
    "index_neg": "int f(int *p,int i){return p[i];} int main(void){int a[3]={11,22,33};return f(&a[1],-1);}",
    "arr_param": "int f(int a[12]){return sizeof(a);} int main(void){int a[12];return f(a);}",
    "inline_narrow": """
        static unsigned char small(int x){int t=x+1;return t;}
        int main(void){int y=small(256);return y==1;}
    """,
    "inline_shadow": """
        static int a=7; static int f(int x){int y=x+a;return y;}
        int main(void){int a=2; int y=f(1); return y;}
    """,
    "constant_halfwords": """
        unsigned long a(void){return 0xffff1234ffffffffUL;}
        unsigned long b(void){return 0x5678000000000000UL;}
        unsigned long c(void){return 0xffffabcdffff1234UL;}
        int main(void){return (a()>>32)==0xffff1234UL && (b()>>48)==0x5678UL &&
            (c()&65535)==4660 && (c()>>32)==0xffffabcdUL;}
    """,
    "saved_frame_returns": """
        long inc(long x){return x+1;}
        long f(long a,long b,long c,long d,long e){
            if(a<0)return inc(b)+c+d+e;
            if(a==0)goto epilogue;
            return inc(d)+b+c+e;
        epilogue:
            return inc(c)+b+d+e;
        }
        int main(void){return f(-1,2,3,4,5)+f(0,3,4,5,6)+f(1,4,5,6,7);}
    """,
    "cast_indexed_struct_assignment": """
        typedef struct {const char *data; long n;} Slice;
        typedef struct {void *data; int count; Slice last;} List;
        int read_slice(Slice v){return v.data[0]=='y' && v.n==3;}
        int main(void){
            Slice rows[2]={{0}}; List l={rows,0,{"yes",3}};
            ((Slice *)l.data)[l.count++]=l.last;
            return l.count==1 && read_slice(((Slice *)l.data)[0]) && !rows[1].n;
        }
    """,
    "size_t_byte_broadcast": """
        #include <stddef.h>
        typedef unsigned long Word;
        Word pattern(unsigned char b){return (Word)(((size_t)-1 / 255U) * b);}
        int main(void){return pattern(0xa5)==0xa5a5a5a5a5a5a5a5UL;}
    """,
    "fallback_spill_depth": """
        typedef struct {long x;} T;
        long f(T *p){return p[0].x-(p[1].x-(p[2].x-(p[3].x-(p[4].x-p[5].x))));}
        int main(void){T a[6]={{31},{16},{8},{4},{2},{1}};return f(a);}
    """,
    "direct_argument_order": """
        int use(int a,int b,int c,int d,int e,int f,int g,int h) {
            return a-b+2*c+3*d+4*e+f-g+h;
        }
        int call(int a,int b,int c){return use(c,b,a,a+b,b*c,c-a,a^c,b+3);}
        int main(void){return call(7,13,3);}
    """,
    "direct_mixed_call": """
        int check(long x,double a,const char *s,double b,unsigned char d,short e,int *ptr) {
            return x==77 && a==1.25 && s[1]=='b' && b==3.5 && d==2 && e==-1 && *ptr==43;
        }
        int f(long n,double x,double y){int q=43;return check(n+2,x,"abc",y,258,65535,&q);}
        int main(void){return f(75,1.25,3.5);}
    """,
    "nested_call_operands": """
        int plus(int x){return x+3;}
        int combine(int a,int b,int c){return a*4+b*2+c;}
        int f(int x){return x+combine(plus(x),plus(plus(x)),x*2);}
        int main(void){return f(7);}
    """,
    "deep_call_operands": """
        int run(int x){return x+12;}
        int f(int a,int b,int c,int d,int (*fn)(int)){
            return a-(b-(c-(d-(a+fn(b)))));
        }
        int main(void){return f(17,5,2,4,run);}
    """,
    "flow_call_diamond": """
        int mix(int x,int y,int z){return x*y-z;}
        int f(int k,int a,int b){
            int keep=a+b, r;
            if(k) {int t=a*3; r=mix(t,b,4);}
            else {int t=b*5; r=mix(t,a,7);}
            return keep+r;
        }
        int main(void){return f(1,3,7)+f(0,5,2);}
    """,
    "flow_switch_loop": """
        int f(int n){
            int a=3,b=5;
            for(int i=0;i<n;++i){
                switch(i%4) {
                    case 0: a+=b; continue;
                    case 1: b+=3;
                    case 2: a-=2; break;
                    default: b=a+1;
                }
                if(b>50)break;
            }
            return a+b;
        }
        int main(void){return f(4)+f(16);}
    """,
    "flow_goto_backedge": """
        int f(int a,int n){
            int total=0;
        again:
            if(n==0)return total;
            if(n&1){int x=n+2;total+=x*a;}
            else{int y=n-1;total-=y;}
            --n;goto again;
        }
        int main(void){return f(3,8);}
    """,
    "pointer_updates": """
        long f(int *p,long i){
            p+=i; int a=*p--; int b=*++p; p-=i;
            int *q=p++; *q=11; return a+b+*p+q[0];
        }
        int main(void){int a[4]={1,3,5,7};return f(a,2);}
    """,
    "pointer_escape": """
        void advance(int **p){++*p;}
        int f(int *p){int x=*p++;advance(&p);return x+*p;}
        int main(void){int a[3]={1,4,9};return f(a);}
    """,
    "pointer_member_update": """
        typedef struct {int n;} Item;
        int f(Item *p){++p->n;int a=p->n; ++p; return a+p->n;}
        int main(void){Item items[2]={{3},{9}};return f(items);}
    """,
    "cached_member_index": """
        typedef struct {unsigned char tag; short value;} Field;
        typedef struct {long guard; Field item; int tail;} Record;
        int f(Record *p, short *a, int i){
            p->item.value=a[i]; a[i+1]=p->item.value+2;
            return p->item.value<0 && a[i+1]==-7 && p->item.tag==3 && p->tail==21;
        }
        int main(void){
            Record r={1,{3,4},21}; short a[3]={-9,5,8};
            return f(&r,a+1,-1) && r.item.value==-9 && a[1]==-7 && a[2]==8;
        }
    """,
    "narrow_register_join": """
        long f(int flag,unsigned x){
            unsigned char b=x; short a=x;
            if(flag){b+=2; a-=3;}else{b-=4;a+=5;}
            return (long)a+b;
        }
        int main(void){return f(1,65535U)==-3 && f(0,258U)==517;}
    """,
    "forwarding_barriers": """
        int change(int *p){*p=91;return 4;}
        int f(int *p,int *q){int a=*p;*q=13;int b=*p;int c=change(p);return a+b+c+*p;}
        int main(void){int a=3;return f(&a,&a);}
    """,
    "live_range_hole": """
        int f(int n,int y){
            int x=n+7; int s=x; x=99;
            for (int i=0;i<n;i++){int t=i*y;s+=t;}
            x=y+1;
            return s+x;
        }
        int main(void){return f(8,5);}
    """,
    "small_aggregate_expression_assignment": """
        typedef struct {const char *data; long n;} Slice;
        int main(void){
            Slice v={0}; v=(Slice){"yes",3};
            Slice w={0}; w=v.n ? v : (Slice){"no",2};
            return w.n==3 && w.data[1]=='e';
        }
    """,
    "grouped_address": """
        int f(int x){int *p=&((x)); *p=17; return x+x;}
        int main(void){return f(3);}
    """,
    "grouped_mutation": """
        int f(int x){int a=++((x)); int b=((x))++; return 10*a+b+x;}
        int main(void){return f(3);}
    """,
    "callback_and_shadow": """
        int step(int x){return x+3;}
        int apply(int (*fn)(int),int x){int y=fn(x); {int x=2; y+=x;} return y+x;}
        int main(void){return apply(step,6);}
    """,
    "inline_static": """
        static int f(void){static int v=1;v++;return v;}
        int main(void){int a=f();int b=f();return 10*a+b;}
    """,
    "static_counter": """
        int tick(void){static int x=5;return ++x;}
        int main(void){int a=tick();int b=tick();return 10*a+b;}
    """,
    "static_packed": "static struct X {unsigned a:3,b:5;} x={3,5}; int main(void){return x.a+x.b;}",
    "static_braced": "static int x={3};int main(void){return x;}",
    "static_enum": "enum {N=2}; static int x[]={[N]=N+1}; int main(void){return sizeof(x)+x[2];}",
    "static_addend": "static int x[4]; static int *p=x+2; int main(void){return p==&x[2];}",
    "static_address": "static int x=7; static int *p=&x; int main(void){return p==&x;}",
    "static_literal": 'static const char *p="hello"; int main(void){return p[1];}',
    "static_array": 'static const char *p[]={"abc","def"}; int main(void){return p[1][0];}',
    "static_bits": "static unsigned v[2]={1U<<5,1+2}; int main(void){return v[0]+v[1];}",
    "static_designated": "struct S{int a,b;}; static struct S s={.b=7,.a=3}; int main(void){return s.a+10*s.b;}",
    "macro_function_alias": """
        #define APPLY ADD
        #define ADD SUM
        #define SUM(a,b) ((a)+(b))
        int main(void){int n=5;return APPLY (n,3)*2;}
    """,
    "override_zero_designator": """
        int main(void){
            struct S {int x,y;} a[3] = {{1,2},[1]={7,9},[2]={3,4},[1]={0}};
            return a[0].y + a[1].x + a[1].y + a[2].x;
        }
    """,
    "static_fp": "static double x=1.5; int main(void){return x==1.5;}",
    "static_index": "static unsigned char x[8]={[5]=42,[2]=7}; int main(void){return x[5]+x[2]+x[3];}",
    "static_partial": "static int a[4]={1,2}; int main(void){return a[0]+a[1]+a[2]+a[3];}",
    "enum_init": "enum {K=2}; int main(void){int a[3]={[K]=17};return a[2];}",
    "u64ret": "unsigned long long f(void){return 9223372036854775808ULL;} int main(void){return f()!=0;}",
    "fn_ptr": "static int f(int x){return x+2;} int main(void){int (*p)(int)=f;return p(2);}",
    "fn_ptr_global": "static int f(int x){return x+2;} static int (*p)(int)=f; int main(void){return p(2);}",
    "volatile_member": "typedef struct{volatile int k;} T; int main(void){T x={3};x.k=x.k;return x.k;}",
    "char_inc": "int f(unsigned char x){return ++x;} int main(void){return f(255)==0;}",
    "small_arg": "int f(unsigned char c){return c;} int main(void){return f(257)==1;}",
    "unsigned_arg": "unsigned long f(unsigned x){return x;} int main(void){return f(-1)==4294967295UL;}",
    "unsigned_compare": "int f(unsigned short x){return x < -1;} int main(void){return f(2);}",
    "short_promote": "int f(unsigned short x){return ~x==-3;} int main(void){return f(2);}",
    "mixed_widen": "long f(unsigned a,int b){return a+b;} int main(void){return f(1U,-2)==4294967295L;}",
    "wide_div": "unsigned long f(unsigned n){return (n+4294967295U)/2U;} int main(void){return f(3)==1;}",
    "implicit_double": "double f(double d){return d+1.0;} int main(void){return f(2)==3.0;}",
    "ret_double": "double f(void){return 5;} int main(void){return f()==5.0;}",
    "mixed_double": "double f(int i,double d){return i+d;} int main(void){return f(3,1.5)==4.5;}",
    "const_spill": """
        int f(int a,int b,int c,int d,int e,int f,int g,int h,long i,int j){return i==7 && j==8;}
        int main(void){return f(1,2,3,4,5,6,7,8,7,8);}
    """,
    "struct_return": """
        typedef struct{long a,b;} P;
        P f(long a){return (P){a,a+1};}
        int main(void){P p=f(3);return p.a+p.b;}
    """,
    "conditional_struct_return": """
        typedef struct {long a,b;} Pair;
        Pair fallback(void){Pair p={4,5};return p;}
        Pair choose(int n){Pair p[1]={{2,3}};return n==1 ? p[0] : fallback();}
        int main(void){Pair x=choose(1);Pair y=choose(0);return x.a+x.b+10*y.a+y.b;}
    """,
    "nested_untagged_member": """
        typedef struct {int tag; union {struct {long start, length;} number; long other;};} Op;
        int main(void){Op op; op.number.start=7; op.number.length=3; return 10*op.number.start+op.number.length;}
    """,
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


INVALID = {
    "undeclared": "int main(void){return missing;}",
    "bad_lvalue": "int main(void){1=2;return 0;}",
    "wrong_arity": "int f(int); int main(void){return f(1,2);}",
    "implicit_call": "int main(void){return mystery(2);}",
    "bad_deref": "int main(void){int n=4; return *n;}",
    "duplicate_case": "int f(int i){switch(i){case 1:return 0;case 1:return 2;}return 1;}",
    "duplicate_default": "int f(int i){switch(i){default:return 0;default:return 2;}}",
    "converted_case": "int f(unsigned i){switch(i){case -1:return 1;case 4294967295U:return 2;}return 0;}",
    "too_many_inits": "int a[2]={1,2,3};",
    "array_size": "int a[-1];",
    "bad_number": "int i=23zzz;",
    "bad_string": "char *p=4;",
    "incompatible": "int f(int a);double f(double a){return a;}",
    "bad_suffix": "int x=1UU;",
    "bad_break": "int main(void){break;return 2;}",
    "bad_continue": "int f(int i){switch(i){default:continue;}return 1;}",
    "bad_return": "int main(void){return;}",
}


def programs():
    for name, body in CASES.items():
        yield name, "int main(void) {" + body + "}"
    yield from PROGRAMS.items()
    for size in (15, 16, 17, 47, 48, 49, 65, 129, 257, 319):
        yield f"copy_tail{size}", f"""
            typedef struct {{unsigned char data[{size}];}} Block;
            int main(void){{
                Block a={{0}},b={{0}};
                for(int i=0;i<{size};++i)a.data[i]=(unsigned char)(i+3);
                b=a; a.data[0]=19;
                for(int i=0;i<{size};++i)if(b.data[i]!=(unsigned char)(i+3))return 1;
                return 0;
            }}
        """
    for size, fields, values in ((12, "int x,y,z", "1,2,3"), (16, "long x,y", "1,2"),
                                 (24, "long x,y,z", "1,2,3")):
        yield f"struct_copy{size}", f"""
            typedef struct {{ {fields}; }} T;
            int f(T x){{x.y=11;return x.y;}}
            int main(void){{T x={{{values}}};int n=f(x);return x.y+n;}}
        """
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


def check_switch_joins(asm):
    """Compare stack deltas on all paths through the single-function switch fixtures."""
    lines = [line.strip() for line in asm.splitlines() if line.strip()]
    labels = {line[:-1]: i for i, line in enumerate(lines) if line.endswith(":")}
    depths = {}
    pending = [(0, 0)]
    joins = 0
    while pending:
        i, depth = pending.pop()
        if i in depths:
            if depths[i] != depth:
                raise RuntimeError(f"{lines[i]} reached at stack depths {depths[i]} and {depth}")
            joins += 1
            continue
        depths[i] = depth
        line = lines[i]
        if line == "ret":
            continue
        if line.startswith("pushq "):
            depth += 8
        elif line.startswith("popq "):
            depth -= 8
        adjust = re.fullmatch(r"(sub|add)(?: sp, sp, #(\d+)|q \$(\d+), %rsp)", line)
        if adjust:
            depth += (1 if adjust[1] == "sub" else -1)*int(adjust[2] or adjust[3])
        jump = re.fullmatch(r"(j[a-z]+|b(?:\.[a-z]+)?) (\S+)", line)
        if jump:
            pending.append((labels[jump[2]], depth))
            if jump[1] in ("jmp", "b"):
                continue
        pending.append((i+1, depth))
    if not joins:
        raise RuntimeError("switch fixture did not exercise any control-flow joins")


def check_terminal_io(compiler, directory):
    master, slave = os.openpty()
    try:
        usage = subprocess.run([compiler], stdin=slave, capture_output=True, cwd=directory, timeout=5)
        if not usage.returncode or usage.stdout or b"Usage:" not in usage.stderr:
            raise RuntimeError("ncc should show usage instead of implicitly reading the terminal")
        obj = subprocess.run([compiler, "-c"], input=b"int x;\n", stdout=slave, stderr=subprocess.PIPE,
                             cwd=directory, timeout=5)
        if not obj.returncode or b"terminal" not in obj.stderr or select.select([master], [], [], 0)[0]:
            raise RuntimeError("ncc did not protect the terminal from binary output")
        os.write(master, b"int answer(void) { return 42; }\n\x04")
        explicit = subprocess.run([compiler, "--dump-ir", "-"], stdin=slave, capture_output=True,
                                  cwd=directory, timeout=5)
        if explicit.returncode or b"ret 42" not in explicit.stdout:
            raise RuntimeError("an explicit - should read interactive stdin")
    finally:
        os.close(master)
        os.close(slave)


def main():
    target = {("Darwin", "arm64"): "macos-aarch64",
              ("Linux", "x86_64"): "linux-x86_64"}.get((platform.system(), platform.machine()))
    if not target:
        sys.exit("Native differential tests require macOS arm64 or Linux x86-64")
    reference = os.environ.get("REFERENCE_CC", "cc")
    ncc = [sys.argv[1], "--target", target]
    if "--project-link" in sys.argv[2:]:
        if target != "macos-aarch64":
            sys.exit("The project-linked differential runner requires macOS arm64")
        ncc.extend(["--strict-integrated", "-nostdlib", "-Wl,--entry=_main"])
    failures = 0
    count = 0
    Path("tests/tmp").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir="tests/tmp") as root:
        directory = Path(root).resolve()
        check_terminal_io(Path(ncc[0]).resolve(), directory)
        for name, text in programs():
            source = directory / (name + ".c")
            source.write_text(text + "\n")
            expected = result([reference, "-std=gnu11", "-O2", source], directory / "reference")
            if name in ("switch_match", "switch_continue"):
                for arch in ("linux-x86_64", "linux-aarch64"):
                    check_switch_joins(assembly([ncc[0], "--target", arch], source))
            for flags in ([], ["-fno-inline"], ["-fno-constant-propagation"],
                          ["-fno-inline", "-fno-constant-propagation"]):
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
            if name == "volatile_read":
                asm = assembly(ncc, source)
                load = r"\bld(?:ur|r)sw x\d+," if target == "macos-aarch64" else r"\bmov(?:slq|l)\s+[^,\n]*\("
                if not re.search(load, asm):
                    print("missing discarded volatile read", asm, file=sys.stderr)
                    failures += 1
            if name == "wrap":
                default = assembly(ncc, source)
                for level in ("-O0", "-O2", "-Os"):
                    other = assembly([*ncc, level], source)
                    if not default or default != other:
                        sys.exit(f"{level} assembly differs from default")
        for name, text in INVALID.items():
            source = directory / (name + ".c")
            source.write_text(text + "\n")
            for flags in (["-fsyntax-only"], ["-c", "-o", source.with_suffix(".o")]):
                check = run([*ncc, *flags, source])
                if check.returncode <= 0 or not check.stderr or source.with_suffix(".o").exists():
                    print(name, *flags, "expected rejection:", check.returncode, check.stderr, file=sys.stderr)
                    failures += 1
    print(f"{count} native comparisons against {reference}; {2*len(INVALID)} diagnostic checks; {failures} failures")
    return int(failures != 0)


if __name__ == "__main__":
    sys.exit(main())
