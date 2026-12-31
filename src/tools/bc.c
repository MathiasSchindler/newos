#include "platform.h"
#include "runtime.h"
#include "tool_util.h"
#include "math/bignum.h"

#define BC_MAX_SCALE 256
#define BC_MAX_VARS 128
#define BC_NAME_CAPACITY 32
#define BC_MAX_PARSE_DEPTH 128
#define BC_MAX_LOOP_ITERATIONS 10000ULL

/* One base-10^9 digit fits inline. Larger magnitudes are immutable for the
   duration of an expression; variables own their saved digits separately. */
typedef struct {
    union {
        unsigned int digit;
        const unsigned int *digits;
    };
    unsigned int length : 31;
    unsigned int negative : 1;
    int scale;
} BcValue;

typedef struct {
    char name[BC_NAME_CAPACITY];
    BcValue value;
    ToolByteBuffer storage;
} BcVar;

typedef struct {
    BcVar vars[BC_MAX_VARS];
    size_t var_count;
    int scale_setting;
    int ibase_setting;
    int obase_setting;
    RtArena temporaries;
    RtArena statements;
    ToolArray code;
    ToolByteBuffer text;
    ToolOutputBuffer output;
} BcEnv;

typedef enum {
    BC_TOKEN_EOF = 0,
    BC_TOKEN_NUMBER,
    BC_TOKEN_IDENT,
    BC_TOKEN_NEWLINE,
    BC_TOKEN_SEMICOLON,
    BC_TOKEN_LPAREN,
    BC_TOKEN_RPAREN,
    BC_TOKEN_LBRACE,
    BC_TOKEN_RBRACE,
    BC_TOKEN_COMMA,
    BC_TOKEN_PLUS,
    BC_TOKEN_MINUS,
    BC_TOKEN_STAR,
    BC_TOKEN_SLASH,
    BC_TOKEN_PERCENT,
    BC_TOKEN_CARET,
    BC_TOKEN_ASSIGN,
    BC_TOKEN_EQ,
    BC_TOKEN_NE,
    BC_TOKEN_LT,
    BC_TOKEN_LE,
    BC_TOKEN_GT,
    BC_TOKEN_GE,
    BC_TOKEN_AND,
    BC_TOKEN_OR,
    BC_TOKEN_NOT,
    BC_TOKEN_IF,
    BC_TOKEN_ELSE,
    BC_TOKEN_WHILE,
    BC_TOKEN_FOR,
    BC_TOKEN_BREAK,
    BC_TOKEN_CONTINUE,
    BC_TOKEN_PRINT,
    BC_CALL
} BcTokenType;

typedef enum {
    BC_FLOW_NONE = 0,
    BC_FLOW_BREAK,
    BC_FLOW_CONTINUE
} BcFlowSignal;

typedef struct {
    BcTokenType type;
    size_t start;
    size_t length;
    char text[BC_NAME_CAPACITY];
} BcToken;

typedef struct {
    BcTokenType type;
    unsigned int arity;
    union {
        struct {
            const char *name;
            BcVar *binding;
        };
        struct {
            size_t start, length;
            int base;
            BcValue cached;
        } number;
    };
} BcOp;

typedef struct {
    size_t begin, end;
    int assigned;
} BcExpression;

typedef struct BcStatement BcStatement;
struct BcStatement {
    BcTokenType type;
    BcExpression init, expr, step;
    BcStatement *body, *otherwise, *next;
};

typedef struct {
    const char *text;
    size_t pos;
    int error;
    const char *message;
    BcEnv *env;
    BcToken token;
    int has_token;
    unsigned int nesting_depth;
    BcFlowSignal flow_signal;
} BcParser;

static BcValue bc_make_int(unsigned int value) {
    BcValue result = {0};
    result.digit = value;
    result.length = value != 0U;
    return result;
}

static void bc_set_error(BcParser *parser, const char *message) {
    if (!parser->error) {
        parser->error = 1;
        parser->message = message;
    }
}

static BcValue bc_error(BcParser *parser, const char *message) {
    bc_set_error(parser, message);
    return bc_make_int(0);
}

static BcValue bc_make_value_bn(BcParser *parser, const Bignum *bn, int scale) {
    BcValue value = bc_make_int(0);
    if (bn->length > 1U) {
        size_t size = bn->length * sizeof(*bn->digits);
        unsigned int *digits = rt_arena_alloc(&parser->env->temporaries, size);
        if (!digits) return bc_error(parser, "out of memory");
        memcpy(digits, bn->digits, size);
        value.digits = digits;
    } else if (bn->length) {
        value.digit = bn->digits[0];
    }
    value.length = bn->length;
    value.negative = bn->is_negative && bn->length;
    value.scale = scale;
    return value;
}

static void bc_unpack(BcValue value, Bignum *bn) {
    bn->length = value.length;
    bn->is_negative = value.negative;
    if (value.length > 1U) memcpy(bn->digits, value.digits, value.length * sizeof(*bn->digits));
    else if (value.length) bn->digits[0] = value.digit;
}

static BcValue bc_negate(BcValue value) {
    if (value.length) value.negative = !value.negative;
    return value;
}

static int bc_enter_nesting(BcParser *parser) {
    if (parser->nesting_depth >= BC_MAX_PARSE_DEPTH) {
        bc_set_error(parser, "nesting too deep");
        return -1;
    }
    parser->nesting_depth += 1U;
    return 0;
}

static void bc_leave_nesting(BcParser *parser) {
    if (parser->nesting_depth > 0U) {
        parser->nesting_depth -= 1U;
    }
}

static int bc_value_truth(BcValue value) {
    return value.length != 0U;
}

static BcValue bc_rescale(BcParser *parser, BcValue value, int target_scale) {
    Bignum result;
    if (value.scale == target_scale || !value.length) {
        value.scale = target_scale;
        return value;
    }
    bc_unpack(value, &result);
    if (bn_scale(&result, target_scale - value.scale, &result) != 0) {
        return bc_error(parser, "numeric overflow");
    }
    return bc_make_value_bn(parser, &result, target_scale);
}

static int bc_get_scale_setting(BcEnv *env) {
    return env->scale_setting;
}

static int bc_get_ibase_setting(BcEnv *env) {
    return env->ibase_setting;
}

static int bc_small(BcValue v) {
    return v.negative ? -(int)v.digit : (int)v.digit;
}

static BcValue bc_add_values(BcParser *parser, BcValue left, BcValue right) {
    if (left.length <= 1U && right.length <= 1U && left.scale == right.scale) {
        /* Two signed base-10^9 digits fit in a signed 32-bit sum. */
        int sum = bc_small(left) + bc_small(right);
        unsigned int n = (unsigned int)(sum < 0 ? -sum : sum);
        if (n < BN_DIGIT_BASE) {
            BcValue value = bc_make_int(n);
            value.negative = sum < 0;
            value.scale = left.scale;
            return value;
        }
    }
    int scale = left.scale > right.scale ? left.scale : right.scale;
    Bignum a, b, result;
    bc_unpack(bc_rescale(parser, left, scale), &a);
    bc_unpack(bc_rescale(parser, right, scale), &b);
    if (bn_add(&a, &b, &result) != 0) return bc_error(parser, "numeric overflow");
    return bc_make_value_bn(parser, &result, scale);
}

static BcValue bc_sub_values(BcParser *parser, BcValue left, BcValue right) {
    return bc_add_values(parser, left, bc_negate(right));
}

static BcValue bc_mul_values(BcParser *parser, BcValue left, BcValue right) {
    if (!left.scale && !right.scale && left.length <= 1U && right.length <= 1U) {
        unsigned long long product = (unsigned long long)left.digit * right.digit;
        if (product < BN_DIGIT_BASE) {
            BcValue value = bc_make_int((unsigned int)product);
            value.negative = product && left.negative != right.negative;
            return value;
        }
    }
    Bignum a, b, result;
    int scale = left.scale + right.scale;
    int target_scale = bc_get_scale_setting(parser->env);

    bc_unpack(left, &a);
    bc_unpack(right, &b);
    if (bn_multiply(&a, &b, &result) != 0) {
        bc_set_error(parser, "numeric overflow");
        return bc_make_int(0);
    }

    if (left.scale > target_scale) {
        target_scale = left.scale;
    }
    if (right.scale > target_scale) {
        target_scale = right.scale;
    }
    if (scale > target_scale) {
        if (bn_scale(&result, -(scale - target_scale), &result) != 0) {
            bc_set_error(parser, "numeric overflow");
            return bc_make_int(0);
        }
        scale = target_scale;
    }

    return bc_make_value_bn(parser, &result, scale);
}

