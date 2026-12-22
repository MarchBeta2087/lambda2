/* test_render.c —— 独立递归下降解析器反向验证渲染串：
 * render → parse → evaluate 必须回到层键值；叶子「2」计数必须等于层号。
 * 括号规则与渲染器完全独立实现（grammar: expr/term/pow/atom），
 * 若括号或优先级有bug，语义或结合性会立刻对不上。
 */
#include "l2.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails = 0;

typedef struct {
    const char *s;
    size_t pos;
    int twos;
} psr_ty;

static void skip(psr_ty *p) { while (p->s[p->pos] == ' ') p->pos++; }
static int peek(psr_ty *p) { skip(p); return (unsigned char)p->s[p->pos]; }
static int eat(psr_ty *p, int c) { if (peek(p) == c) { p->pos++; return 1; } return 0; }

static void p_atom(bigfrac_ty *out, psr_ty *p);
static void p_pow(bigfrac_ty *out, psr_ty *p);
static void p_term(bigfrac_ty *out, psr_ty *p);
void l2_test_expr(bigfrac_ty *out, psr_ty *p);

static void p_atom(bigfrac_ty *out, psr_ty *p)
{
    if (eat(p, '(')) {
        bigfrac_ty lhs;
        bigfrac_init(&lhs);
        l2_test_expr(&lhs, p);
        if (!eat(p, ')')) { fprintf(stderr, "parse: missing ')'\n"); exit(1); }
        bigfrac_copy(out, &lhs);
        bigfrac_free(&lhs);
        return;
    }
    int n = 0;
    while (peek(p) == '2') { p->pos++; n++; }
    if (n == 0) { fprintf(stderr, "parse: expected 2 at %zu\n", p->pos); exit(1); }
    p->twos += n;
    /* 值 = int('2'*n) */
    char lit[64];
    if (n > 60) { fprintf(stderr, "parse: literal too long\n"); exit(1); }
    memset(lit, '2', (size_t)n);
    lit[n] = '\0';
    bigint_bin_ty nb, one;
    bigint_bin_init(&nb);
    bigint_bin_init(&one);
    bigint_bin_from_str(&nb, lit, 10, NULL);
    bigint_bin_from_u64(&one, 1);
    bigfrac_from_ints(out, &nb, &one);
    bigint_bin_free(&nb);
    bigint_bin_free(&one);
}

static void p_pow(bigfrac_ty *out, psr_ty *p)
{
    bigfrac_ty base;
    bigfrac_init(&base);
    p_atom(&base, p);
    if (eat(p, '^')) {
        bigfrac_ty e;
        bigfrac_init(&e);
        p_pow(&e, p); /* 右结合 */
        /* 指数必须是整数 */
        if (!(e.den.len == 1 && e.den.limbs[0] == 1)) { fprintf(stderr, "parse: non-integer exponent\n"); exit(1); }
        long long ev = 0;
        bigint_bin_to_i64(&e.num, &ev);
        /* base^ev */
        bigint_bin_ty n, d;
        bigint_bin_init(&n);
        bigint_bin_init(&d);
        unsigned long long m = ev < 0 ? (unsigned long long)(-(ev + 1)) + 1ULL : (unsigned long long)ev;
        if (ev < 0) {
            bigint_bin_pow(&n, &base.den, m);
            bigint_bin_pow(&d, &base.num, m);
        } else {
            bigint_bin_pow(&n, &base.num, m);
            bigint_bin_pow(&d, &base.den, m);
        }
        bigfrac_from_ints(out, &n, &d);
        bigint_bin_free(&n);
        bigint_bin_free(&d);
        bigfrac_free(&base);
        bigfrac_free(&e);
        return;
    }
    bigfrac_copy(out, &base);
    bigfrac_free(&base);
}

