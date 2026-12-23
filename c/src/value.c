/* value.c —— bigfrac 键的辅助：哈希 / 移动 / 拷贝 / 相等 / 格式化 / 解析。
 *
 * bigfrac_ty 已是 Q2 选定的「大整数对 + gcd 归一」规范表示（既约、den>0、
 * 符号在分子），所以相等可直接比肢、哈希可吃肢字节。
 */
#include "l2.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 分子/分母的位序列指纹：符号 + 肢数 + 肢内容。
 * 用 FNV-1a 64 混合。bigfrac 已约分，故同一有理数的肢表示唯一。 */
static uint64_t hash_bi(const bigint_bin_ty *b)
{
    uint64_t h = 1469598103934665603ULL;
    h = (h ^ (uint64_t)b->sign) * 1099511628211ULL;
    h = (h ^ (uint64_t)b->len) * 1099511628211ULL;
    for (size_t i = 0; i < b->len; i++) {
        h = (h ^ b->limbs[i]) * 1099511628211ULL;
    }
    return h;
}

uint64_t l2_hash_frac(const bigfrac_ty *v)
{
    uint64_t h = hash_bi(&v->num);
    h = (h ^ (hash_bi(&v->den) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2)));
    return h;
}

void l2_move_frac(bigfrac_ty *dst, bigfrac_ty *src)
{
    bigfrac_free(dst);                    /* 先释放 dst 旧资源，再接管 src */
    *dst = *src;
    l2_frac_zero(src);
}

void l2_copy_frac(bigfrac_ty *dst, const bigfrac_ty *src)
{
    bigint_bin_copy(&dst->num, &src->num);
    bigint_bin_copy(&dst->den, &src->den);
}

int l2_frac_eq(const bigfrac_ty *a, const bigfrac_ty *b)
{
    return bigint_bin_cmp(&a->num, &b->num) == 0 &&
           bigint_bin_cmp(&a->den, &b->den) == 0;
}

void l2_set_i64(bigfrac_ty *v, int64_t num, int64_t den)
{
    bigint_bin_ty n, d;
    bigint_bin_init(&n);
    bigint_bin_init(&d);
    bigint_bin_from_i64(&n, num);
    bigint_bin_from_i64(&d, den);
    bigfrac_from_ints(v, &n, &d);
    bigint_bin_free(&n);
    bigint_bin_free(&d);
}

bool l2_frac_is_int(const bigfrac_ty *v)
{
    return v->den.len == 1 && v->den.limbs[0] == 1u;
}

bool l2_frac_is_zero(const bigfrac_ty *v)
{
    return v->num.sign == BIGINT_SIGN_ZERO_E;
}

size_t l2_frac_str(const bigfrac_ty *v, char *buf, size_t cap)
{
    size_t pos = 0;
    size_t need = 0;
    /* 分子 */
    bigint_bin_to_str(&v->num, 10, NULL, 0, &need);
    if (need + 1 > cap) {
        if (cap) buf[0] = '\0';
        return 0;
    }
    bigint_bin_to_str(&v->num, 10, buf, cap, NULL);
    pos = strlen(buf);
    if (!l2_frac_is_int(v)) {
        if (pos + 1 >= cap) { buf[0] = '\0'; return 0; }
        buf[pos++] = '/';
        size_t dn = 0;
        bigint_bin_to_str(&v->den, 10, NULL, 0, &dn);
        if (pos + dn >= cap) { buf[0] = '\0'; return 0; }
        bigint_bin_to_str(&v->den, 10, buf + pos, cap - pos, NULL);
        pos = strlen(buf);
    }
    if (pos < cap) buf[pos] = '\0';
    return pos;
}

char *l2_frac_str_dyn(const bigfrac_ty *v)
{
    size_t n1 = 0, n2 = 0;
    bigint_bin_to_str(&v->num, 10, NULL, 0, &n1);
    bigint_bin_to_str(&v->den, 10, NULL, 0, &n2);
    size_t cap = n1 + n2 + 2;
    char *buf = (char *)malloc(cap + 1);
    if (!buf) return NULL;
    bigint_bin_to_str(&v->num, 10, buf, cap, NULL);
    if (!l2_frac_is_int(v)) {
        size_t pos = strlen(buf);
        buf[pos++] = '/';
        bigint_bin_to_str(&v->den, 10, buf + pos, cap - pos, NULL);
    }
    return buf;
}

bool l2_frac_abs_gt(const bigfrac_ty *v, const bigint_bin_ty *lim)
{
    /* |num/den| > lim  ⟺  |num| > lim*den （den>0） */
    bigint_bin_ty an, prod, t;
    bigint_bin_init(&an);
    bigint_bin_init(&prod);
    bigint_bin_init(&t);
    bigint_bin_copy(&an, &v->num);
    bigint_bin_abs(&an);
    bigint_bin_mul(&prod, lim, &v->den);
    int c = bigint_bin_cmp(&an, &prod);
    bigint_bin_free(&an);
    bigint_bin_free(&prod);
    bigint_bin_free(&t);
    return c > 0;
}

bool l2_frac_bits_le(const bigfrac_ty *v, size_t bits)
{
    return bigint_bin_bit_len(&v->num) <= bits &&
           bigint_bin_bit_len(&v->den) <= bits;
}

/* Fraction 风格解析：整数、p/q、小数（含 .5 / 5.）、科学计数 1e3。
 * Python 的 Fraction 还接受纯小数与分数；numextend 的 bigfrac_from_str
 * 覆盖 p、p/q、小数三种，科学计数在这里拆成 (尾数)×10^e 补上。 */
bool l2_frac_parse(bigfrac_ty *v, const char *s)
{
    const char *e = NULL;
    for (const char *p = s; *p; p++) {
        if (*p == 'e' || *p == 'E') { e = p; break; }
    }
    if (!e) {
        return bigfrac_from_str(v, s, NULL) == BIGFRAC_OK_E;
    }
    /* 尾数 × 10^exp：走 bigfrac_mul，自动约分保持既约不变式。 */
    size_t mant_len = (size_t)(e - s);
    char *mant = (char *)malloc(mant_len + 1);
    if (!mant) return false;
    memcpy(mant, s, mant_len);
    mant[mant_len] = '\0';
    bigfrac_ty base;
    bigfrac_init(&base);
    bool okp = bigfrac_from_str(&base, mant, NULL) == BIGFRAC_OK_E;
    free(mant);
    if (!okp) { bigfrac_free(&base); return false; }
    long exp10 = strtol(e + 1, NULL, 10);
    bigint_bin_ty ten, scale;
    bigint_bin_init(&ten);
    bigint_bin_init(&scale);
    bigint_bin_from_u64(&ten, 10);
    bigint_bin_pow(&scale, &ten, (uint64_t)(exp10 >= 0 ? exp10 : -exp10));
    bigint_bin_free(&ten);
    bigfrac_ty f;
    bigfrac_init(&f);
    bigint_bin_ty one;
    bigint_bin_init(&one);
    bigint_bin_from_u64(&one, 1);
    if (exp10 >= 0) {
        bigfrac_from_ints(&f, &scale, &one);   /* 10^e / 1 */
    } else {
        bigfrac_from_ints(&f, &one, &scale);   /* 1 / 10^{|e|} */
    }
    bigint_bin_free(&one);
    bigfrac_ty q;
    bigfrac_init(&q);
    bigfrac_mul(&q, &base, &f);                /* 自动约分 */
    bigint_bin_free(&scale);
    bigfrac_free(&f);
    bigfrac_free(&base);
    l2_move_frac(v, &q);
    return true;
}