static BcValue bc_divmod(BcParser *parser, BcValue left, BcValue right, int scale, int modulo) {
    Bignum a, b, quotient, remainder;
    int shift = scale + right.scale - left.scale;
    if (!right.length) return bc_error(parser, "division by zero");
    bc_unpack(left, &a);
    bc_unpack(right, &b);
    /* Align at max(scale(a), scale(b) + scale) to preserve the remainder. */
    if ((shift > 0 && bn_scale(&a, shift, &a) != 0) ||
        (shift < 0 && bn_scale(&b, -shift, &b) != 0)) {
        return bc_error(parser, "numeric overflow");
    }
    if (bn_divide(&a, &b, &quotient, &remainder) != 0) return bc_error(parser, "division error");
    if (!modulo) return bc_make_value_bn(parser, &quotient, scale);
    int remainder_scale = shift > 0 ? scale + right.scale : left.scale;
    if (remainder_scale > BN_MAX_DECIMAL_DIGITS) return bc_error(parser, "numeric overflow");
    return bc_make_value_bn(parser, &remainder, remainder_scale);
}

static BcValue bc_div_values_with_scale(BcParser *parser, BcValue left, BcValue right, int scale) {
    return bc_divmod(parser, left, right, scale, 0);
}

static BcValue bc_div_values(BcParser *parser, BcValue left, BcValue right) {
    return bc_divmod(parser, left, right, parser->env->scale_setting, 0);
}

static BcValue bc_mod_values(BcParser *parser, BcValue left, BcValue right) {
    return bc_divmod(parser, left, right, parser->env->scale_setting, 1);
}

static int bc_compare_values(BcParser *parser, BcValue left, BcValue right) {
    if (left.length <= 1U && right.length <= 1U && left.scale == right.scale)
        return bc_small(left) - bc_small(right);
    int scale = left.scale > right.scale ? left.scale : right.scale;
    Bignum a, b;
    bc_unpack(bc_rescale(parser, left, scale), &a);
    bc_unpack(bc_rescale(parser, right, scale), &b);
    return bn_compare(&a, &b);
}

static int bc_value_to_integer(BcParser *parser, BcValue value, long long *out) {
    Bignum integer;
    bc_unpack(bc_rescale(parser, value, 0), &integer);
    if (parser->error || bn_to_ll(&integer, out) != 0) {
        bc_set_error(parser, "conversion error");
        return -1;
    }

    return 0;
}

static int bc_value_to_exact_integer(BcParser *parser, BcValue value, Bignum *out) {
    BcValue integer = bc_rescale(parser, value, 0);
    if (value.scale && bc_compare_values(parser, value, integer) != 0) {
        bc_set_error(parser, "non-integer argument");
    }
    if (parser->error) return -1;
    bc_unpack(integer, out);
    return 0;
}

static BcValue bc_pow_values(BcParser *parser, BcValue base, BcValue exponent) {
    Bignum integer, factor, result;
    long long exp;
    int target = parser->env->scale_setting;
    if (bc_value_to_exact_integer(parser, exponent, &integer) != 0) return bc_make_int(0);
    if (bn_to_ll(&integer, &exp) != 0) return bc_error(parser, "exponent out of range");
    if (!exp) return bc_make_int(1);
    if (!base.length) {
        if (exp < 0) return bc_error(parser, "division by zero");
        return bc_rescale(parser, base, target);
    }
    unsigned long long power = exp < 0 ? 0ULL - (unsigned long long)exp : (unsigned long long)exp;
    bc_unpack(base, &factor);
    if (base.scale > target) target = base.scale;
    if (!base.scale) {
        target = 0;
    } else if (power <= (unsigned int)target / (unsigned int)base.scale) {
        target = (int)power * base.scale;
    }
    /* Trailing decimal zeros affect output scale, not the power's magnitude. */
    while (base.scale && factor.digits[0] % 10U == 0U) {
        if (bn_divide_digit(&factor, 10U, &factor, 0) != 0) return bc_error(parser, "numeric overflow");
        --base.scale;
    }
    if (base.scale && power > BN_MAX_DECIMAL_DIGITS / (unsigned int)base.scale) {
        return bc_error(parser, "numeric overflow");
    }
    int scale = (int)(power * (unsigned int)base.scale);
    if (bn_power(&factor, power, &result) != 0) return bc_error(parser, "numeric overflow");
    /* Truncate once, after exponentiation, never between squarings. */
    BcValue exact = bc_make_value_bn(parser, &result, scale);
    if (exp < 0) return bc_div_values(parser, bc_make_int(1), exact);
    return bc_rescale(parser, exact, target);
}

static BcValue bc_sqrt_value_with_scale(BcParser *parser, BcValue value, int requested_scale) {
    int target_scale;
    int exponent;
    Bignum scaled_value;
    Bignum root;

    if (value.negative) {
        bc_set_error(parser, "square root of negative value");
        return bc_make_int(0);
    }

    target_scale = requested_scale;
    if (target_scale < 0) target_scale = bc_get_scale_setting(parser->env);
    if (value.scale > target_scale) target_scale = value.scale;

    exponent = (target_scale * 2) - value.scale;

    bc_unpack(value, &scaled_value);
    if (bn_scale(&scaled_value, exponent, &scaled_value) != 0) {
        bc_set_error(parser, "numeric overflow");
        return bc_make_int(0);
    }
    if (bn_sqrt_floor(&scaled_value, &root) != 0) {
        bc_set_error(parser, "square root error");
        return bc_make_int(0);
    }

    return bc_make_value_bn(parser, &root, target_scale);
}

static BcValue bc_sqrt_value(BcParser *parser, BcValue value) {
    return bc_sqrt_value_with_scale(parser, value, -1);
}

static BcValue bc_length_value(BcValue value) {
    Bignum mantissa;
    size_t digits;
    if (!value.length && value.scale) return bc_make_int((unsigned int)value.scale);
    bc_unpack(value, &mantissa);
    bn_decimal_digit_count(&mantissa, &digits);
    return bc_make_int((unsigned int)digits);
}

static BcValue bc_scale_value(BcValue value) {
    return bc_make_int(value.scale);
}

static int bc_math_work_scale(BcParser *parser, BcValue value) {
    int scale = bc_get_scale_setting(parser->env);
    if (value.scale > scale && value.scale <= BC_MAX_SCALE) scale = value.scale;
    return scale + 12;
}

static const char BC_PI[] =
    "3141592653589793238462643383279502884197169399375105820974944592307816406"
    "28620899862803482534211706798214808651328230664709384460955058223172535940812848"
    "11174502841027019385211055596446229489549303819644288109756659334461284756482337"
    "86783165271201909145648566923460348610454326648213393607260249141273724587006606";

static BcValue bc_constant(BcParser *parser, const char *digits) {
    Bignum bn;
    if (bn_from_string(&bn, digits) != 0) return bc_error(parser, "invalid math constant");
    return bc_make_value_bn(parser, &bn, (int)rt_strlen(digits) - 1);
}

static BcValue bc_math_abs(BcValue value) {
    value.negative = 0;
    return value;
}

static BcValue bc_math_gcd(BcParser *parser, BcValue left, BcValue right) {
    Bignum left_integer;
    Bignum right_integer;
    Bignum result;

    if (bc_value_to_exact_integer(parser, left, &left_integer) != 0 ||
        bc_value_to_exact_integer(parser, right, &right_integer) != 0) {
        return bc_make_int(0);
    }
    if (bn_gcd(&left_integer, &right_integer, &result) != 0) {
        bc_set_error(parser, "gcd error");
        return bc_make_int(0);
    }
    return bc_make_value_bn(parser, &result, 0);
}

static BcValue bc_math_lcm(BcParser *parser, BcValue left, BcValue right) {
    Bignum left_integer;
    Bignum right_integer;
    Bignum result;

    if (bc_value_to_exact_integer(parser, left, &left_integer) != 0 ||
        bc_value_to_exact_integer(parser, right, &right_integer) != 0) {
        return bc_make_int(0);
    }
    if (bn_lcm(&left_integer, &right_integer, &result) != 0) {
        bc_set_error(parser, "lcm error");
        return bc_make_int(0);
    }
    return bc_make_value_bn(parser, &result, 0);
}