static void p_term(bigfrac_ty *out, psr_ty *p)
{
    p_pow(out, p);
    for (;;) {
        if (eat(p, '*')) {
            bigfrac_ty rhs;
            bigfrac_init(&rhs);
            p_pow(&rhs, p);
            bigfrac_mul(out, out, &rhs);
            bigfrac_free(&rhs);
        } else if (eat(p, '/')) {
            bigfrac_ty rhs;
            bigfrac_init(&rhs);
            p_pow(&rhs, p);
            bigfrac_div(out, out, &rhs);
            bigfrac_free(&rhs);
        } else return;
    }
}

void l2_test_expr(bigfrac_ty *out, psr_ty *p)
{
    p_term(out, p);
    for (;;) {
        if (eat(p, '+')) {
            bigfrac_ty rhs;
            bigfrac_init(&rhs);
            p_term(&rhs, p);
            bigfrac_add(out, out, &rhs);
            bigfrac_free(&rhs);
        } else if (eat(p, '-')) {
            bigfrac_ty rhs;
            bigfrac_init(&rhs);
            p_term(&rhs, p);
            bigfrac_sub(out, out, &rhs);
            bigfrac_free(&rhs);
        } else return;
    }
}

int main(void)
{
    /* 语法单元自检：结合性与优先级 */
    struct { const char *e; const char *v; int twos; } uc[] = {
        { "2^2^2", "16", 3 },          /* 右结合：2^(2^2) */
        { "2+2*2", "6", 3 },           /* 优先级：* > + */
        { "22/2-2^2", "7", 5 },
        { "(2+22)/2", "12", 4 },
        { "2*2^2", "8", 3 },
        { "2-2/2^2", "3/2", 4 },
        { "(2-22)/2^2^2", "-5/4", 6 },
        { "2/2/2", "1/2", 3 },         /* 左结合 */
        { "2222222", "2222222", 7 },
    };
    for (size_t i = 0; i < sizeof(uc) / sizeof(uc[0]); i++) {
        psr_ty p = { uc[i].e, 0, 0 };
        bigfrac_ty v;
        bigfrac_init(&v);
        l2_test_expr(&v, &p);
        if (p.s[p.pos] != '\0') { fprintf(stderr, "parse leftover in %s\n", uc[i].e); fails++; }
        char *s = l2_frac_str_dyn(&v);
        if (strcmp(s, uc[i].v) != 0) { fprintf(stderr, "parse %s -> %s want %s\n", uc[i].e, s, uc[i].v); fails++; }
        if (p.twos != uc[i].twos) { fprintf(stderr, "twos %s -> %d want %d\n", uc[i].e, p.twos, uc[i].twos); fails++; }
        free(s);
        bigfrac_free(&v);
    }

    /* 全量反向验证：n≤6 每层每个值 render→parse→eval == 键 */
    l2_params_ty prm = { 1000000, 20, 0, false, false };
    l2_solver_ty sol;
    l2_solver_init(&sol, &prm, 6, 1, L2_MAP_OPEN_E, false, true, NULL);
    long long checked = 0;
    for (int n = 1; n <= 6; n++) {
        l2_map_ty *L = sol.layers[n];
        for (size_t i = 0; i < L->count; i++) {
            int32_t nid = ((int32_t *)l2_map_payload(L, i))[0];
            char *e = malloc((size_t)sol.pool.length[nid] + 1);
            l2_render(&sol.pool, nid, e);
            if (strlen(e) != (size_t)sol.pool.length[nid]) {
                fprintf(stderr, "length mismatch: %s\n", e);
                fails++;
            }
            psr_ty p = { e, 0, 0 };
            bigfrac_ty v;
            bigfrac_init(&v);
            l2_test_expr(&v, &p);
            if (p.s[p.pos] != '\0' || p.twos != n || bigfrac_cmp(&v, l2_map_key(L, i)) != 0) {
                fprintf(stderr, "reverse verify failed at n=%d: %s\n", n, e);
                fails++;
            }
            bigfrac_free(&v);
            free(e);
            checked++;
        }
    }
    l2_solver_free(&sol);
    printf("reverse-verified %lld values (n≤6)\n", checked);
    printf(fails ? "test_render: %d FAILURES\n" : "test_render: OK\n", fails);
    return fails ? 1 : 0;
}
