/* test_fuzz.c —— 随机树模糊测试（复刻 Python 测试思路）：
 * 在护栏内（|中间值|≤limit、|指数|≤exp_max、乘方位长≤max-bits）生成随机
 * 表达式树，评估得 v 用了 k 个「2」；求解器必须找到 n ≤ k 的表示，
 * 且返回式子求值必须等于 v。
 */
#include "l2.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails = 0;

static uint64_t rng_s;
static uint64_t next64(void)
{
    rng_s += 0x9e3779b97f4a7c15ULL;
    uint64_t z = rng_s;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

typedef struct {
    bigfrac_ty v;
    int twos;
} tree_ty;

/* 生成本层树；返回 false 表示该候选违反护栏，调用方重试 */
static bool gen_tree(tree_ty *t, int budget)
{
    if (budget >= 2 && (next64() % 100) < 30) {  /* 拼接字面量叶子 */
        int k = (int)(next64() % (uint64_t)(budget > 4 ? 4 : budget)) + 1;
        char lit[8];
        memset(lit, '2', (size_t)k);
        lit[k] = '\0';
        bigint_bin_ty nb, one;
        bigint_bin_init(&nb);
        bigint_bin_init(&one);
        bigint_bin_from_str(&nb, lit, 10, NULL);
        bigint_bin_from_u64(&one, 1);
        bigfrac_from_ints(&t->v, &nb, &one);
        bigint_bin_free(&nb);
        bigint_bin_free(&one);
        t->twos = k;
        return true;
    }
    if (budget <= 1) {
        bigfrac_init(&t->v);
        l2_set_i64(&t->v, 2, 1);
        t->twos = 1;
        return true;
    }
    for (int attempt = 0; attempt < 20; attempt++) {
        int lb = 1 + (int)(next64() % (uint64_t)(budget - 1));
        int rb = 1 + (int)(next64() % (uint64_t)(budget - lb));
        tree_ty a, b;
        bigfrac_init(&a.v);
        bigfrac_init(&b.v);
        if (!gen_tree(&a, lb) || !gen_tree(&b, rb)) { bigfrac_free(&a.v); bigfrac_free(&b.v); continue; }
        int op = (int)(next64() % 5) + 1;
        bigfrac_ty s;
        bigfrac_init(&s);
        bool okv = false;
        switch (op) {
        case L2_C_ADD: bigfrac_add(&s, &a.v, &b.v); okv = true; break;
        case L2_C_MUL: bigfrac_mul(&s, &a.v, &b.v); okv = true; break;
        case L2_C_SUB: bigfrac_sub(&s, &a.v, &b.v); okv = true; break;
        case L2_C_DIV:
            if (!l2_frac_is_zero(&b.v)) { bigfrac_div(&s, &a.v, &b.v); okv = true; }
            break;
        case L2_C_POW: {
            int64_t e = 0;
            if (l2_frac_is_int(&b.v) && bigint_bin_to_i64(&b.v.num, &e) == BIGINT_OK_E
                && e <= 20 && e >= -20 && (!l2_frac_is_zero(&a.v) || e > 0)) {
                uint64_t ae = e < 0 ? (uint64_t)(-(e + 1)) + 1U : (uint64_t)e;
                uint64_t bl = bigint_bin_bit_len(&a.v.num), bd = bigint_bin_bit_len(&a.v.den);
                if ((bl == 0 || ae <= 80 / bl) && (bd == 0 || ae <= 80 / bd)) {
                    /* 复用求解器同款幂：手写一次 */
                    bigint_bin_ty n, d;
                    bigint_bin_init(&n);
                    bigint_bin_init(&d);
                    if (e < 0) { bigint_bin_pow(&n, &a.v.den, ae); bigint_bin_pow(&d, &a.v.num, ae); }
                    else { bigint_bin_pow(&n, &a.v.num, ae); bigint_bin_pow(&d, &a.v.den, ae); }
                    bigfrac_from_ints(&s, &n, &d);
                    bigint_bin_free(&n);
                    bigint_bin_free(&d);
                    okv = true;
                }
            }
            break;
        }
        }
        if (okv) {
            bigint_bin_ty lim;
            bigint_bin_init(&lim);
            bigint_bin_from_i64(&lim, 1000000);
            bool in_lim = !l2_frac_abs_gt(&s, &lim);
            bigint_bin_free(&lim);
            if (in_lim) {
                /* t->v 已由调用方初始化：move 语义 = 释放旧值再接管 s */
                l2_move_frac(&t->v, &s);
                t->twos = a.twos + b.twos;
                bigfrac_free(&s);
                bigfrac_free(&a.v);
                bigfrac_free(&b.v);
                return true;
            }
        }
        bigfrac_free(&s);
        bigfrac_free(&a.v);
        bigfrac_free(&b.v);
    }
    return false;
}

int main(void)
{
    rng_s = 0x5EED20261223ULL;
    l2_params_ty prm = { 1000000, 20, 0, false, false };
    l2_solver_ty sol;
    l2_solver_init(&sol, &prm, 7, 1, L2_MAP_OPEN_E, false, true, NULL);

    int rounds = 0;
    for (int r = 0; r < 400; r++) {
        tree_ty t;
        bigfrac_init(&t.v);
        if (!gen_tree(&t, 6)) { bigfrac_free(&t.v); continue; }
        rounds++;
        int32_t node;
        int32_t n = l2_solve(&sol, &t.v, &node);
        if (!(1 <= n && n <= t.twos)) {
            char *vs = l2_frac_str_dyn(&t.v);
            fprintf(stderr, "fuzz fail: λ₂=%d twos=%d value=%s\n", n, t.twos, vs);
            free(vs);
            fails++;
        } else {
            bigfrac_ty back;
            l2_eval(&sol.pool, node, &back);
            if (bigfrac_cmp(&back, &t.v) != 0) { fprintf(stderr, "fuzz eval mismatch\n"); fails++; }
            bigfrac_free(&back);
        }
        bigfrac_free(&t.v);
    }
    printf("fuzz: %d random trees checked\n", rounds);
    l2_solver_free(&sol);
    printf(fails ? "test_fuzz: %d FAILURES\n" : "test_fuzz: OK\n", fails);
    return fails ? 1 : 0;
}