static BcValue bc_math_factorial(BcParser *parser, BcValue value) {
    Bignum integer;
    Bignum result;
    unsigned long long argument;

    if (bc_value_to_exact_integer(parser, value, &integer) != 0) {
        return bc_make_int(0);
    }
    if (integer.is_negative) {
        bc_set_error(parser, "factorial of negative value");
        return bc_make_int(0);
    }
    if (bn_to_ull(&integer, &argument) != 0 || argument > (unsigned long long)~0U) {
        bc_set_error(parser, "factorial argument out of range");
        return bc_make_int(0);
    }
    if (bn_factorial((unsigned int)argument, &result) != 0) {
        bc_set_error(parser, "numeric overflow");
        return bc_make_int(0);
    }
    return bc_make_value_bn(parser, &result, 0);
}

static BcValue bc_math_exp(BcParser *parser, BcValue value) {
    int target_scale = bc_get_scale_setting(parser->env);
    int work_scale = bc_math_work_scale(parser, value);
    int negative = value.negative;
    int halvings = 0;
    BcValue one = bc_make_int(1);
    BcValue two = bc_make_int(2);
    BcValue y = value;
    BcValue sum;
    BcValue term;
    int n;

    y.negative = 0;
    /* Squaring amplifies absolute error by the size of the result. */
    long long whole;
    if (bc_value_to_integer(parser, y, &whole) != 0) return bc_make_int(0);
    if (negative && whole > 3LL * (target_scale + 1)) return bc_rescale(parser, bc_make_int(0), target_scale);
    if (whole > 2LL * BN_MAX_DECIMAL_DIGITS) return bc_error(parser, "exponential argument out of range");
    if (!negative) work_scale += (int)(whole * 435 / 1000) + 1;
    while (bc_compare_values(parser, y, one) > 0 && !parser->error) {
        y = bc_div_values_with_scale(parser, y, two, work_scale);
        halvings += 1;
    }

    sum = bc_make_int(1);
    term = bc_make_int(1);
    for (n = 1; n <= work_scale + 32 && !parser->error; ++n) {
        BcValue divisor = bc_make_int(n);
        term = bc_mul_values(parser, term, y);
        term = bc_div_values_with_scale(parser, term, divisor, work_scale);
        if (!term.length) {
            break;
        }
        sum = bc_add_values(parser, sum, term);
    }

    if (n > work_scale + 32) return bc_error(parser, "exponential series did not converge");
    while (halvings > 0 && !parser->error) {
        sum = bc_mul_values(parser, sum, sum);
        halvings -= 1;
    }
    if (negative && !parser->error) {
        sum = bc_div_values_with_scale(parser, one, sum, work_scale);
    }
    return bc_rescale(parser, sum, target_scale);
}

static BcValue bc_math_log(BcParser *parser, BcValue value) {
    int target_scale = bc_get_scale_setting(parser->env);
    int work_scale = bc_math_work_scale(parser, value);
    BcValue one = bc_make_int(1);
    BcValue two = bc_make_int(2);
    BcValue three = bc_make_int(3);
    BcValue lower;
    BcValue upper;
    BcValue numerator;
    BcValue denominator;
    BcValue y;
    BcValue y_squared;
    BcValue term;
    BcValue sum;
    int multiplier = 1;
    int n;

    if (value.negative || !value.length) {
        bc_set_error(parser, "logarithm of non-positive value");
        return bc_make_int(0);
    }

    lower = bc_div_values_with_scale(parser, three, bc_make_int(4), work_scale);
    upper = bc_div_values_with_scale(parser, three, two, work_scale);
    while (!parser->error && multiplier < 1048576 &&
           (bc_compare_values(parser, value, lower) < 0 || bc_compare_values(parser, value, upper) > 0)) {
        value = bc_sqrt_value_with_scale(parser, value, work_scale);
        multiplier *= 2;
    }

    numerator = bc_sub_values(parser, value, one);
    denominator = bc_add_values(parser, value, one);
    y = bc_div_values_with_scale(parser, numerator, denominator, work_scale);
    y_squared = bc_mul_values(parser, y, y);
    term = y;
    sum = y;

    for (n = 3; n <= 2 * work_scale + 1 && !parser->error; n += 2) {
        BcValue divisor = bc_make_int(n);
        BcValue addend;
        term = bc_mul_values(parser, term, y_squared);
        if (!term.length) {
            break;
        }
        addend = bc_div_values_with_scale(parser, term, divisor, work_scale);
        sum = bc_add_values(parser, sum, addend);
    }

    sum = bc_mul_values(parser, sum, two);
    if (multiplier != 1) {
        sum = bc_mul_values(parser, sum, bc_make_int(multiplier));
    }
    return bc_rescale(parser, sum, target_scale);
}

static BcValue bc_math_reduce_angle(BcParser *parser, BcValue value, int work_scale) {
    BcValue pi = bc_constant(parser, BC_PI);
    BcValue two_pi = bc_mul_values(parser, pi, bc_make_int(2));
    if (value.length * BN_DIGIT_DECIMALS > (unsigned int)(value.scale + pi.scale - parser->env->scale_setting - 8)) {
        return bc_error(parser, "angle too large for requested precision");
    }
    value = bc_divmod(parser, value, two_pi, 0, 1);
    if (bc_compare_values(parser, value, pi) > 0) {
        value = bc_sub_values(parser, value, two_pi);
    } else if (bc_compare_values(parser, value, bc_negate(pi)) < 0) {
        value = bc_add_values(parser, value, two_pi);
    }
    return bc_rescale(parser, value, work_scale);
}

static BcValue bc_math_trig(BcParser *parser, BcValue value, int cosine) {
    int target_scale = bc_get_scale_setting(parser->env);
    int work_scale = target_scale + 8;
    BcValue x = bc_math_reduce_angle(parser, value, work_scale);
    BcValue half_pi = bc_div_values_with_scale(parser, bc_constant(parser, BC_PI), bc_make_int(2), work_scale);
    int negative = !cosine && x.negative;
    x = bc_math_abs(x);
    /* Evaluate near extrema using the complementary angle. */
    if (bc_compare_values(parser, x, half_pi) > 0) {
        x = bc_sub_values(parser, bc_add_values(parser, half_pi, half_pi), x);
        if (cosine) negative = 1;
    }
    if (bc_compare_values(parser, bc_add_values(parser, x, x), half_pi) > 0) {
        x = bc_sub_values(parser, half_pi, x);
        cosine = !cosine;
    }
    BcValue x_squared = bc_mul_values(parser, x, x);
    BcValue term = cosine ? bc_make_int(1) : x;
    BcValue sum = term;
    int n;

    for (n = cosine ? 2 : 3; n <= 256 && !parser->error; n += 2) {
        BcValue divisor = bc_make_int((unsigned int)((n - 1) * n));
        term = bc_mul_values(parser, term, x_squared);
        term = bc_negate(bc_div_values_with_scale(parser, term, divisor, work_scale));
        if (!term.length) break;
        sum = bc_add_values(parser, sum, term);
    }
    return bc_rescale(parser, negative ? bc_negate(sum) : sum, target_scale);
}

