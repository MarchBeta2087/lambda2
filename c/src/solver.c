/* solver.c —— 枚举核心：复刻 lambda2.py 的 _combine_chunk / _build_layer /
 * NodePool 记录合并（_offer_rec / _put_alt / _better4）。
 *
 * 记录布局（12 槽 int32）：[0..3] 最短式 (code,l,r,len)、
 *   [4..7] 根优先级 ≥2 备选、[8..11] ≥3 备选；空槽哨兵 = LEAF(0) 在 code 位。
 *
 * 确定性靠「任务顺序固定 + 全序比较 _better4」：与线程数无关地得到同一棵树。
 */
#include "l2.h"

#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---- 可移植线程原语（C11 threads.h 在 MinGW/MSVC 均缺位，直接封装系统 API）---- */
#ifdef _WIN32
#include <windows.h>
typedef HANDLE l2_thread;
#define L2_THREAD_OK(x) ((x) != 0)
#else
#include <pthread.h>
#include <stdatomic.h>
typedef pthread_t l2_thread;
#define L2_THREAD_OK(x) ((x) == 0)
#endif

typedef int (*l2_thread_fn)(void *);

#ifdef _WIN32
typedef struct { l2_thread_fn fn; void *arg; } l2_thunk;
static DWORD WINAPI l2_trampoline(LPVOID p)
{
    l2_thunk t = *(l2_thunk *)p;
    free(p);
    return (DWORD)(uintptr_t)t.fn(t.arg);
}
static int l2_thread_start(l2_thread *h, l2_thread_fn fn, void *arg)
{
    l2_thunk *th = (l2_thunk *)malloc(sizeof(*th));
    if (!th) return 0;
    th->fn = fn; th->arg = arg;
    *h = CreateThread(NULL, 0, l2_trampoline, th, 0, NULL);
    if (!*h) { free(th); return 0; }
    return 1;
}
static void l2_thread_join(l2_thread h)
{
    WaitForSingleObject(h, INFINITE);
    CloseHandle(h);
}
#else
static void *l2_trampoline(void *p) { (void)p; return NULL; } /* unused */
static int l2_thread_start(l2_thread *h, l2_thread_fn fn, void *arg)
{
    return pthread_create(h, NULL, (void *(*)(void *))fn, arg);
}
static void l2_thread_join(l2_thread h) { pthread_join(h, NULL); }
#endif

/* ------------------------------------------------------------------ */
/* 全序与记录合并                                                        */
/* ------------------------------------------------------------------ */

static int better4(int32_t c1, int32_t l1, int32_t r1, int32_t n1,
        int32_t c2, int32_t l2, int32_t r2, int32_t n2)
{
    if (n1 != n2) return n1 < n2;
    int32_t p1 = L2_OP_PREC[c1], p2 = L2_OP_PREC[c2];
    if (p1 != p2) return p1 > p2;
    if (c1 != c2) return c1 < c2;
    if (l1 != l2) return l1 < l2;
    return r1 < r2;
}

static void put_alt(int32_t *rec, int off, int32_t c, int32_t l, int32_t r, int32_t n)
{
    int32_t cur = rec[off];
    if (cur == L2_LEAF) {
        if (n <= rec[3] + 1) {
            rec[off] = c; rec[off + 1] = l; rec[off + 2] = r; rec[off + 3] = n;
        }
        return;
    }
    if (cur == c && rec[off + 1] == l && rec[off + 2] == r) return;
    if (better4(c, l, r, n, cur, rec[off + 1], rec[off + 2], rec[off + 3])) {
        rec[off] = c; rec[off + 1] = l; rec[off + 2] = r; rec[off + 3] = n;
    }
}

static void offer_rec(int32_t *rec, int32_t c, int32_t l, int32_t r, int32_t n)
{
    if (n > rec[3] + 1) return;
    if (rec[0] == c && rec[1] == l && rec[2] == r) return;
    if (better4(c, l, r, n, rec[0], rec[1], rec[2], rec[3])) {
        int32_t oc = rec[0], ol = rec[1], orr = rec[2], on = rec[3];
        rec[0] = c; rec[1] = l; rec[2] = r; rec[3] = n;
        int op = L2_OP_PREC[oc];
        if (op >= 2) {
            put_alt(rec, L2_ALT2, oc, ol, orr, on);
            if (op >= 3) put_alt(rec, L2_ALT3, oc, ol, orr, on);
        }
    }
    int p = L2_OP_PREC[c];
    if (p >= 2 && !(c == rec[0] && l == rec[1] && r == rec[2])) {
        put_alt(rec, L2_ALT2, c, l, r, n);
        if (p >= 3) put_alt(rec, L2_ALT3, c, l, r, n);
    }
}

