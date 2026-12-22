/* render.c —— 表达式渲染与求值（复刻 render() / evaluate()）。
 *
 * 括号判定只用 prec[] 与 code：叶子 prec=ATOM(4) 使任何 p<4 都免括号，
 * 与 Python 里「叶子不加括号」的 `!= 'v'` 分支等价 —— PAD_L/PAD_R 由此同源。
 */
#include "l2.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

static const char OP_CH[6] = { 0, '+', '-', '*', '/', '^' };

/* dst = base ^ e（e 可为负；base 已既约 → 结果既约，分母恒正）。 */
static void frac_pow(bigfrac_ty *dst, const bigfrac_ty *base, int64_t e)
{
    uint64_t m = e < 0 ? (uint64_t)(-(e + 1)) + 1U : (uint64_t)e;
    bigint_bin_ty n, d;
    bigint_bin_init(&n);
    bigint_bin_init(&d);
    if (e < 0) {
        /* 负底符号由 bigint_bin_pow 处理，负分母由 from_ints 归一，勿重复取负 */
        bigint_bin_pow(&n, &base->den, m);
        bigint_bin_pow(&d, &base->num, m);
    } else {
        bigint_bin_pow(&n, &base->num, m);
        bigint_bin_pow(&d, &base->den, m);
    }
    bigfrac_from_ints(dst, &n, &d);
    bigint_bin_free(&n);
    bigint_bin_free(&d);
}

static size_t render_rec(const l2_pool_ty *p, int32_t node, char *buf)
{
    if (p->code[node] == L2_LEAF) {
        int32_t k = p->twos[node];
        for (int32_t i = 0; i < k; i++) buf[i] = '2';
        return (size_t)k;
    }
    int32_t code = p->code[node];
    int32_t l = p->left[node], r = p->right[node];
    int p0 = L2_OP_PREC[code];
    size_t pos = 0;
    /* 左孩子 */
    bool lp = (p->prec[l] < p0) || (code == L2_C_POW && p->prec[l] == p0);
    if (lp) buf[pos++] = '(';
    pos += render_rec(p, l, buf + pos);
    if (lp) buf[pos++] = ')';
    /* 运算符 */
    buf[pos++] = OP_CH[code];
    /* 右孩子 */
    bool rp = (p->prec[r] < p0) || (p->prec[r] == p0 && code != L2_C_POW);
    if (rp) buf[pos++] = '(';
    pos += render_rec(p, r, buf + pos);
    if (rp) buf[pos++] = ')';
    return pos;
}

size_t l2_render(const l2_pool_ty *p, int32_t node, char *buf)
{
    size_t len = render_rec(p, node, buf);
    buf[len] = '\0';
    return len;
}

static void eval_rec(const l2_pool_ty *p, int32_t node, bigfrac_ty *out)
{
    if (p->code[node] == L2_LEAF) {
        /* 叶子 = '2' 重复 twos 次 → 整数 */
        int32_t k = p->twos[node];
        char *lit = (char *)malloc((size_t)k + 1);
        for (int32_t i = 0; i < k; i++) lit[i] = '2';
        lit[k] = '\0';
        bigint_bin_ty n, d;
        bigint_bin_init(&n);
        bigint_bin_init(&d);
        bigint_bin_from_str(&n, lit, 10, NULL);
        bigint_bin_from_u64(&d, 1);
        bigfrac_from_ints(out, &n, &d);
        bigint_bin_free(&n);
        bigint_bin_free(&d);
        free(lit);
        return;
    }
    int32_t code = p->code[node];
    bigfrac_ty a, b;
    bigfrac_init(&a);
    bigfrac_init(&b);
    eval_rec(p, p->left[node], &a);
    eval_rec(p, p->right[node], &b);
    switch (code) {
    case L2_C_ADD: bigfrac_add(out, &a, &b); break;
    case L2_C_SUB: bigfrac_sub(out, &a, &b); break;
    case L2_C_MUL: bigfrac_mul(out, &a, &b); break;
    case L2_C_DIV: bigfrac_div(out, &a, &b); break;
    case L2_C_POW: {
        int64_t e = 0;
        bigint_bin_to_i64(&b.num, &e); /* 指数为整数，护栏内幅度可控 */
        frac_pow(out, &a, e);
        break;
    }
    default: bigfrac_copy(out, &a); break;
    }
    bigfrac_free(&a);
    bigfrac_free(&b);
}

void l2_eval(const l2_pool_ty *p, int32_t node, bigfrac_ty *out)
{
    bigfrac_init(out);
    eval_rec(p, node, out);
}
