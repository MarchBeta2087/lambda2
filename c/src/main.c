/* main.c —— CLI：与 lambda2.py 的输出一字一句对齐（含提示语、表头、JSON 键序）。 */
#include "l2.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

static const char *g_prog = "lambda2c";

static void die_arg(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "%s: error: ", g_prog);
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    exit(2);
}

static void usage(void)
{
    printf(
        "usage: lambda2c [x] [y] [--max-n N] [--limit L] [--exp-max E] [--max-bits B]\n"
        "                [--exact] [--keep-all] [--show-set N] [--self-verify] [--json]\n"
        "                [--quiet] [--jobs K] [--store S] [--no-cache]\n"
        "                [--cache-dir DIR] [--clear-cache] [--version]\n"
        "\n"
        "λ₂(x)：用 +、−、×、÷、乘方与拼接（22、222…）表示 x 所需的最少 2 的个数。\n"
        "\n"
        "  x                  目标数（默认 11；支持整数、分数如 3/2、负分数、小数）\n"
        "  y                  若给出，打印 [x, y] 区间表（每步 +1）\n"
        "  --max-n N          搜索的 2 的个数上限（默认 7）\n"
        "  --limit L          约束模型下中间结果绝对值上限（默认 1000000；0 = 不限）\n"
        "  --exp-max E        约束模型下乘方指数绝对值上限（默认 20；0 = 不限）\n"
        "  --max-bits B       乘方位长护栏；默认 80（约束模型）/ 4096（--exact）\n"
        "  --exact            无剪枝模型：取消 --limit 与 --exp-max，只留 --max-bits\n"
        "  --keep-all         关闭最小层剪枝，第 n 层保留「恰好 n 个 2 能表示」的全体值\n"
        "  --show-set N       列出第 N 层的全部数\n"
        "  --self-verify      枚举后逐值复核求值、2 的个数与长度预测\n"
        "  --json             以 JSON 输出（仅单值模式）\n"
        "  --quiet            不打印逐层进度\n"
        "  --jobs K           K 个线程并行构造每层（结果与单线程逐字节一致；0 = 用满 CPU）\n"
        "  --store S          层存储后端：open（默认）| chain | sorted\n"
        "  --no-cache         不使用磁盘缓存\n"
        "  --cache-dir DIR    缓存目录（默认系统临时目录，或环境变量 LAMBDA2_CACHE_DIR）\n"
        "  --clear-cache      清除缓存后退出\n"
        "  --version          打印版本\n"
        "\n"
        "示例：lambda2c 11 | lambda2c 0 30 | lambda2c --exact 2097152 | lambda2c --show-set 3\n");
}

static int parse_i64(const char *s, long long *out)
{
    char *end;
    errno = 0;
    long long v = strtoll(s, &end, 10);
    while (*end == ' ') end++;
    if (*end != '\0' || end == s || errno == ERANGE) return 0;
    *out = v;
    return 1;
}

/* 位置参数是否「以 -数字 或 -.数字 开头」（复刻 argparse 放宽的负数匹配器） */
static int looks_negative_number(const char *s)
{
    if (s[0] != '-') return 0;
    if (isdigit((unsigned char)s[1])) return 1;
    if (s[1] == '.' && isdigit((unsigned char)s[2])) return 1;
    return 0;
}

static int cpu_count(void)
{
#ifdef _WIN32
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    int n = (int)si.dwNumberOfProcessors;
    return n > 0 ? n : 1;
#else
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)n : 1;
#endif
}

/* 层值排序（--show-set 用）：比较器接收的是「指向键指针的指针」 */
static int cmp_keys(const void *pa, const void *pb)
{
    const bigfrac_ty *a = *(const bigfrac_ty *const *)pa;
    const bigfrac_ty *b = *(const bigfrac_ty *const *)pb;
    return bigfrac_cmp(a, b);
}