static void offer(l2_map_ty *store, bigfrac_ty *v, int32_t c, int32_t l, int32_t r, int32_t n)
{
    bool created;
    int32_t *rec = (int32_t *)l2_map_put_move(store, v, NULL, &created);
    if (created) {
        rec[0] = c; rec[1] = l; rec[2] = r; rec[3] = n;
        rec[L2_ALT2] = L2_LEAF; rec[L2_ALT2 + 1] = 0; rec[L2_ALT2 + 2] = 0; rec[L2_ALT2 + 3] = 0;
        rec[L2_ALT3] = L2_LEAF; rec[L2_ALT3 + 1] = 0; rec[L2_ALT3 + 2] = 0; rec[L2_ALT3 + 3] = 0;
    } else {
        offer_rec(rec, c, l, r, n);
    }
}

/* ------------------------------------------------------------------ */
/* 配置快照（复刻 _combine_chunk 的 cfg 闭包）                           */
/* ------------------------------------------------------------------ */

typedef struct {
    const bigint_bin_ty *lim;  /* NULL = 不限 */
    int64_t vbits;             /* 0 = 不限（存值位长护栏） */
    int64_t exp_cap;           /* INT64_MIN 哨兵 = 不限 */
    int64_t pow_bits;
} cfg_ty;

/* ------------------------------------------------------------------ */
/* 单块枚举：A × B 的一个切片。结果写进 store，计数写进 out_counts。      */
/* ------------------------------------------------------------------ */

typedef struct {
    const l2_packed_ty *A; size_t na;
    const l2_packed_ty *B; size_t nb;   /* 已是切片视图 */
    int same;
    cfg_ty cfg;
    l2_map_ty *store;
    int64_t cnt[4];   /* n_lim, n_exp, n_pow, n_bits */
} chunk_ty;

static inline int ok_val(const cfg_ty *cfg, const bigfrac_ty *v, chunk_ty *ch)
{
    if (cfg->lim && l2_frac_abs_gt(v, cfg->lim)) { ch->cnt[0]++; return 0; }
    if (cfg->vbits > 0 &&
        ((int64_t)bigint_bin_bit_len(&v->num) > cfg->vbits ||
         (int64_t)bigint_bin_bit_len(&v->den) > cfg->vbits)) {
        ch->cnt[3]++; return 0;
    }
    return 1;
}

/* 一个阈值下的最优形态（节点, 长度），复刻 lp>=2/an2>=0 三分支。 */
typedef struct { int32_t node; int32_t len; } form_ty;

static form_ty form2(const l2_packed_ty *e)
{
    form_ty f;
    if (e->prec >= 2) { f.node = e->nid; f.len = e->length; }
    else if (e->n2 >= 0 && e->l2 < e->length + 2) { f.node = e->n2; f.len = e->l2; }
    else { f.node = e->nid; f.len = e->length + 2; }
    return f;
}

static form_ty form3(const l2_packed_ty *e)
{
    form_ty f;
    if (e->prec >= 3) { f.node = e->nid; f.len = e->length; }
    else if (e->n3 >= 0 && e->l3 < e->length + 2) { f.node = e->n3; f.len = e->l3; }
    else { f.node = e->nid; f.len = e->length + 2; }
    return f;
}

static form_ty form4(const l2_packed_ty *e)
{
    form_ty f;
    f.node = e->nid;
    f.len = (e->prec == L2_ATOM) ? e->length : e->length + 2;
    return f;
}

/* 计算 base^exp（exp 为整数，可能为负），结果写入 out（不保证既约，交由调用约分）。 */
static void bigfrac_pow(bigfrac_ty *out, const bigfrac_ty *base, int64_t exp)
{
    uint64_t m = exp < 0 ? (uint64_t)(-(exp + 1)) + 1U : (uint64_t)exp;
    bigint_bin_ty n, d;
    bigint_bin_init(&n);
    bigint_bin_init(&d);
    if (exp < 0) {
        /* base^(-m) = den^m / num^m；bigint_bin_pow 已按奇偶处理负底符号，
         * bigfrac_from_ints 再把负分母归一到分子，无需额外取负。 */
        bigint_bin_pow(&n, &base->den, m);
        bigint_bin_pow(&d, &base->num, m);
    } else {
        bigint_bin_pow(&n, &base->num, m);
        bigint_bin_pow(&d, &base->den, m);
    }
    bigfrac_from_ints(out, &n, &d);
    bigint_bin_free(&n);
    bigint_bin_free(&d);
}

/* 乘方方向：base^expo（expo 需整数），复刻 _combine_chunk 的乘方分支，
 * 含指数上限 / 位长 / 0^0 与 0 的负幂全部护栏与计数语义。 */