static BcValue bc_math_atan(BcParser *parser, BcValue value) {
    int target_scale = bc_get_scale_setting(parser->env);
    int work_scale = bc_math_work_scale(parser, value);
    int negative = value.negative;
    int inverted = 0;
    int reduced = 0;
    BcValue one = bc_make_int(1);
    BcValue x = bc_math_abs(value);
    BcValue x_squared;
    BcValue term;
    BcValue sum;
    int n;

    if (bc_compare_values(parser, x, one) > 0) {
        x = bc_div_values_with_scale(parser, one, x, work_scale);
        inverted = 1;
    }
    x = bc_rescale(parser, x, work_scale);
    if (bc_compare_values(parser, x, bc_div_values_with_scale(parser, one, bc_make_int(2), work_scale)) > 0 && !parser->error) {
        BcValue x_squared = bc_mul_values(parser, x, x);
        BcValue radical;
        BcValue denominator;

        radical = bc_sqrt_value_with_scale(parser, bc_add_values(parser, one, x_squared), work_scale);
        denominator = bc_add_values(parser, one, radical);
        x = bc_div_values_with_scale(parser, x, denominator, work_scale);
        reduced = 1;
    }
    x_squared = bc_mul_values(parser, x, x);
    term = x;
    sum = x;

    for (n = 3; n <= 4 * work_scale && !parser->error; n += 2) {
        BcValue divisor = bc_make_int(n);
        BcValue addend;
        term = bc_mul_values(parser, term, x_squared);
        if (!term.length) {
            break;
        }
        addend = bc_div_values_with_scale(parser, term, divisor, work_scale);
        if ((n / 2) % 2) addend = bc_negate(addend);
        sum = bc_add_values(parser, sum, addend);
    }

    if (inverted && !parser->error) {
        BcValue pi_over_two = bc_div_values_with_scale(parser, bc_constant(parser, BC_PI), bc_make_int(2), work_scale);
        if (reduced) {
            sum = bc_mul_values(parser, sum, bc_make_int(2));
        }
        sum = bc_sub_values(parser, pi_over_two, sum);
    } else if (reduced) {
        sum = bc_mul_values(parser, sum, bc_make_int(2));
    }
    if (negative) {
        sum = bc_negate(sum);
    }
    return bc_rescale(parser, sum, target_scale);
}

static BcValue bc_math_bessel(BcParser *parser, BcValue order_value, BcValue value) {
    long long order_ll = 0;
    int target_scale = bc_get_scale_setting(parser->env);
    int work_scale = bc_math_work_scale(parser, value);
    int negative_order = 0;
    int order;
    int k;
    BcValue half = bc_div_values_with_scale(parser, value, bc_make_int(2), work_scale);
    BcValue factor = bc_make_int(1);
    BcValue term = bc_make_int(1);
    BcValue sum;

    Bignum order_integer;
    if (bc_value_to_exact_integer(parser, order_value, &order_integer) != 0) return bc_make_int(0);
    if (bn_to_ll(&order_integer, &order_ll) != 0) return bc_error(parser, "bessel order out of range");
    if (order_ll < -64 || order_ll > 64) return bc_error(parser, "bessel order out of range");
    if (order_ll < 0) {
        negative_order = 1;
        order_ll = -order_ll;
    }
    order = (int)order_ll;

    for (k = 1; k <= order && !parser->error; ++k) {
        term = bc_mul_values(parser, term, half);
        term = bc_div_values_with_scale(parser, term, bc_make_int(k), work_scale);
    }
    sum = term;
    factor = bc_mul_values(parser, half, half);
    factor = bc_negate(factor);

    for (k = 1; k <= 256 && !parser->error; ++k) {
        BcValue divisor = bc_make_int((unsigned int)(k * (order + k)));
        term = bc_mul_values(parser, term, factor);
        term = bc_div_values_with_scale(parser, term, divisor, work_scale);
        if (!term.length) {
            break;
        }
        sum = bc_add_values(parser, sum, term);
    }
    if (k > 256) return bc_error(parser, "bessel series did not converge");
    if (negative_order && (order % 2) != 0) {
        sum = bc_negate(sum);
    }
    return bc_rescale(parser, sum, target_scale);
}


static char bc_digit_char(int value) {
    static const char digits[] = "0123456789ABCDEF";

    if (value < 0 || value >= 16) {
        return '?';
    }
    return digits[value];
}

static size_t bc_find_var_index(BcEnv *env, const char *name) {
    size_t i;

    for (i = 0; i < env->var_count; ++i) {
        if (rt_strcmp(env->vars[i].name, name) == 0) {
            return i;
        }
    }

    return env->var_count;
}

static BcVar *bc_resolve(BcEnv *env, BcOp *op) {
    if (!op->binding) {
        size_t index = bc_find_var_index(env, op->name);
        if (index < env->var_count) op->binding = &env->vars[index];
    }
    return op->binding;
}

static BcValue bc_get_var(BcParser *parser, BcOp *op) {
    BcEnv *env = parser->env;
    BcVar *variable = bc_resolve(env, op);
    if (!variable) return bc_make_int(0);
    BcValue value = variable->value;
    if (value.length > 1U) {
        /* An assignment later in the same expression may overwrite this variable. */
        size_t bytes = value.length * sizeof(*value.digits);
        unsigned int *digits = rt_arena_alloc(&env->temporaries, bytes);
        if (!digits) return bc_error(parser, "out of memory");
        memcpy(digits, value.digits, bytes);
        value.digits = digits;
    }
    return value;
}

static void bc_store_var(BcParser *parser, const char *name, BcValue value) {
    size_t index;

    if (rt_strcmp(name, "scale") == 0) {
        long long ivalue = 0;

        if (bc_value_to_integer(parser, value, &ivalue) != 0) {
            return;
        }
        if (ivalue < 0 || ivalue > BC_MAX_SCALE) {
            bc_set_error(parser, "scale out of range");
            return;
        }
        value = bc_make_int(ivalue);
        parser->env->scale_setting = (int)ivalue;
    } else if (rt_strcmp(name, "ibase") == 0 || rt_strcmp(name, "obase") == 0) {
        long long ivalue = 0;

        if (bc_value_to_integer(parser, value, &ivalue) != 0) {
            return;
        }
        if (ivalue < 2 || ivalue > 16) {
            bc_set_error(parser, "base out of range");
            return;
        }
        value = bc_make_int(ivalue);
        if (rt_strcmp(name, "ibase") == 0) {
            parser->env->ibase_setting = (int)ivalue;
        } else {
            parser->env->obase_setting = (int)ivalue;
        }
    }

    index = bc_find_var_index(parser->env, name);
    if (index == parser->env->var_count) {
        if (parser->env->var_count >= BC_MAX_VARS) {
            bc_set_error(parser, "too many variables");
            return;
        }
        rt_copy_string(parser->env->vars[index].name, sizeof(parser->env->vars[index].name), name);
        parser->env->var_count += 1;
    }

    BcVar *variable = &parser->env->vars[index];
    if (value.length > 1U) {
        variable->storage.size = 0U;
        if (tool_byte_buffer_append(&variable->storage, value.digits, value.length * sizeof(*value.digits)) != 0) {
            bc_set_error(parser, "out of memory");
            return;
        }
        value.digits = (const unsigned int *)variable->storage.data;
    }
    variable->value = value;
}

static void bc_env_init(BcParser *parser, int math_mode) {
    BcEnv *env = parser->env;
    rt_arena_init(&env->temporaries, 0U);
    rt_arena_init(&env->statements, 0U);
    tool_array_init(&env->code, sizeof(BcOp));
    tool_output_buffer_init(&env->output, 1);
    bc_store_var(parser, "scale", bc_make_int(math_mode ? 32 : 0));
    bc_store_var(parser, "ibase", bc_make_int(10));
    bc_store_var(parser, "obase", bc_make_int(10));
    bc_store_var(parser, "last", bc_make_int(0));
    if (math_mode) {
        bc_store_var(parser, "pi", bc_rescale(parser, bc_constant(parser, BC_PI), 72));
        bc_store_var(parser, "e", bc_constant(parser, "2718281828459045235360287471352662497757247093699959574966967627724076630"));
    }
}

static void bc_skip_ignored(BcParser *parser) {
    for (;;) {
        while (parser->text[parser->pos] == ' ' || parser->text[parser->pos] == '\t' ||
               parser->text[parser->pos] == '\r' || parser->text[parser->pos] == '\v' ||
               parser->text[parser->pos] == '\f') {
            parser->pos += 1;
        }

        if (parser->text[parser->pos] == '#') {
            while (parser->text[parser->pos] != '\0' && parser->text[parser->pos] != '\n') {
                parser->pos += 1;
            }
            continue;
        }

        if (parser->text[parser->pos] == '/' && parser->text[parser->pos + 1] == '/') {
            parser->pos += 2;
            while (parser->text[parser->pos] != '\0' && parser->text[parser->pos] != '\n') {
                parser->pos += 1;
            }
            continue;
        }

        if (parser->text[parser->pos] == '/' && parser->text[parser->pos + 1] == '*') {
            parser->pos += 2;
            while (parser->text[parser->pos] != '\0' &&
                   !(parser->text[parser->pos] == '*' && parser->text[parser->pos + 1] == '/')) {
                parser->pos += 1;
            }
            if (parser->text[parser->pos] == '\0') {
                bc_set_error(parser, "unterminated comment");
                return;
            }
            parser->pos += 2;
            continue;
        }

        break;
    }
}

