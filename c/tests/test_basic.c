/* test_basic.c —— 小规模断言：README/实测已知值、层规模、护栏计数、解析。 */
#include "l2.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails = 0;

#define CHECK(cond, fmt, ...) do { \
    if (!(cond)) { printf("FAIL %s:%d " fmt "\n", __FILE__, __LINE__, ##__VA_ARGS__); fails++; } \
} while (0)

static void solve_str(const char *x, int expect_n, const char *expect_expr)
{
    /* 每次独立建器：单测进程内多次 init/free 也要稳定（顺带回归池重建） */
    static l2_solver_ty s;
    static int built = 0;
    if (!built) {
        l2_params_ty prm = { 1000000, 20, 0, false, false };
        l2_solver_init(&s, &prm, 7, 1, L2_MAP_OPEN_E, false, true, NULL);
        built = 1;
    }
    bigfrac_ty v;
    bigfrac_init(&v);
    CHECK(l2_frac_parse(&v, x), "parse %s", x);
    int32_t node;
    int32_t n = l2_solve(&s, &v, &node);
    CHECK(n == expect_n, "λ₂(%s)=%d expect %d", x, n, expect_n);
    if (n == expect_n && expect_expr) {
        char *e = malloc((size_t)s.pool.length[node] + 1);
        l2_render(&s.pool, node, e);
        CHECK(strcmp(e, expect_expr) == 0, "%s expr %s expect %s", x, e, expect_expr);
        free(e);
    }
    bigfrac_free(&v);
}

int main(void)
{
    /* 1..15 全表（与 Python v1.2.0 实测逐字一致） */
    solve_str("0", 2, "2-2");
    solve_str("1", 2, "2/2");
    solve_str("2", 1, "2");
    solve_str("3", 3, "2+2/2");
    solve_str("4", 2, "2^2");
    solve_str("5", 4, "2^2+2/2");
    solve_str("6", 3, "2+2^2");
    solve_str("7", 5, "22/2-2^2");
    solve_str("8", 3, "2*2^2");
    solve_str("9", 4, "22/2-2");
    solve_str("10", 4, "2+2*2^2");
    solve_str("11", 3, "22/2");
    solve_str("12", 4, "(2+22)/2");
    solve_str("13", 4, "2+22/2");
    solve_str("14", 4, "2^2^2-2");
    solve_str("15", 5, "2^2+22/2");
    /* 特殊值 */
    solve_str("2222222", 7, "2222222");
    solve_str("3/2", 4, "2-2/2^2");
    solve_str("-5/4", 6, "(2-22)/2^2^2");
    solve_str("-7", 5, NULL);
    solve_str("0.125", 4, "2/2^2^2");
    solve_str("1e3", 7, "2*(2^2^2+22^2)");

    /* 分数解析往返 */
    struct { const char *in; const char *out; } pr[] = {
        { "3/2", "3/2" }, { "-5/4", "-5/4" }, { "0.125", "1/8" },
        { "1e3", "1000" }, { ".5", "1/2" }, { "5.", "5" }, { "-0", "0" },
        { "22", "22" }, { "12.340", "617/50" },
    };
    for (size_t i = 0; i < sizeof(pr) / sizeof(pr[0]); i++) {
        bigfrac_ty v;
        bigfrac_init(&v);
        CHECK(l2_frac_parse(&v, pr[i].in), "parse %s", pr[i].in);
        char *s = l2_frac_str_dyn(&v);
        CHECK(strcmp(s, pr[i].out) == 0, "str(%s)=%s want %s", pr[i].in, s, pr[i].out);
        free(s);
        bigfrac_free(&v);
    }

    /* 默认模型层规模（README 表） */
    l2_params_ty prm = { 1000000, 20, 0, false, false };
    l2_solver_ty s;
    l2_solver_init(&s, &prm, 7, 1, L2_MAP_OPEN_E, false, true, NULL);
    size_t want[8] = { 0, 1, 4, 15, 70, 325, 1542, 7486 };
    for (int n = 1; n <= 7; n++)
        CHECK(s.layers[n]->count == want[n], "|S_%d|=%zu want %zu", n, s.layers[n]->count, want[n]);
    l2_solver_free(&s);

    /* keep-all 规模 */
    prm.keep_all = true;
    l2_solver_init(&s, &prm, 7, 1, L2_MAP_OPEN_E, false, true, NULL);
    size_t wantk[8] = { 0, 1, 4, 18, 84, 395, 1907, 9303 };
    for (int n = 1; n <= 7; n++)
        CHECK(s.layers[n]->count == wantk[n], "keep |S_%d|=%zu want %zu", n, s.layers[n]->count, wantk[n]);
    l2_solver_free(&s);

    /* --exact 护栏计数：README 实测 243 个 pow 跳过 */
    l2_params_ty pex = { INT64_MIN, INT64_MIN, 0, true, false };
    l2_solver_init(&s, &pex, 6, 1, L2_MAP_OPEN_E, false, true, NULL);
    CHECK(s.skips[2] == 243, "exact pow skips=%lld want 243", (long long)s.skips[2]);
    bigfrac_ty v;
    bigfrac_init(&v);
    l2_frac_parse(&v, "2097152");
    int32_t node;
    int32_t n = l2_solve(&s, &v, &node);
    CHECK(n == 4, "λ₂(2097152)=%d want 4", n);
    if (n == 4) {
        char *e = malloc((size_t)s.pool.length[node] + 1);
        l2_render(&s.pool, node, e);
        CHECK(strcmp(e, "2^22/2") == 0, "exact expr %s", e);
        free(e);
    }
    bigfrac_free(&v);
    l2_solver_free(&s);

    /* 三种后端等价（小规模） */
    const char *bname[3] = { "open", "chain", "sorted" };
    l2_map_backend_e bs[3] = { L2_MAP_OPEN_E, L2_MAP_CHAIN_E, L2_MAP_SORTED_E };
    char first[4096] = "";
    for (int b = 0; b < 3; b++) {
        l2_solver_init(&s, &prm, 5, 1, bs[b], false, true, NULL);
        char acc[4096];
        acc[0] = '\0';
        for (int nn = 1; nn <= 5; nn++) {
            l2_map_ty *L = s.layers[nn];
            for (size_t i = 0; i < L->count; i++) {
                int32_t nid = ((int32_t *)l2_map_payload(L, i))[0];
                char *e = malloc((size_t)s.pool.length[nid] + 1);
                l2_render(&s.pool, nid, e);
                char *vs = l2_frac_str_dyn(l2_map_key(L, i));
                snprintf(acc + strlen(acc), sizeof(acc) - strlen(acc), "%s=%s;", e, vs);
                free(vs);
                free(e);
            }
        }
        if (b == 0) strcpy(first, acc);
        else CHECK(strcmp(acc, first) == 0, "backend %s mismatch", bname[b]);
        l2_solver_free(&s);
    }

    printf(fails ? "test_basic: %d FAILURES\n" : "test_basic: OK\n", fails);
    return fails ? 1 : 0;
}