static void powdbg(const bigfrac_ty *base, const bigint_bin_ty *ebi, const char *dec)
{
    char bs[1280], es[1280];
    l2_frac_str(base, bs, sizeof(bs));
    size_t need = 0;
    bigint_bin_to_str(ebi, 10, NULL, 0, &need);
    if (need < sizeof(es)) bigint_bin_to_str(ebi, 10, es, sizeof(es), NULL);
    else es[0] = '\0';
    fprintf(stderr, "POW base=%s e=%s dec=%s bnum=%zu bden=%zu\n",
            bs, es, dec,
            bigint_bin_bit_len(&base->num), bigint_bin_bit_len(&base->den));
}

static void pow_dir(chunk_ty *ch, const bigfrac_ty *base, const bigfrac_ty *expo,
        form_ty fb, form_ty fe)
{
    static int dbg = -1;
    if (dbg < 0) dbg = getenv("L2_POWDBG") ? 1 : 0;
    (void)dbg;
    if (!l2_frac_is_int(expo)) return;
    const cfg_ty *cfg = &ch->cfg;
    int64_t e = 0;
    if (bigint_bin_to_i64(&expo->num, &e) != BIGINT_OK_E) {
        /* |e| 超出 int64：有指数帽先触发 exp 护栏；否则因分母位长恒 ≥1，
         * den.bit_length()*|e| ≥ |e| > int64max ≥ pow_bits，必触发 pow 护栏
         * （Python 同语义：base=0 的大指数也计入 n_pow，不算 0^e）。 */
        /* 例外：base==0 且 e<0 —— Python 的 `elif a != 0 or e > 0` 直接不进分支，
         * 既不计算也不计数。 */
        if (l2_frac_is_zero(base) && expo->num.sign == BIGINT_SIGN_NEG_E) return;
        if (cfg->exp_cap != INT64_MIN) {
            if (dbg) powdbg(base, &expo->num, "exp");
            ch->cnt[1]++;
        } else {
            if (dbg) powdbg(base, &expo->num, "pow");
            ch->cnt[2]++;
        }
        return;
    }
    bool over_cap = false;
    if (cfg->exp_cap != INT64_MIN) {
        if (e > cfg->exp_cap || e == INT64_MIN) over_cap = true;
        else over_cap = (-e > cfg->exp_cap);
    }
    if (over_cap) {
        if (dbg) powdbg(base, &expo->num, "exp");
        ch->cnt[1]++;
        return;
    }
    /* Python: elif a != 0 or e > 0 */
    if (l2_frac_is_zero(base) && e <= 0) return;
    uint64_t ae = e < 0 ? (uint64_t)(-(e + 1)) + 1U : (uint64_t)e;
    uint64_t bl = bigint_bin_bit_len(&base->num);
    uint64_t bd = bigint_bin_bit_len(&base->den);
    /* 用除法阈值代替 bitlen*ae 乘法，杜绝 int64 溢出且与任意精度比较等价 */
    if ((bl > 0 && ae > (uint64_t)cfg->pow_bits / bl) ||
        (bd > 0 && ae > (uint64_t)cfg->pow_bits / bd)) {
        if (dbg) powdbg(base, &expo->num, "pow");
        ch->cnt[2]++;
        return;
    }
    if (dbg) powdbg(base, &expo->num, "ok");
    bigfrac_ty s;
    bigfrac_init(&s);
    bigfrac_pow(&s, base, e);
    if (ok_val(cfg, &s, ch))
        offer(ch->store, &s, L2_C_POW, fb.node, fe.node, fb.len + fe.len + 1);
    bigfrac_free(&s);
}