static void bc_read_token(BcParser *parser) {
    static const unsigned char punctuation[] = {
        ['\n'] = BC_TOKEN_NEWLINE, [';'] = BC_TOKEN_SEMICOLON,
        ['('] = BC_TOKEN_LPAREN, [')'] = BC_TOKEN_RPAREN,
        ['{'] = BC_TOKEN_LBRACE, ['}'] = BC_TOKEN_RBRACE,
        [','] = BC_TOKEN_COMMA, ['+'] = BC_TOKEN_PLUS, ['-'] = BC_TOKEN_MINUS,
        ['*'] = BC_TOKEN_STAR, ['/'] = BC_TOKEN_SLASH, ['%'] = BC_TOKEN_PERCENT,
        ['^'] = BC_TOKEN_CARET
    };
    char ch;

    if (parser->has_token || parser->error) {
        return;
    }

    bc_skip_ignored(parser);
    if (parser->error) {
        return;
    }

    ch = parser->text[parser->pos];
    parser->token.start = parser->pos;
    parser->token.text[0] = '\0';

    if (ch == '\0') {
        parser->token.type = BC_TOKEN_EOF;
    } else if ((unsigned char)ch < sizeof(punctuation) && punctuation[(unsigned char)ch]) {
        ++parser->pos;
        parser->token.type = (BcTokenType)punctuation[(unsigned char)ch];
    } else if (ch == '!' || ch == '=' || ch == '<' || ch == '>') {
        int equals = parser->text[parser->pos + 1U] == '=';
        parser->pos += equals ? 2U : 1U;
        if (ch == '!') parser->token.type = equals ? BC_TOKEN_NE : BC_TOKEN_NOT;
        if (ch == '=') parser->token.type = equals ? BC_TOKEN_EQ : BC_TOKEN_ASSIGN;
        if (ch == '<') parser->token.type = equals ? BC_TOKEN_LE : BC_TOKEN_LT;
        if (ch == '>') parser->token.type = equals ? BC_TOKEN_GE : BC_TOKEN_GT;
    } else if (ch == '&' && parser->text[parser->pos + 1] == '&') {
        parser->pos += 2;
        parser->token.type = BC_TOKEN_AND;
    } else if (ch == '|' && parser->text[parser->pos + 1] == '|') {
        parser->pos += 2;
        parser->token.type = BC_TOKEN_OR;
    } else if ((ch >= '0' && ch <= '9') ||
               (ch >= 'A' && ch <= 'F') || ch == '.') {
        int saw_dot = 0;
        for (;;) {
            ch = parser->text[parser->pos];
            if (ch == '.' && !saw_dot) {
                saw_dot = 1;
            } else if (!(ch >= '0' && ch <= '9') && !(ch >= 'A' && ch <= 'F') &&
                       (!(ch >= 'a' && ch <= 'f') || (ch == 'e' && !rt_strncmp(parser->text + parser->pos, "else", 4)))) {
                break;
            }
            ++parser->pos;
        }
        parser->token.length = parser->pos - parser->token.start;
        if (parser->token.length == (size_t)saw_dot) bc_set_error(parser, "invalid number");
        parser->token.type = BC_TOKEN_NUMBER;
    } else if (tool_ascii_is_identifier_start(ch)) {
        size_t used = 0;

        while (tool_ascii_is_identifier_char(parser->text[parser->pos])) {
            if (used + 1 >= sizeof(parser->token.text)) {
                bc_set_error(parser, "identifier too long");
                return;
            }
            parser->token.text[used++] = parser->text[parser->pos++];
        }
        parser->token.text[used] = '\0';

        if (rt_strcmp(parser->token.text, "if") == 0) {
            parser->token.type = BC_TOKEN_IF;
        } else if (rt_strcmp(parser->token.text, "else") == 0) {
            parser->token.type = BC_TOKEN_ELSE;
        } else if (rt_strcmp(parser->token.text, "while") == 0) {
            parser->token.type = BC_TOKEN_WHILE;
        } else if (rt_strcmp(parser->token.text, "for") == 0) {
            parser->token.type = BC_TOKEN_FOR;
        } else if (rt_strcmp(parser->token.text, "break") == 0) {
            parser->token.type = BC_TOKEN_BREAK;
        } else if (rt_strcmp(parser->token.text, "continue") == 0) {
            parser->token.type = BC_TOKEN_CONTINUE;
        } else if (rt_strcmp(parser->token.text, "print") == 0) {
            parser->token.type = BC_TOKEN_PRINT;
        } else {
            parser->token.type = BC_TOKEN_IDENT;
        }
    } else {
        bc_set_error(parser, "syntax error");
        return;
    }

    parser->has_token = 1;
}

static BcToken *bc_peek_token(BcParser *parser) {
    bc_read_token(parser);
    if (parser->error) parser->token.type = BC_TOKEN_EOF;
    return &parser->token;
}

static BcToken bc_take_token(BcParser *parser) {
    BcToken token = *bc_peek_token(parser);
    parser->has_token = 0;
    return token;
}

static int bc_match(BcParser *parser, BcTokenType type) {
    if (bc_peek_token(parser)->type == type) {
        parser->has_token = 0;
        return 1;
    }
    return 0;
}

static int bc_expect(BcParser *parser, BcTokenType type, const char *message) {
    if (bc_peek_token(parser)->type != type) {
        bc_set_error(parser, message);
        return -1;
    }
    parser->has_token = 0;
    return 0;
}

static void bc_skip_statement_separators(BcParser *parser) {
    while (!parser->error) {
        BcTokenType type = bc_peek_token(parser)->type;

        if (type != BC_TOKEN_NEWLINE && type != BC_TOKEN_SEMICOLON) {
            break;
        }
        parser->has_token = 0;
    }
}

static BcValue bc_number(BcParser *parser, size_t start, size_t length) {
    const char *text = parser->text + start;
    unsigned int base = (unsigned int)bc_get_ibase_setting(parser->env);
    int scale = 0, fractional = 0;
    Bignum number;
    if (length == 1U) return bc_make_int((unsigned int)tool_hex_value(text[0]));
    if (length > BN_MAX_DECIMAL_DIGITS + 1U) return bc_error(parser, "numeric literal too long");

    ToolByteBuffer *digits = &parser->env->text;
    if (tool_byte_buffer_reserve(digits, length + 1U) != 0) return bc_error(parser, "out of memory");
    size_t used = 0U;
    unsigned int small = 0U;
    for (size_t i = 0; i < length; ++i) {
        if (text[i] == '.') {
            fractional = 1;
            continue;
        }
        int digit = tool_hex_value(text[i]);
        if (digit < 0 || (unsigned int)digit >= base) return bc_error(parser, "digit out of range for ibase");
        if (fractional && ++scale > BC_MAX_SCALE) return bc_error(parser, "literal scale out of range");
        digits->data[used++] = (unsigned char)text[i];
        if (base == 10U && used <= BN_DIGIT_DECIMALS) small = small * 10U + (unsigned int)digit;
    }
    if (base == 10U) {
        if (used <= BN_DIGIT_DECIMALS) {
            BcValue value = bc_make_int(small);
            value.scale = scale;
            return value;
        }
        digits->data[used] = '\0';
        if (bn_from_string(&number, (const char *)digits->data) != 0) return bc_error(parser, "numeric overflow");
    } else {
        bn_zero(&number);
        for (size_t i = 0; i < used; ++i) {
            unsigned long long carry = (unsigned int)tool_hex_value((char)digits->data[i]);
            for (unsigned int j = 0; j < number.length; ++j) {
                carry += (unsigned long long)number.digits[j] * base;
                number.digits[j] = (unsigned int)(carry % BN_DIGIT_BASE);
                carry /= BN_DIGIT_BASE;
            }
            if (carry) {
                if (number.length == BN_MAX_DIGITS) return bc_error(parser, "numeric overflow");
                number.digits[number.length++] = (unsigned int)carry;
            }
        }
        if (scale) {
            Bignum radix, divisor;
            bn_from_uint(&radix, base);
            if (bn_power(&radix, (unsigned int)scale, &divisor) != 0) return bc_error(parser, "numeric overflow");
            return bc_div_values_with_scale(parser, bc_make_value_bn(parser, &number, 0),
                                            bc_make_value_bn(parser, &divisor, 0), scale);
        }
    }
    return bc_make_value_bn(parser, &number, scale);
}