static void report_skips(const l2_solver_ty *s, int exact)
{
    static const char *names[4] = { "limit", "exp", "pow", "bits" };
    long long total = 0;
    for (int i = 0; i < 4; i++) total += (long long)s->skips[i];
    if (!total) return;
    char parts[256];
    size_t pos = 0;
    parts[0] = '\0';
    for (int i = 0; i < 4; i++) {
        if (!s->skips[i]) continue;
        int w = snprintf(parts + pos, sizeof(parts) - pos, "%s%s=%lld",
                         pos ? ", " : "", names[i], (long long)s->skips[i]);
        if (w > 0) pos += (size_t)w;
    }
    if (exact) {
        fprintf(stderr, "⚠ --exact 模式下护栏跳过 %lld 个候选（%s）："
                        "\n  结果在该护栏内最优，不保证是无约束最优。可加大 --max-bits 复核。\n",
                total, parts);
    } else {
        fprintf(stderr, "提示：约束模型跳过了 %lld 个候选（%s）；如需放开请用 --exact。\n",
                total, parts);
    }
}

int main(int argc, char **argv)
{
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
#endif
    /* ---- 参数 ---- */
    const char *pos[2] = { NULL, NULL };
    int npos = 0;
    long long max_n = 7, limit = 1000000, exp_max = 20, max_bits = 0;
    long long show_set = -1;
    int exact = 0, keep_all = 0, self_verify = 0, json_out = 0, quiet = 0;
    int no_cache = 0, clear_cache = 0;
    long long jobs = 1;
    const char *cache_dir = NULL;
    l2_map_backend_e backend = L2_MAP_OPEN_E;
    int sep = 0;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *val = NULL;
        if (!sep && strcmp(a, "--") == 0) { sep = 1; continue; }
        if (!sep && a[0] == '-' && a[1] == '-') {
            const char *name = a + 2;
            /* --opt=val */
            char nbuf[64];
            const char *eq = strchr(name, '=');
            if (eq) {
                size_t ln = (size_t)(eq - name);
                if (ln >= sizeof(nbuf)) die_arg("未知选项: %s", a);
                memcpy(nbuf, name, ln);
                nbuf[ln] = '\0';
                name = nbuf;
                val = eq + 1;
            }
            #define NEED_VAL() do { \
                if (!val) { if (i + 1 >= argc) die_arg("选项 --%s 需要参数", name); val = argv[++i]; } \
            } while (0)
            if (!strcmp(name, "max-n")) { NEED_VAL(); if (!parse_i64(val, &max_n)) die_arg("--max-n 需要整数"); }
            else if (!strcmp(name, "limit")) { NEED_VAL(); if (!parse_i64(val, &limit)) die_arg("--limit 需要整数"); }
            else if (!strcmp(name, "exp-max")) { NEED_VAL(); if (!parse_i64(val, &exp_max)) die_arg("--exp-max 需要整数"); }
            else if (!strcmp(name, "max-bits")) { NEED_VAL(); if (!parse_i64(val, &max_bits)) die_arg("--max-bits 需要整数"); }
            else if (!strcmp(name, "show-set")) { NEED_VAL(); if (!parse_i64(val, &show_set)) die_arg("--show-set 需要整数"); }
            else if (!strcmp(name, "jobs")) { NEED_VAL(); if (!parse_i64(val, &jobs)) die_arg("--jobs 需要整数"); }
            else if (!strcmp(name, "cache-dir")) { NEED_VAL(); cache_dir = val; }
            else if (!strcmp(name, "store")) {
                NEED_VAL();
                if (!strcmp(val, "open")) backend = L2_MAP_OPEN_E;
                else if (!strcmp(val, "chain")) backend = L2_MAP_CHAIN_E;
                else if (!strcmp(val, "sorted")) backend = L2_MAP_SORTED_E;
                else die_arg("--store 只能是 open / chain / sorted");
            }
            else if (!strcmp(name, "exact")) exact = 1;
            else if (!strcmp(name, "keep-all")) keep_all = 1;
            else if (!strcmp(name, "self-verify")) self_verify = 1;
            else if (!strcmp(name, "json")) json_out = 1;
            else if (!strcmp(name, "quiet")) quiet = 1;
            else if (!strcmp(name, "no-cache")) no_cache = 1;
            else if (!strcmp(name, "clear-cache")) clear_cache = 1;
            else if (!strcmp(name, "version")) { printf("%s %s (对齐 lambda2.py %s)\n", g_prog, L2_CVERSION, L2_VERSION); return 0; }
            else if (!strcmp(name, "help")) { usage(); return 0; }
            else die_arg("未知选项: %s", a);
            #undef NEED_VAL
        } else if (!sep && a[0] == '-' && a[1] != '\0' && !looks_negative_number(a)) {
            die_arg("未知选项: %s", a);
        } else {
            if (npos >= 2) die_arg("无法解析的参数: %s", a);
            pos[npos++] = a;
        }
    }

    if (clear_cache) {
        printf("已清除 %d 个缓存文件。\n", l2_clear_cache(cache_dir));
        return 0;
    }

    if (max_n < 1) die_arg("max_n 至少为 1");
    if (max_bits < 0) die_arg("--max-bits 至少为 1（想“不限”请给一个很大的值）");

    int cpus = cpu_count();
    int j = (int)(jobs <= 0 ? cpus : jobs);
    if (j > cpus) {
        j = cpus;
        if (!quiet) fprintf(stderr, "  [并行] --jobs 超出可用 CPU，收敛到 %d\n", cpus);
    }

    /* 解析目标数 */
    bigfrac_ty x, y;
    int has_x = npos >= 1, has_y = npos >= 2;
    bigfrac_init(&x);
    bigfrac_init(&y);
    if (has_x && !l2_frac_parse(&x, pos[0]))
        die_arg("无法解析数字: %s（支持整数、分数如 3/2 或 -5/4、小数、负数）", pos[0]);
    if (has_y && !l2_frac_parse(&y, pos[1]))
        die_arg("无法解析数字: %s（支持整数、分数如 3/2 或 -5/4、小数、负数）", pos[1]);

    l2_params_ty prm;
    prm.limit = (limit == 0 || exact) ? INT64_MIN : limit; /* 0 = 不限；exact 忽略 */
    prm.exp = (exp_max == 0 || exact) ? INT64_MIN : exp_max;
    prm.bits = max_bits; /* 0 → 默认 80/4096 */
    prm.exact = exact != 0;
    prm.keep_all = keep_all != 0;

    l2_solver_ty s;
    l2_solver_init(&s, &prm, (int32_t)max_n, j, backend, !no_cache, quiet, cache_dir);

    if (self_verify) {
        long long checked = l2_self_verify(&s);
        if (checked < 0) {
            fprintf(stderr, "自检失败！\n");
            return 1;
        }
        printf("自检通过：复核 %lld 个值（求值、2 的个数、长度预测均一致）。\n", checked);
    }

    char *xs = l2_frac_str_dyn(&x);

    /* ---- --show-set ---- */
    if (show_set >= 0) {
        int n = (int)show_set;
        if (!(1 <= n && n <= s.depth))
            die_arg("--show-set 需要在 1 到当前深度 %d 之间", s.depth);
        l2_map_ty *L = s.layers[n];
        char what[64];
        if (keep_all) snprintf(what, sizeof(what), "恰好 %d 个 2 能表示", n);
        else snprintf(what, sizeof(what), "λ₂ 恰好等于 %d", n);
        printf("S_%d（%s 的数，共 %zu 个）：\n", n, what, L->count);
        if (L->count > 20000 && !quiet)
            fprintf(stderr, "（数量很大，建议重定向到文件，或减小 --max-n）\n");
        /* 按值排序（v1.0.0 同名 API：sorted(layer)）；数组本身可变，键只读 */
        bigfrac_ty const **keys = malloc(L->count * sizeof(*keys));
        for (size_t i = 0; i < L->count; i++) keys[i] = l2_map_key(L, i);
        qsort((void *)keys, L->count, sizeof(*keys), cmp_keys);
        for (size_t i = 0; i < L->count; i++) {
            size_t idx = l2_map_find(L, keys[i]);
            int32_t nid = ((int32_t *)l2_map_payload(L, idx))[0];
            size_t len = (size_t)s.pool.length[nid];
            char *expr = malloc(len + 1);
            l2_render(&s.pool, nid, expr);
            char *vs = l2_frac_str_dyn(keys[i]);
            printf("  %24s = %s\n", expr, vs);
            free(expr);
            free(vs);
        }
        free((void *)keys);
        report_skips(&s, exact);
        l2_solver_free(&s);
        return 0;
    }

    /* ---- 区间表 ---- */
    if (has_y) {
        bigfrac_ty lo = x, hi = y, tswap;
        if (bigfrac_cmp(&lo, &hi) > 0) {
            tswap = lo; lo = hi; hi = tswap;
        }
        int depth = s.max_n < s.depth ? s.max_n : s.depth;
        /* Python 按码点补位，C 的 %*s 按字节补位：λ₂(x) 共 5 码点，预置 1 空格等效 */
        printf("%8s | %6s | 最优表示\n", "x", " λ₂(x)");
        for (int i = 0; i < 56; i++) putchar('-');
        putchar('\n');
        bigfrac_ty step;
        bigfrac_init(&step);
        l2_set_i64(&step, 1, 1);
        bigfrac_ty cur;
        bigfrac_init(&cur);
        bigfrac_copy(&cur, &lo);
        while (bigfrac_cmp(&cur, &hi) <= 0) {
            char *buf = l2_frac_str_dyn(&cur);
            int32_t node;
            int32_t n = l2_solve(&s, &cur, &node);
            if (!n) {
                printf("%8s | >%-5d | （可加 --max-n 加大搜索）\n", buf, depth);
            } else {
                size_t len = (size_t)s.pool.length[node];
                char *expr = malloc(len + 1);
                l2_render(&s.pool, node, expr);
                printf("%8s | %6d | %s\n", buf, n, expr);
                free(expr);
            }
            free(buf);
            bigfrac_add(&cur, &cur, &step);
        }
        bigfrac_free(&cur);
        bigfrac_free(&step);
        report_skips(&s, exact);
        l2_solver_free(&s);
        return 0;
    }

    /* ---- 单值 ---- */
    if (!has_x) {
        bigfrac_free(&x);
        bigfrac_init(&x);
        l2_set_i64(&x, 11, 1);
        free(xs);
        xs = l2_frac_str_dyn(&x);
    }
    int32_t node;
    int32_t n = l2_solve(&s, &x, &node);
    int depth = s.max_n < s.depth ? s.max_n : s.depth;

    if (json_out) {
        printf("{\"x\": \"%s\", \"found\": %s, ", xs, n ? "true" : "false");
        if (n) {
            size_t len = (size_t)s.pool.length[node];
            char *expr = malloc(len + 1);
            l2_render(&s.pool, node, expr);
            bigfrac_ty val;
            l2_eval(&s.pool, node, &val);
            char *tmp = l2_frac_str_dyn(&val);
            printf("\"lambda2\": %d, \"expr\": \"%s\", \"value\": \"%s\", \"twos\": %d, ",
                   n, expr, tmp, s.pool.twos[node]);
            free(tmp);
            bigfrac_free(&val);
            free(expr);
        } else {
            printf("\"depth\": %d, ", depth);
        }
        printf("\"exact\": %s, ", exact ? "true" : "false");
        if (n) printf("\"depth\": %d, ", depth);
        printf("\"skipped\": {\"limit\": %lld, \"exp\": %lld, \"pow\": %lld, \"bits\": %lld}}\n",
               (long long)s.skips[0], (long long)s.skips[1],
               (long long)s.skips[2], (long long)s.skips[3]);
        report_skips(&s, exact);
        l2_solver_free(&s);
        return 0;
    }

    if (!n) {
        printf("在 n ≤ %d 内找不到 %s 的表示，即 λ₂(%s) > %d%s。\n",
               depth, xs, xs, depth, exact ? "" : "（约束模型）");
        char hint[256] = "";
        size_t hp = 0;
        if (!exact)
            hp += (size_t)snprintf(hint + hp, sizeof(hint) - hp, "试试 --exact（放开 --limit/--exp-max）；");
        snprintf(hint + hp, sizeof(hint) - hp, "或加大 --max-n %d（会慢不少）", depth + 1);
        printf("可以 %s。\n", hint);
        report_skips(&s, exact);
        l2_solver_free(&s);
        return 0;
    }

    size_t len = (size_t)s.pool.length[node];
    char *expr = malloc(len + 1);
    l2_render(&s.pool, node, expr);
    bigfrac_ty check;
    l2_eval(&s.pool, node, &check);
    int good = bigfrac_cmp(&check, &x) == 0;
    char *checkstr = l2_frac_str_dyn(&check);
    printf("λ₂(%s) = %d\n", xs, n);
    printf("最优表示：%s\n", expr);
    if (good)
        printf("校验：%s = %s ✓（共使用 %d 个 2）\n", expr, checkstr, n);
    else
        printf("校验：%s = %s ✗（算出 %s，有 bug！）（共使用 %d 个 2）\n",
               expr, checkstr, checkstr, n);
    free(expr);
    bigfrac_free(&check);
    report_skips(&s, exact);
    l2_solver_free(&s);
    bigfrac_free(&x);
    bigfrac_free(&y);
    return 0;
}