/* 单向：A 作左、B 作右，五种运算 + 非对称时反向的减/除/乘方。 */
static void combine_pair(chunk_ty *ch, const l2_packed_ty *a,
        form_ty a2, form_ty a3, form_ty a4, const l2_packed_ty *b)
{
    const cfg_ty *cfg = &ch->cfg;
    const bigfrac_ty *va = a->v, *vb = b->v;
    int32_t ll = a->length, rl = b->length;
    form_ty b2 = form2(b), b3 = form3(b), b4 = form4(b);
    bigfrac_ty s;
    bigfrac_init(&s);

    /* 加 */
    bigfrac_add(&s, va, vb);
    if (ok_val(cfg, &s, ch)) {
        int32_t lf = ll + b2.len + 1, lr = rl + a2.len + 1;
        if (lf <= lr) offer(ch->store, &s, L2_C_ADD, a->nid, b2.node, lf);
        else offer(ch->store, &s, L2_C_ADD, b->nid, a2.node, lr);
    }
    bigfrac_free(&s); bigfrac_init(&s);

    /* 乘 */
    bigfrac_mul(&s, va, vb);
    if (ok_val(cfg, &s, ch)) {
        int32_t lf = a2.len + b3.len + 1, lr = b2.len + a3.len + 1;
        if (lf <= lr) offer(ch->store, &s, L2_C_MUL, a2.node, b3.node, lf);
        else offer(ch->store, &s, L2_C_MUL, b2.node, a3.node, lr);
    }
    bigfrac_free(&s); bigfrac_init(&s);

    /* 减 a-b */
    bigfrac_sub(&s, va, vb);
    if (ok_val(cfg, &s, ch))
        offer(ch->store, &s, L2_C_SUB, a->nid, b2.node, ll + b2.len + 1);
    bigfrac_free(&s); bigfrac_init(&s);

    /* 除 a/b */
    if (!l2_frac_is_zero(vb)) {
        bigfrac_div(&s, va, vb);
        if (ok_val(cfg, &s, ch))
            offer(ch->store, &s, L2_C_DIV, a2.node, b3.node, a2.len + b3.len + 1);
        bigfrac_free(&s); bigfrac_init(&s);
    }

    pow_dir(ch, va, vb, a4, b3);
    bigfrac_free(&s);

    if (!ch->same) {
        /* 反向：b 作左、a 作右 —— 用另一组 form。 */
        bigfrac_ty t;
        bigfrac_init(&t);
        /* 减 b-a */
        bigfrac_sub(&t, vb, va);
        if (ok_val(cfg, &t, ch))
            offer(ch->store, &t, L2_C_SUB, b->nid, a2.node, rl + a2.len + 1);
        bigfrac_free(&t); bigfrac_init(&t);
        /* 除 b/a */
        if (!l2_frac_is_zero(va)) {
            bigfrac_div(&t, vb, va);
            if (ok_val(cfg, &t, ch))
                offer(ch->store, &t, L2_C_DIV, b2.node, a3.node, b2.len + a3.len + 1);
            bigfrac_free(&t); bigfrac_init(&t);
        }
        pow_dir(ch, vb, va, b4, a3);
        bigfrac_free(&t);
    }
}

static void run_chunk(chunk_ty *ch)
{
    for (size_t ia = 0; ia < ch->na; ia++) {
        const l2_packed_ty *a = &ch->A[ia];
        form_ty a2 = form2(a), a3 = form3(a), a4 = form4(a); /* Python 同位提升 */
        for (size_t ib = 0; ib < ch->nb; ib++) {
            combine_pair(ch, a, a2, a3, a4, &ch->B[ib]);
        }
    }
}

/* ---- 按拆分 i 的线程并行（Q4）----
 * 线程只计算、不合并：每个任务独占一个结果槽（store + 计数），
 * 合并严格走「固定任务顺序」，于是节点 id 分配序与线程数无关，
 * 输出与单线程逐字节一致（对齐 Python --jobs 的确定性契约）。
 */
typedef struct {
    const l2_packed_ty *A; size_t na;
    const l2_packed_ty *B; size_t nb;
    int same;
} task_ty;

typedef struct {
    l2_map_ty store;
    int64_t cnt[4];
    double secs;
} taskres_ty;

typedef struct {
    task_ty *tasks;
    taskres_ty *res;
    size_t ntask;
    cfg_ty cfg;
    /* 任务领取计数器 */
#ifdef _WIN32
    volatile LONG64 next;
#else
    atomic_size_t next;
#endif
} job_ty;

static size_t job_take(job_ty *j)
{
#ifdef _WIN32
    return (size_t)InterlockedExchangeAdd64(&j->next, 1);
#else
    return atomic_fetch_add_explicit(&j->next, 1, memory_order_relaxed);
#endif
}