static BcValue bc_call(BcParser *parser, const char *name, unsigned int argc, const BcValue *args) {
    int bessel = !rt_strcmp(name, "j") || !rt_strcmp(name, "bessel");
    int gcd = !rt_strcmp(name, "gcd"), lcm = !rt_strcmp(name, "lcm");
    int min = !rt_strcmp(name, "min"), max = !rt_strcmp(name, "max");
    if (!argc || ((bessel || gcd || lcm || min || max) && argc != 2))
        return bc_error(parser, "missing function argument");
    BcValue arg = args[0];
    if (bessel) return bc_math_bessel(parser, arg, args[1]);
    if (gcd) return bc_math_gcd(parser, arg, args[1]);
    if (lcm) return bc_math_lcm(parser, arg, args[1]);
    if (min || max) {
        int cmp = bc_compare_values(parser, arg, args[1]);
        return (min ? cmp <= 0 : cmp >= 0) ? arg : args[1];
    }
    if (argc > 1) return bc_error(parser, "too many function arguments");
    if (!rt_strcmp(name, "sqrt")) return bc_sqrt_value(parser, arg);
    if (!rt_strcmp(name, "s") || !rt_strcmp(name, "sin")) return bc_math_trig(parser, arg, 0);
    if (!rt_strcmp(name, "c") || !rt_strcmp(name, "cos")) return bc_math_trig(parser, arg, 1);
    if (!rt_strcmp(name, "a") || !rt_strcmp(name, "atan")) return bc_math_atan(parser, arg);
    if (!rt_strcmp(name, "l") || !rt_strcmp(name, "ln") || !rt_strcmp(name, "log")) return bc_math_log(parser, arg);
    if (!rt_strcmp(name, "e") || !rt_strcmp(name, "exp")) return bc_math_exp(parser, arg);
    if (!rt_strcmp(name, "length")) return bc_length_value(arg);
    if (!rt_strcmp(name, "scale")) return bc_scale_value(arg);
    if (!rt_strcmp(name, "abs")) return bc_math_abs(arg);
    if (!rt_strcmp(name, "fact") || !rt_strcmp(name, "factorial")) return bc_math_factorial(parser, arg);
    return bc_error(parser, "unknown function");
}

static int bc_precedence(BcTokenType type) {
    switch (type) {
        case BC_TOKEN_OR: return 1;
        case BC_TOKEN_AND: return 2;
        case BC_TOKEN_EQ: case BC_TOKEN_NE: case BC_TOKEN_LT:
        case BC_TOKEN_LE: case BC_TOKEN_GT: case BC_TOKEN_GE: return 3;
        case BC_TOKEN_ASSIGN: return 4;
        case BC_TOKEN_PLUS: case BC_TOKEN_MINUS: return 5;
        case BC_TOKEN_STAR: case BC_TOKEN_SLASH: case BC_TOKEN_PERCENT: return 6;
        case BC_TOKEN_CARET: return 7;
        default: return 0;
    }
}

static BcValue bc_binary(BcParser *parser, BcTokenType type, BcValue left, BcValue right) {
    switch (type) {
        case BC_TOKEN_PLUS: return bc_add_values(parser, left, right);
        case BC_TOKEN_MINUS: return bc_sub_values(parser, left, right);
        case BC_TOKEN_STAR: return bc_mul_values(parser, left, right);
        case BC_TOKEN_SLASH: return bc_div_values(parser, left, right);
        case BC_TOKEN_PERCENT: return bc_mod_values(parser, left, right);
        case BC_TOKEN_CARET: return bc_pow_values(parser, left, right);
        case BC_TOKEN_AND: return bc_make_int(bc_value_truth(left) && bc_value_truth(right));
        case BC_TOKEN_OR: return bc_make_int(bc_value_truth(left) || bc_value_truth(right));
        default: break;
    }
    int cmp = bc_compare_values(parser, left, right);
    switch (type) {
        case BC_TOKEN_EQ: return bc_make_int(cmp == 0);
        case BC_TOKEN_NE: return bc_make_int(cmp != 0);
        case BC_TOKEN_LT: return bc_make_int(cmp < 0);
        case BC_TOKEN_LE: return bc_make_int(cmp <= 0);
        case BC_TOKEN_GT: return bc_make_int(cmp > 0);
        case BC_TOKEN_GE: return bc_make_int(cmp >= 0);
        default: return bc_error(parser, "invalid operator");
    }
}

static void bc_emit(BcParser *parser, BcTokenType type, unsigned int arity, const BcToken *token) {
    if (parser->error) return;
    BcOp *op = tool_array_append(&parser->env->code);
    if (!op) { bc_set_error(parser, "out of memory"); return; }
    op->type = type;
    op->arity = arity;
    if (type == BC_TOKEN_NUMBER) {
        op->number.start = token->start;
        op->number.length = token->length;
    } else if (token) {
        size_t length = rt_strlen(token->text) + 1U;
        char *name = rt_arena_alloc(&parser->env->statements, length);
        if (!name) { bc_set_error(parser, "out of memory"); return; }
        memcpy(name, token->text, length);
        op->name = name;
    }
}

/* Emit postfix instructions so long left-associative chains do not require
   recursive evaluation. Each recursive parse level adds at most one operand. */
static int bc_parse_binary(BcParser *parser, int minimum) {
    int assigned = 0;
    if (bc_enter_nesting(parser) != 0) return 0;
    BcToken token = bc_take_token(parser);
    if (token.type == BC_TOKEN_PLUS || token.type == BC_TOKEN_MINUS || token.type == BC_TOKEN_NOT) {
        bc_parse_binary(parser, bc_precedence(BC_TOKEN_CARET) + 1);
        if (token.type != BC_TOKEN_PLUS) bc_emit(parser, token.type, 1, 0);
    } else if (token.type == BC_TOKEN_IDENT && minimum <= bc_precedence(BC_TOKEN_ASSIGN) &&
               bc_match(parser, BC_TOKEN_ASSIGN)) {
        bc_parse_binary(parser, bc_precedence(BC_TOKEN_ASSIGN));
        bc_emit(parser, BC_TOKEN_ASSIGN, 1, &token);
        assigned = 1;
    } else if (token.type == BC_TOKEN_IDENT && bc_match(parser, BC_TOKEN_LPAREN)) {
        unsigned int argc = 0;
        if (bc_peek_token(parser)->type != BC_TOKEN_RPAREN) {
            do {
                if (++argc > 2) { bc_set_error(parser, "too many function arguments"); break; }
                bc_parse_binary(parser, 1);
            } while (bc_match(parser, BC_TOKEN_COMMA));
        }
        bc_expect(parser, BC_TOKEN_RPAREN, "missing ')'");
        bc_emit(parser, BC_CALL, argc, &token);
    } else if (token.type == BC_TOKEN_NUMBER || token.type == BC_TOKEN_IDENT) {
        bc_emit(parser, token.type, 0, &token);
    } else if (token.type == BC_TOKEN_LPAREN) {
        bc_parse_binary(parser, 1);
        bc_expect(parser, BC_TOKEN_RPAREN, "missing ')'");
    } else {
        bc_set_error(parser, "syntax error");
    }

    while (!parser->error) {
        BcTokenType type = bc_peek_token(parser)->type;
        int precedence = bc_precedence(type);
        if (precedence < minimum) break;
        if (type == BC_TOKEN_ASSIGN) {
            bc_set_error(parser, "invalid assignment");
            break;
        }
        parser->has_token = 0;
        bc_parse_binary(parser, precedence + (type != BC_TOKEN_CARET));
        bc_emit(parser, type, 2, 0);
        assigned = 0;
    }
    bc_leave_nesting(parser);
    return assigned;
}

static BcExpression bc_expression(BcParser *parser) {
    BcExpression expr;
    expr.begin = parser->env->code.count;
    expr.assigned = bc_parse_binary(parser, 1);
    expr.end = parser->env->code.count;
    return expr;
}