static int l2_thread_worker(void *arg)
{
    job_ty *j = (job_ty *)arg;
    for (;;) {
        size_t t = job_take(j);
        if (t >= j->ntask) break;
        chunk_ty ch;
        ch.A = j->tasks[t].A; ch.na = j->tasks[t].na;
        ch.B = j->tasks[t].B; ch.nb = j->tasks[t].nb;
        ch.same = j->tasks[t].same;
        ch.cfg = j->cfg;
        ch.store = &j->res[t].store;
        memset(ch.cnt, 0, sizeof(ch.cnt));
        clock_t c0 = clock();
        run_chunk(&ch);
        j->res[t].secs = (double)(clock() - c0) / CLOCKS_PER_SEC;
        memcpy(j->res[t].cnt, ch.cnt, sizeof(ch.cnt));
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* 打包层视图                                                          */
/* ------------------------------------------------------------------ */

static void build_packed(l2_solver_ty *s, int32_t n)
{
    if (s->packed_built[n]) return;
    l2_map_ty *L = s->layers[n];
    size_t m = L->count;
    l2_packed_ty *arr = (l2_packed_ty *)malloc((m ? m : 1) * sizeof(l2_packed_ty));
    for (size_t i = 0; i < m; i++) {
        const int32_t *rec = (const int32_t *)l2_map_payload(L, i); /* [nid,a2,a3] */
        int32_t nid = rec[0], a2 = rec[1], a3 = rec[2];
        arr[i].v = l2_map_key(L, i);
        arr[i].nid = nid;
        arr[i].prec = s->pool.prec[nid];
        arr[i].length = s->pool.length[nid];
        arr[i].n2 = a2;
        arr[i].l2 = (a2 >= 0) ? s->pool.length[a2] : 0;
        arr[i].n3 = a3;
        arr[i].l3 = (a3 >= 0) ? s->pool.length[a3] : 0;
    }
    s->packed[n] = arr;
    s->packed_len[n] = m;
    s->packed_built[n] = true;
}

/* ------------------------------------------------------------------ */
/* 层构造                                                              */
/* ------------------------------------------------------------------ */

static void store_layer(l2_solver_ty *s, int32_t n, l2_map_ty *L)
{
    s->layers[n] = L;
    s->packed_built[n] = false;
    if (!s->keep_all) {
        for (size_t i = 0; i < L->count; i++) {
            bool cr;
            l2_map_put_copy(&s->seen, l2_map_key(L, i), NULL, &cr);
        }
    }
    if (n > s->depth) s->depth = n;
}

static void progress(l2_solver_ty *s, int32_t n, double elapsed)
{
    if (s->quiet) return;
    fprintf(stderr, "  [枚举] n=%d: |S_%d| = %zu （节点 %zu，累计 %.1f 秒）\n",
            n, n, s->layers[n]->count, s->pool.n, elapsed);
}

/* 千分位数字（对齐 Python f"{v:,}"） */
static void fmt_thousands(char *out, size_t cap, long long v)
{
    char raw[24];
    snprintf(raw, sizeof(raw), "%lld", v);
    int len = (int)strlen(raw);
    int groups = (len - 1) / 3;
    if ((size_t)(len + groups + 1) > cap) { snprintf(out, cap, "%s", raw); return; }
    int pos = 0, head = len - groups * 3;
    for (int i = 0; i < len; i++) {
        if (i == head) { out[pos++] = ','; head += 3; }
        out[pos++] = raw[i];
    }
    out[pos] = '\0';
}

static void build_layer(l2_solver_ty *s, int32_t n)
{
    l2_pool_ty *pool = &s->pool;
    static int prof = -1;
    if (prof < 0) prof = (getenv("LAMBDA2_PROFILE") && !strcmp(getenv("LAMBDA2_PROFILE"), "1")) ? 1 : 0;
    clock_t t_a = 0, t_b = 0, t_c = 0;
    double worker_seconds = 0.0;
    long long n_rec = 0, n_adopt = 0, n_offer = 0;
    size_t nodes_before = 0;
    /* 1) 拼接字面量：n 个 '2'，合法叶子，不受 limit 约束。 */
    int32_t lit = l2_pool_add_leaf(pool, n);
    bigfrac_ty lit_val;
    bigfrac_init(&lit_val);
    {
        char *litbuf = (char *)malloc((size_t)n + 1);
        memset(litbuf, '2', (size_t)n);
        litbuf[n] = '\0';
        bigint_bin_ty nb;
        bigint_bin_init(&nb);
        bigint_bin_from_str(&nb, litbuf, 10, NULL);
        bigint_bin_ty one;
        bigint_bin_init(&one);
        bigint_bin_from_u64(&one, 1);
        bigfrac_from_ints(&lit_val, &nb, &one);
        bigint_bin_free(&nb);
        bigint_bin_free(&one);
        free(litbuf);
    }

    /* 2) 二叉拆分 i+j，按 B 分块成任务。 */
    task_ty *tasks = NULL; size_t ntask = 0, tcap = 0;
    for (int32_t i = 1; i <= n / 2; i++) {
        int32_t j = n - i;
        build_packed(s, i);
        build_packed(s, j);
        const l2_packed_ty *A = s->packed[i]; size_t na = s->packed_len[i];
        const l2_packed_ty *Bj = s->packed[j]; size_t jb = s->packed_len[j];
        size_t step = (jb + L2_CHUNKS_PER_SPLIT - 1) / L2_CHUNKS_PER_SPLIT;
        if (step < 256) step = 256;
        for (size_t start = 0; start < jb; start += step) {
            if (ntask == tcap) {
                tcap = tcap ? tcap * 2 : 32;
                tasks = (task_ty *)realloc(tasks, tcap * sizeof(task_ty));
            }
            size_t cnt = (start + step <= jb) ? step : (jb - start);
            tasks[ntask].A = A; tasks[ntask].na = na;
            tasks[ntask].B = Bj + start; tasks[ntask].nb = cnt;
            tasks[ntask].same = (i == j);
            ntask++;
        }
    }

    /* 3) 逐任务枚举到局部 store，父层按全序并入 merged。 */
    l2_map_ty merged;
    l2_map_init(&merged, s->backend, L2_REC_SLOTS * sizeof(int32_t), 1024);
    cfg_ty cfg;
    cfg.lim = s->has_lim ? &s->lim_bi : NULL;
    cfg.vbits = (s->value_bits == INT64_MIN) ? 0 : s->value_bits;
    cfg.exp_cap = s->has_exp ? s->exp_max : INT64_MIN;
    cfg.pow_bits = s->pow_bits;

    /* 3a) 并行/串行计算每个任务的局部 store（互不干涉） */
    taskres_ty *res = (taskres_ty *)calloc(ntask ? ntask : 1, sizeof(taskres_ty));
    for (size_t t = 0; t < ntask; t++)
        l2_map_init(&res[t].store, s->backend, L2_REC_SLOTS * sizeof(int32_t), 1024);

    t_a = clock();
    if (s->jobs > 1 && ntask > 1) {
        job_ty job;
        job.tasks = tasks; job.res = res; job.ntask = ntask; job.cfg = cfg;
#ifdef _WIN32
        job.next = 0;
#else
        atomic_store(&job.next, 0);
#endif
        int nt = s->jobs;
        if ((size_t)nt > ntask) nt = (int)ntask;
        if (nt > 256) nt = 256;
        l2_thread th[256];
        int spawned = 0;
        for (int k = 1; k < nt; k++) {
            if (L2_THREAD_OK(l2_thread_start(&th[spawned], l2_thread_worker, &job))) spawned++;
            else break;
        }
        l2_thread_worker(&job); /* 主线程也搬砖 */
        for (int k = 0; k < spawned; k++) l2_thread_join(th[k]);
    } else {
        for (size_t t = 0; t < ntask; t++) {
            chunk_ty ch;
            ch.A = tasks[t].A; ch.na = tasks[t].na;
            ch.B = tasks[t].B; ch.nb = tasks[t].nb;
            ch.same = tasks[t].same;
            ch.cfg = cfg;
        ch.store = &res[t].store;
            memset(ch.cnt, 0, sizeof(ch.cnt));
            clock_t c0 = clock();
            run_chunk(&ch);
            res[t].secs = (double)(clock() - c0) / CLOCKS_PER_SEC;
            memcpy(res[t].cnt, ch.cnt, sizeof(ch.cnt));
        }
    }

    /* 3b) 严格按任务顺序串行合并：固定顺序 → 固定节点 id → 与线程数无关 */
    t_b = clock();
    nodes_before = pool->n;
    for (size_t t = 0; t < ntask; t++) {
        l2_map_ty *store = &res[t].store;
        for (int q = 0; q < 4; q++) s->skips[q] += res[t].cnt[q];
        worker_seconds += res[t].secs;
        n_rec += (long long)store->count;
        for (size_t i = 0; i < store->count; i++) {
            const bigfrac_ty *v = l2_map_key(store, i);
            const int32_t *rec = (const int32_t *)l2_map_payload(store, i);
            if (!s->keep_all && l2_map_find(&s->seen, v) != (size_t)-1) continue;
            bool created;
            int32_t *dst = (int32_t *)l2_map_put_copy(&merged, v, NULL, &created);
            if (created) {
                memcpy(dst, rec, L2_REC_SLOTS * sizeof(int32_t));
                n_adopt++;
            } else {
                n_offer++;
                offer_rec(dst, rec[0], rec[1], rec[2], rec[3]);
                if (rec[L2_ALT2] != L2_LEAF)
                    offer_rec(dst, rec[L2_ALT2], rec[L2_ALT2 + 1], rec[L2_ALT2 + 2], rec[L2_ALT2 + 3]);
                if (rec[L2_ALT3] != L2_LEAF)
                    offer_rec(dst, rec[L2_ALT3], rec[L2_ALT3 + 1], rec[L2_ALT3 + 2], rec[L2_ALT3 + 3]);
            }
        }
        l2_map_free(store);
    }
    free(res);
    free(tasks);

    if (prof) t_c = clock();
    /* 4) 落表：为每值分配节点 id（best + 至多 2 备选）。 */
    l2_map_ty *L = (l2_map_ty *)malloc(sizeof(l2_map_ty));
    l2_map_init(L, s->backend, 3 * sizeof(int32_t), merged.count ? merged.count : 16);
    for (size_t i = 0; i < merged.count; i++) {
        const bigfrac_ty *v = l2_map_key(&merged, i);
        const int32_t *rec = (const int32_t *)l2_map_payload(&merged, i);
        int32_t best = l2_pool_add_node(pool, rec[0], rec[1], rec[2]);
        int32_t a2 = -1, a3 = -1;
        if (rec[L2_ALT2] != L2_LEAF)
            a2 = l2_pool_add_node(pool, rec[L2_ALT2], rec[L2_ALT2 + 1], rec[L2_ALT2 + 2]);
        if (rec[L2_ALT3] != L2_LEAF)
            a3 = l2_pool_add_node(pool, rec[L2_ALT3], rec[L2_ALT3 + 1], rec[L2_ALT3 + 2]);
        bool created;
        int32_t *slot = (int32_t *)l2_map_put_copy(L, v, NULL, &created);
        slot[0] = best; slot[1] = a2; slot[2] = a3;
    }
    l2_map_free(&merged);

    /* 字面量对自身值永远最优，直接覆盖。 */
    if (s->keep_all || l2_map_find(&s->seen, &lit_val) == (size_t)-1) {
        bool created;
        int32_t *slot = (int32_t *)l2_map_put_copy(L, &lit_val, NULL, &created);
        slot[0] = lit; slot[1] = -1; slot[2] = -1;
    }
    bigfrac_free(&lit_val);

    if (prof) {
        double t_done = (double)(clock() - t_c) / CLOCKS_PER_SEC;
        double enum_s = (double)(t_b - t_a) / CLOCKS_PER_SEC;
        double merge_s = (double)(t_c - t_b) / CLOCKS_PER_SEC;
        double ipc = enum_s - worker_seconds / (s->jobs > 0 ? (double)s->jobs : 1.0);
        char b_rec[32], b_ad[32], b_of[32], b_nd[32];
        fmt_thousands(b_rec, sizeof(b_rec), n_rec);
        fmt_thousands(b_ad, sizeof(b_ad), n_adopt);
        fmt_thousands(b_of, sizeof(b_of), n_offer);
        fmt_thousands(b_nd, sizeof(b_nd), (long long)(pool->n - nodes_before));
        fprintf(stderr,
            "    [计时 n=%d] 并行枚举 %.2fs | 合并 %.2fs | 落表 %.2fs"
            " | |S_{%d}\\|=%zu 任务=%zu\n"
            "        worker 累计 %.1fs（扣除后 IPC/调度 ≈ %.1fs），"
            "记录 %s｜直收 %s｜二次合并 %s｜新节点 %s\n",
            n, enum_s, merge_s, t_done, n, L->count, ntask,
            worker_seconds, ipc, b_rec, b_ad, b_of, b_nd);
    }
    store_layer(s, n, L);
}

/* ------------------------------------------------------------------ */
/* 求解器生命周期                                                        */
/* ------------------------------------------------------------------ */

void l2_solver_init(l2_solver_ty *s, const l2_params_ty *prm, int32_t max_n,
        int32_t jobs, l2_map_backend_e backend, bool use_cache, bool quiet,
        const char *cache_dir)
{
    memset(s, 0, sizeof(*s));
    s->max_n = max_n;
    s->jobs = jobs;
    s->backend = backend;
    s->exact = prm->exact;
    s->keep_all = prm->keep_all;
    s->quiet = quiet;
    s->use_cache = use_cache;
    s->cache_dir = cache_dir;

    if (s->exact) {
        s->max_bits = prm->bits ? prm->bits : 4096;
        s->val_limit = INT64_MIN; /* None */
        s->exp_max = INT64_MIN;
        s->value_bits = s->max_bits;
        s->has_lim = false;
        s->has_exp = false;
    } else {
        s->max_bits = prm->bits ? prm->bits : 80;
        s->val_limit = prm->limit;   /* INT64_MIN = None */
        s->exp_max = prm->exp;       /* INT64_MIN = None */
        s->value_bits = INT64_MIN;
        s->has_lim = (prm->limit != INT64_MIN);
        s->has_exp = (prm->exp != INT64_MIN);
    }
    s->pow_bits = s->max_bits;
    bigint_bin_init(&s->lim_bi);
    if (s->has_lim) {
        bigint_bin_ty nl;
        bigint_bin_init(&nl);
        bigint_bin_from_i64(&nl, s->val_limit);
        bigint_bin_abs(&nl);
        bigint_bin_copy(&s->lim_bi, &nl);
        bigint_bin_free(&nl);
    }
    bigint_bin_init(&s->exp_bi);
    bigint_bin_init(&s->nexp_bi);

    l2_pool_init(&s->pool);
    s->layers = (l2_map_ty **)calloc((size_t)max_n + 2, sizeof(l2_map_ty *));
    s->packed = (l2_packed_ty **)calloc((size_t)max_n + 2, sizeof(l2_packed_ty *));
    s->packed_len = (size_t *)calloc((size_t)max_n + 2, sizeof(size_t));
    s->packed_built = (bool *)calloc((size_t)max_n + 2, sizeof(bool));
    l2_map_init(&s->seen, backend, 0, 1024);

    if (use_cache) l2_cache_load(s, NULL);
    l2_ensure(s, max_n);
}

bool l2_ensure(l2_solver_ty *s, int32_t n)
{
    int32_t target = n < s->max_n ? n : s->max_n;
    bool built_new = false;
    if (s->depth == 0) {
        l2_map_ty *L = (l2_map_ty *)malloc(sizeof(l2_map_ty));
        l2_map_init(L, s->backend, 3 * sizeof(int32_t), 8);
        bigfrac_ty two;
        bigfrac_init(&two);
        l2_set_i64(&two, 2, 1);
        int32_t leaf = l2_pool_add_leaf(&s->pool, 1);
        bool created;
        int32_t *slot = (int32_t *)l2_map_put_move(L, &two, NULL, &created);
        slot[0] = leaf; slot[1] = -1; slot[2] = -1;
        bigfrac_free(&two);
        store_layer(s, 1, L);
        progress(s, 1, s->build_seconds);
    }
    while (s->depth < target) {
        clock_t c0 = clock();
        build_layer(s, s->depth + 1);
        s->build_seconds += (double)(clock() - c0) / CLOCKS_PER_SEC;
        progress(s, s->depth, s->build_seconds);
        built_new = true;
    }
    if (built_new && s->use_cache) l2_cache_save(s);
    return built_new;
}

int32_t l2_solve(l2_solver_ty *s, const bigfrac_ty *x, int32_t *node)
{
    int32_t hi = s->max_n < s->depth ? s->max_n : s->depth;
    for (int32_t n = 1; n <= hi; n++) {
        size_t i = l2_map_find(s->layers[n], x);
        if (i != (size_t)-1) {
            *node = ((int32_t *)l2_map_payload(s->layers[n], i))[0];
            return n;
        }
    }
    return 0;
}

long long l2_self_verify(l2_solver_ty *s)
{
    int32_t hi = s->max_n < s->depth ? s->max_n : s->depth;
    long long checked = 0;
    for (int32_t n = 1; n <= hi; n++) {
        l2_map_ty *L = s->layers[n];
        for (size_t i = 0; i < L->count; i++) {
            int32_t nid = ((int32_t *)l2_map_payload(L, i))[0];
            size_t len = (size_t)s->pool.length[nid];
            char *buf = (char *)malloc(len + 1);
            l2_render(&s->pool, nid, buf);
            bigfrac_ty val;
            l2_eval(&s->pool, nid, &val);
            if (bigfrac_cmp(&val, l2_map_key(L, i)) != 0) {
                fprintf(stderr, "自检失败 n=%d 求值不符：%s\n", n, buf);
                free(buf); bigfrac_free(&val);
                return -1;
            }
            if (s->pool.twos[nid] != n) {
                fprintf(stderr, "自检失败 n=%d 计数不符：%s 用了 %d 个 2\n",
                        n, buf, s->pool.twos[nid]);
                free(buf); bigfrac_free(&val);
                return -1;
            }
            if (strlen(buf) != (size_t)s->pool.length[nid]) {
                fprintf(stderr, "自检失败 n=%d 长度预测不符：%s\n", n, buf);
                free(buf); bigfrac_free(&val);
                return -1;
            }
            free(buf);
            bigfrac_free(&val);
            checked++;
        }
    }
    return checked;
}

void l2_solver_free(l2_solver_ty *s)
{
    for (int32_t n = 1; n <= s->max_n + 1; n++) {
        if (s->layers && s->layers[n]) { l2_map_free(s->layers[n]); free(s->layers[n]); }
        if (s->packed && s->packed[n]) free(s->packed[n]);
    }
    free(s->layers);
    free(s->packed);
    free(s->packed_len);
    free(s->packed_built);
    l2_map_free(&s->seen);
    l2_pool_free(&s->pool);
    bigint_bin_free(&s->lim_bi);
    bigint_bin_free(&s->exp_bi);
    bigint_bin_free(&s->nexp_bi);
}