static const BcValue *bc_cached_operand(const BcOp *op, int base) {
    if (op->type == BC_TOKEN_IDENT && op->binding) return &op->binding->value;
    if (op->type == BC_TOKEN_NUMBER && op->number.base == base) return &op->number.cached;
    return 0;
}

static BcValue bc_evaluate(BcParser *parser, BcExpression expr) {
    BcEnv *env = parser->env;
    BcOp *code = (BcOp *)env->code.data;
    BcValue stack[BC_MAX_PARSE_DEPTH];
    size_t depth = 0;
    if (env->temporaries.blocks) rt_arena_reset(&env->temporaries);
    /* Two already-bound operands have no side effects. A settings assignment
       never gets a binding, and changing ibase invalidates cached literals. */
    size_t count = expr.end - expr.begin;
    if (!parser->error && (count == 3 || count == 4)) {
        BcOp *ops = code + expr.begin;
        if (ops[2].arity == 2 && ops[2].type != BC_CALL &&
            (count == 3 || (ops[3].type == BC_TOKEN_ASSIGN && ops[3].binding))) {
            const BcValue *x = bc_cached_operand(ops, env->ibase_setting);
            const BcValue *y = bc_cached_operand(ops + 1, env->ibase_setting);
            if (x && y && x->length <= 1U && y->length <= 1U) {
                BcValue result = bc_binary(parser, ops[2].type, *x, *y);
                if (count == 4 && !parser->error) {
                    if (result.length <= 1U) ops[3].binding->value = result;
                    else bc_store_var(parser, ops[3].name, result);
                }
                return result;
            }
        }
    }
    for (size_t i = expr.begin; i < expr.end && !parser->error; ++i) {
        BcOp *op = code + i;
        if (op->arity > depth || (depth == BC_MAX_PARSE_DEPTH && !op->arity))
            return bc_error(parser, "invalid expression depth");
        depth -= op->arity;
        BcValue *args = &stack[depth++];
        if (op->type == BC_TOKEN_NUMBER) {
            /* ibase may change between iterations. Only inline digits survive
               the temporary arena reset at the next expression boundary. */
            if (op->number.base == env->ibase_setting) *args = op->number.cached;
            else {
                *args = bc_number(parser, op->number.start, op->number.length);
                if (args->length <= 1U) {
                    op->number.cached = *args;
                    op->number.base = env->ibase_setting;
                }
            }
        } else if (op->type == BC_TOKEN_IDENT) *args = bc_get_var(parser, op);
        else if (op->type == BC_TOKEN_ASSIGN) {
            /* Ordinary variable slots never move. Settings must still go
               through validation, and large values need owned storage. */
            if (op->binding && args->length <= 1U) op->binding->value = *args;
            else {
                bc_store_var(parser, op->name, *args);
                if (!op->binding && rt_strcmp(op->name, "scale") && rt_strcmp(op->name, "ibase") &&
                    rt_strcmp(op->name, "obase")) bc_resolve(env, op);
            }
        }
        else if (op->type == BC_CALL) *args = bc_call(parser, op->name, op->arity, args);
        else if (op->arity == 2) *args = bc_binary(parser, op->type, args[0], args[1]);
        else if (op->type == BC_TOKEN_MINUS) *args = bc_negate(*args);
        else *args = bc_make_int(!bc_value_truth(*args));
    }
    return depth == 1 ? stack[0] : bc_error(parser, "invalid expression");
}

static int bc_format_decimal(BcValue value, ToolByteBuffer *text) {
    Bignum number;
    size_t scale = (size_t)value.scale;
    size_t capacity = value.length * BN_DIGIT_DECIMALS + scale + 4U;
    if (tool_byte_buffer_reserve(text, capacity) != 0) return -1;
    bc_unpack(value, &number);
    if (bn_to_string(&number, (char *)text->data, capacity) != 0) return -1;
    unsigned char *digits = text->data + value.negative;
    size_t length = rt_strlen((const char *)digits);
    if (scale) {
        if (length <= scale) {
            size_t padding = scale - length;
            memmove(digits + padding + 2U, digits, length + 1U);
            digits[0] = '0';
            digits[1] = '.';
            memset(digits + 2U, '0', padding);
            length = scale + 2U;
        } else {
            size_t point = length - scale;
            memmove(digits + point + 1U, digits + point, scale + 1U);
            digits[point] = '.';
            ++length;
        }
    }
    text->size = length + (size_t)value.negative;
    return 0;
}

static int bc_format_based(BcValue value, unsigned int base, ToolByteBuffer *text) {
    Bignum integer, fraction;
    unsigned int radix = base, width = 1U;
    size_t start = (size_t)value.negative;
    if (base == 10U) return bc_format_decimal(value, text);
    /* Four binary digits per decimal digit cover every supported output base. */
    if (tool_byte_buffer_reserve(text, 4U * (value.length * BN_DIGIT_DECIMALS + (size_t)value.scale) + 4U) != 0) return -1;
    bc_unpack(bc_math_abs(value), &fraction);
    if (bn_scale(&fraction, -value.scale, &integer) != 0) return -1;
    text->size = start;
    if (start) text->data[0] = '-';
    while (radix <= BN_DIGIT_BASE / base) {
        radix *= base;
        ++width;
    }
    do {
        unsigned int remainder;
        if (bn_divide_digit(&integer, radix, &integer, &remainder) != 0) return -1;
        for (unsigned int i = 0; i < width; ++i) {
            text->data[text->size++] = (unsigned char)bc_digit_char((int)(remainder % base));
            remainder /= base;
            if (!remainder && !integer.length) break;
        }
    } while (integer.length);
    for (size_t i = start, j = text->size - 1U; i < j; ++i, --j) {
        unsigned char tmp = text->data[i];
        text->data[i] = text->data[j];
        text->data[j] = tmp;
    }
    if (value.scale) {
        Bignum precision;
        unsigned int groups = ((unsigned int)value.scale + BN_DIGIT_DECIMALS - 1U) / BN_DIGIT_DECIMALS;
        int padding = (int)(groups * BN_DIGIT_DECIMALS) - value.scale;
        if (fraction.length > groups) fraction.length = groups;
        if (bn_scale(&fraction, padding, &fraction) != 0) return -1;
        if (fraction.length > groups) fraction.length = groups;
        bn_normalize(&fraction);
        bn_from_uint(&precision, 1U);
        text->data[text->size++] = '.';
        /* Emit the smallest k for which base^k >= 10^scale. */
        for (;;) {
            size_t digits;
            unsigned int digit = 0U;
            if (bn_multiply_digit(&fraction, base, &fraction) != 0 ||
                bn_multiply_digit(&precision, base, &precision) != 0) return -1;
            if (fraction.length > groups) {
                digit = fraction.digits[groups];
                fraction.length = groups;
                bn_normalize(&fraction);
            }
            text->data[text->size++] = (unsigned char)bc_digit_char((int)digit);
            bn_decimal_digit_count(&precision, &digits);
            if (digits > (size_t)value.scale) break;
        }
    }
    return tool_byte_buffer_terminate(text);
}

static void bc_print_value(BcParser *parser, BcValue value) {
    BcEnv *env = parser->env;
    ToolByteBuffer *text = &env->text;
    if (bc_format_based(value, (unsigned int)env->obase_setting, text) != 0) {
        bc_set_error(parser, "cannot format result");
        return;
    }
    if (tool_json_is_enabled()) {
        if (tool_json_begin_event(1, "bc", "stdout", "bc_result") != 0 ||
            rt_write_cstr(1, ",\"data\":{\"text\":") != 0 ||
            tool_json_write_string_n(1, (const char *)text->data, text->size) != 0 ||
            tool_json_field_uint(1, "scale", (unsigned int)value.scale) != 0 ||
            tool_json_field_uint(1, "obase", (unsigned int)env->obase_setting) != 0 ||
            rt_write_char(1, '}') != 0 || tool_json_end_event(1) != 0) {
            bc_set_error(parser, "failed to write output");
            return;
        }
    } else if (tool_output_buffer_write(&env->output, (const char *)text->data, text->size) != 0 ||
               tool_output_buffer_write_char(&env->output, '\n') != 0) {
        env->output.length = 0U;
        bc_set_error(parser, "failed to write output");
        return;
    }
    bc_store_var(parser, "last", value);
}

static int bc_statement_end(BcParser *parser) {
    BcTokenType type = bc_peek_token(parser)->type;
    if (type == BC_TOKEN_SEMICOLON || type == BC_TOKEN_NEWLINE ||
        type == BC_TOKEN_RBRACE || type == BC_TOKEN_EOF || type == BC_TOKEN_ELSE) return 1;
    bc_set_error(parser, "expected statement separator");
    return 0;
}

static BcStatement *bc_parse_statement(BcParser *parser) {
    if (parser->error || bc_enter_nesting(parser)) return 0;
    BcStatement *st = rt_arena_alloc(&parser->env->statements, sizeof(*st));
    if (!st) {
        bc_set_error(parser, "out of memory");
        bc_leave_nesting(parser);
        return 0;
    }
    rt_memset(st, 0, sizeof(*st));
    bc_skip_statement_separators(parser);
    BcTokenType type = st->type = bc_peek_token(parser)->type;
    if (type == BC_TOKEN_EOF || type == BC_TOKEN_RBRACE) {
        bc_set_error(parser, "missing statement");
    } else if (bc_match(parser, BC_TOKEN_LBRACE)) {
        BcStatement **next = &st->body;
        while (!parser->error) {
            bc_skip_statement_separators(parser);
            if (bc_match(parser, BC_TOKEN_RBRACE)) break;
            if (bc_peek_token(parser)->type == BC_TOKEN_EOF) {
                bc_set_error(parser, "missing '}'");
                break;
            }
            *next = bc_parse_statement(parser);
            if (!*next) break;
            next = &(*next)->next;
        }
    } else if (type == BC_TOKEN_IF || type == BC_TOKEN_FOR || type == BC_TOKEN_WHILE) {
        parser->has_token = 0;
        bc_expect(parser, BC_TOKEN_LPAREN, "missing '('");
        if (type == BC_TOKEN_FOR) {
            if (bc_peek_token(parser)->type != BC_TOKEN_SEMICOLON) st->init = bc_expression(parser);
            bc_expect(parser, BC_TOKEN_SEMICOLON, "missing ';'");
            if (bc_peek_token(parser)->type != BC_TOKEN_SEMICOLON) st->expr = bc_expression(parser);
            bc_expect(parser, BC_TOKEN_SEMICOLON, "missing ';'");
            if (bc_peek_token(parser)->type != BC_TOKEN_RPAREN) st->step = bc_expression(parser);
        } else st->expr = bc_expression(parser);
        bc_expect(parser, BC_TOKEN_RPAREN, "missing ')'");
        st->body = bc_parse_statement(parser);
        if (type == BC_TOKEN_IF && !parser->error) {
            BcParser after_body = *parser;
            bc_skip_statement_separators(parser);
            if (bc_match(parser, BC_TOKEN_ELSE)) st->otherwise = bc_parse_statement(parser);
            else if (!parser->error) *parser = after_body;
        }
    } else {
        if (type == BC_TOKEN_BREAK || type == BC_TOKEN_CONTINUE) parser->has_token = 0;
        else {
            if (type == BC_TOKEN_PRINT) parser->has_token = 0;
            st->expr = bc_expression(parser);
        }
        bc_statement_end(parser);
    }
    bc_leave_nesting(parser);
    return st;
}

static void bc_execute(BcParser *parser, const BcStatement *st) {
    for (; st && !parser->error && !parser->flow_signal; st = st->next) {
        if (st->type == BC_TOKEN_LBRACE) {
            bc_execute(parser, st->body);
        } else if (st->type == BC_TOKEN_IF) {
            int condition = bc_value_truth(bc_evaluate(parser, st->expr));
            bc_execute(parser, condition ? st->body : st->otherwise);
        } else if (st->type == BC_TOKEN_FOR || st->type == BC_TOKEN_WHILE) {
            if (st->init.end) bc_evaluate(parser, st->init);
            unsigned int iterations = 0;
            while (!parser->error) {
                if (st->expr.end && !bc_value_truth(bc_evaluate(parser, st->expr))) break;
                if (++iterations > BC_MAX_LOOP_ITERATIONS) {
                    bc_set_error(parser, "loop iteration limit exceeded");
                    break;
                }
                bc_execute(parser, st->body);
                BcFlowSignal flow = parser->flow_signal;
                parser->flow_signal = BC_FLOW_NONE;
                if (flow == BC_FLOW_BREAK || parser->error) break;
                if (st->step.end) bc_evaluate(parser, st->step);
            }
        } else if (st->type == BC_TOKEN_BREAK || st->type == BC_TOKEN_CONTINUE) {
            parser->flow_signal = st->type == BC_TOKEN_BREAK ? BC_FLOW_BREAK : BC_FLOW_CONTINUE;
        } else {
            BcValue value = bc_evaluate(parser, st->expr);
            if (!parser->error && (!st->expr.assigned || st->type == BC_TOKEN_PRINT))
                bc_print_value(parser, value);
        }
    }
}

static int bc_read_program(int argi, int argc, char **argv, ToolByteBuffer *input) {
    if (argi == argc) {
        char chunk[8192];
        long bytes;
        while ((bytes = platform_read(0, chunk, sizeof(chunk))) > 0) {
            if (tool_byte_buffer_append(input, chunk, (size_t)bytes) != 0) return -1;
        }
        if (bytes < 0) return -1;
    } else {
        for (int i = argi; i < argc; ++i) {
            if (i != argi && tool_byte_buffer_append_char(input, ' ') != 0) return -1;
            if (tool_byte_buffer_append_cstr(input, argv[i]) != 0) return -1;
        }
    }
    return tool_byte_buffer_terminate(input);
}

int main(int argc, char **argv) {
    ToolByteBuffer input = {0};
    BcEnv env = {0};
    BcParser parser = {0};
    ToolOptState opt;
    int math_mode = 0;
    int opt_result;

    tool_opt_init(&opt, argc, argv, tool_base_name(argv[0]), "[-l] [--json] [--] [program]");
    while ((opt_result = tool_opt_next(&opt)) == TOOL_OPT_FLAG) {
        if (rt_strcmp(opt.flag, "-l") == 0) {
            math_mode = 1;
        } else if (tool_ascii_is_digit(opt.flag[1]) || opt.flag[1] == '.' || opt.flag[1] == '(') {
            --opt.argi;
            break;
        } else {
            tool_write_error(opt.prog, "unknown option: ", opt.flag);
            tool_write_usage(opt.prog, opt.usage_suffix);
            return 1;
        }
    }
    if (opt_result == TOOL_OPT_HELP) {
        tool_write_usage(opt.prog, opt.usage_suffix);
        return 0;
    }
    if (opt_result == TOOL_OPT_ERROR) {
        return 1;
    }

    parser.env = &env;
    bc_env_init(&parser, math_mode);
    if (bc_read_program(opt.argi, argc, argv, &input) != 0) {
        bc_set_error(&parser, "failed to read input");
    } else {
        parser.text = (const char *)input.data;
        if (rt_strlen(parser.text) != input.size) bc_set_error(&parser, "NUL byte in program");
    }

    while (!parser.error) {
        bc_skip_statement_separators(&parser);
        if (bc_peek_token(&parser)->type == BC_TOKEN_EOF) {
            break;
        }
        if (bc_peek_token(&parser)->type == BC_TOKEN_RBRACE) {
            bc_set_error(&parser, "unexpected '}'");
            break;
        }
        env.code.count = 0;
        rt_arena_reset(&env.statements);
        BcStatement *statement = bc_parse_statement(&parser);
        bc_execute(&parser, statement);
        if (!parser.error && parser.flow_signal != BC_FLOW_NONE) {
            bc_set_error(&parser, parser.flow_signal == BC_FLOW_BREAK ? "break outside loop" : "continue outside loop");
            break;
        }
    }

    if (tool_output_buffer_flush(&env.output) != 0) bc_set_error(&parser, "failed to write output");
    tool_byte_buffer_free(&input);
    tool_byte_buffer_free(&env.text);
    for (size_t i = 0; i < env.var_count; ++i) tool_byte_buffer_free(&env.vars[i].storage);
    rt_arena_destroy(&env.temporaries);
    rt_arena_destroy(&env.statements);
    tool_array_free(&env.code);
    if (parser.error) {
        tool_write_error("bc", parser.message != 0 ? parser.message : "syntax error", 0);
        return 1;
    }

    return 0;
}
