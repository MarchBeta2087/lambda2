/* cache.c —— 参数指纹、二进制缓存（替代 pickle）、原子写、清理。
 *
 * 指纹与 Python 版逐字节同源：对 canonical 参数 JSON（键按 sort_keys 升序）
 * 取 sha256 前 16 位十六进制。缓存文件名用 lambda2c_ 前缀与 .bin 扩展名，
 * 与 Python 的 pickle 缓存互不干扰。
 */
#include "l2.h"
#include "sha256.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <windows.h>
#define L2_MKDIR(p) _mkdir(p)
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#define L2_MKDIR(p) mkdir(p, 0777)
#endif

/* 递归建目录（对齐 Python os.makedirs(exist_ok=True)，尽力而为不报错） */
static void mkdir_p(const char *path)
{
    char buf[4200];
    size_t i = 0;
    snprintf(buf, sizeof(buf), "%.*s", (int)sizeof(buf) - 1, path);
    for (; buf[i]; i++) {
        if ((buf[i] == '/' || buf[i] == '\\') && i > 0) {
            char save = buf[i];
            buf[i] = '\0';
            L2_MKDIR(buf); /* EEXIST 忽略 */
            buf[i] = save;
        }
    }
    L2_MKDIR(buf);
}

#define MAX_CACHE_BYTES (400LL * 1024 * 1024)
#define MAGIC 0x4C324331u /* "L2C1" */

/* ---- 动态字节缓冲 ---- */

typedef struct {
    uint8_t *p; size_t len, cap;
} buf_ty;

static void buf_put(buf_ty *b, const void *src, size_t n)
{
    if (b->len + n > b->cap) {
        size_t nc = b->cap ? b->cap : 4096;
        while (nc < b->len + n) nc *= 2;
        b->p = (uint8_t *)realloc(b->p, nc);
        b->cap = nc;
    }
    memcpy(b->p + b->len, src, n);
    b->len += n;
}

static void buf_u32(buf_ty *b, uint32_t v) { buf_put(b, &v, 4); }
static void buf_u64(buf_ty *b, uint64_t v) { buf_put(b, &v, 8); }
static void buf_i32(buf_ty *b, int32_t v) { buf_put(b, &v, 4); }

typedef struct {
    const uint8_t *p; size_t len, pos;
    int bad;
} rd_ty;

static int rd_get(rd_ty *r, void *dst, size_t n)
{
    if (r->pos + n > r->len) { r->bad = 1; return 0; }
    memcpy(dst, r->p + r->pos, n);
    r->pos += n;
    return 1;
}

static uint32_t rd_u32(rd_ty *r) { uint32_t v = 0; rd_get(r, &v, 4); return v; }
static uint64_t rd_u64(rd_ty *r) { uint64_t v = 0; rd_get(r, &v, 8); return v; }
static int32_t rd_i32(rd_ty *r) { int32_t v = 0; rd_get(r, &v, 4); return v; }

/* ---- 参数 JSON（与 Python json.dumps(params, sort_keys=True) 逐字节一致） ---- */

void l2_params_json(const l2_solver_ty *s, char *buf, size_t cap)
{
    char lim[32], exp[32];
    if (s->val_limit == INT64_MIN) snprintf(lim, sizeof(lim), "null");
    else snprintf(lim, sizeof(lim), "%lld", (long long)s->val_limit);
    if (s->exp_max == INT64_MIN) snprintf(exp, sizeof(exp), "null");
    else snprintf(exp, sizeof(exp), "%lld", (long long)s->exp_max);
    snprintf(buf, cap,
             "{\"bits\":%lld,\"exact\":%s,\"exp\":%s,\"format\":\"%s\","
             "\"keep_all\":%s,\"limit\":%s,\"version\":\"%s\"}",
             (long long)s->max_bits,
             s->exact ? "true" : "false",
             exp, L2_CACHE_FORMAT,
             s->keep_all ? "true" : "false",
             lim, L2_VERSION);
}

void l2_cache_path(const l2_solver_ty *s, const char *base, char *out, size_t cap)
{
    char params[256];
    l2_params_json(s, params, sizeof(params));
    sha256_ctx_ty ctx;
    uint8_t digest[32];
    sha256_init(&ctx);
    sha256_update(&ctx, params, strlen(params));
    sha256_final(&ctx, digest);
    char fp[17];
    static const char HEX[] = "0123456789abcdef";
    for (int i = 0; i < 8; i++) {
        fp[i * 2] = HEX[digest[i] >> 4];
        fp[i * 2 + 1] = HEX[digest[i] & 15];
    }
    fp[16] = '\0';
    snprintf(out, cap, "%s%c%s%sv%s_%s.bin", base,
#ifdef _WIN32
             '\\',
#else
             '/',
#endif
             "lambda2c_cache_", "", L2_CVERSION, fp);
}

static void cache_base_dir(const l2_solver_ty *s, char *out, size_t cap)
{
    if (s->cache_dir && s->cache_dir[0]) {
        snprintf(out, cap, "%s", s->cache_dir);
        return;
    }
    const char *env = getenv("LAMBDA2_CACHE_DIR");
    if (env && env[0]) {
        snprintf(out, cap, "%s", env);
        return;
    }
#ifdef _WIN32
    const char *t = getenv("TEMP");
    snprintf(out, cap, "%s", t && t[0] ? t : "C:\\Windows\\Temp");
#else
    const char *t = getenv("TMPDIR");
    snprintf(out, cap, "%s", t && t[0] ? t : "/tmp");
#endif
}

/* ---- 键的序列化 ---- */

static void buf_bigint(buf_ty *b, const bigint_bin_ty *x)
{
    buf_i32(b, (int32_t)x->sign);
    buf_u32(b, (uint32_t)x->len);
    for (size_t i = 0; i < x->len; i++) buf_u32(b, x->limbs[i]);
}

static void rd_bigint(rd_ty *r, bigint_bin_ty *x)
{
    if (r->bad) return;
    int32_t sign = rd_i32(r);
    uint32_t len = rd_u32(r);
    bigint_bin_init(x);
    if (len == 0) return;
    x->limbs = (uint32_t *)malloc(len * sizeof(uint32_t));
    for (uint32_t i = 0; i < len; i++) x->limbs[i] = rd_u32(r);
    x->len = len;
    x->cap = len;
    x->sign = (bigint_sign_ty)sign;
}

static void buf_frac(buf_ty *b, const bigfrac_ty *v)
{
    buf_bigint(b, &v->num);
    buf_bigint(b, &v->den);
}

/* ---- 保存 ---- */

void l2_cache_save(l2_solver_ty *s)
{
    char base[4096];
    cache_base_dir(s, base, sizeof(base));
    buf_ty body = {0};
    buf_u32(&body, MAGIC);
    char params[256];
    l2_params_json(s, params, sizeof(params));
    uint32_t plen = (uint32_t)strlen(params);
    buf_u32(&body, plen);
    buf_put(&body, params, plen);
    /* 节点池 */
    size_t pn = s->pool.n;
    buf_u64(&body, (uint64_t)pn);
    for (size_t i = 0; i < pn; i++) buf_put(&body, &s->pool.code[i], 1);
    for (size_t i = 0; i < pn; i++) buf_put(&body, &s->pool.prec[i], 1);
    for (size_t i = 0; i < pn; i++) buf_i32(&body, s->pool.left[i]);
    for (size_t i = 0; i < pn; i++) buf_i32(&body, s->pool.right[i]);
    for (size_t i = 0; i < pn; i++) buf_i32(&body, s->pool.length[i]);
    for (size_t i = 0; i < pn; i++) buf_i32(&body, s->pool.twos[i]);
    /* 层 */
    uint32_t nl = 0;
    for (int32_t n = 1; n <= s->max_n; n++) if (s->layers[n]) nl++;
    buf_u32(&body, nl);
    for (int32_t n = 1; n <= s->max_n; n++) {
        l2_map_ty *L = s->layers[n];
        if (!L) continue;
        buf_i32(&body, n);
        buf_u64(&body, (uint64_t)L->count);
        for (size_t i = 0; i < L->count; i++) {
            buf_frac(&body, l2_map_key(L, i));
            const int32_t *rec = (const int32_t *)l2_map_payload(L, i);
            for (int k = 0; k < 3; k++) buf_i32(&body, rec[k]);
        }
    }
    if ((int64_t)body.len + 32 > MAX_CACHE_BYTES) {
        if (!s->quiet)
            fprintf(stderr, "  [缓存] 结果约 %.0f MiB，超过上限 %lld MiB，跳过写入\n",
                    (double)body.len / 1048576.0, (long long)(MAX_CACHE_BYTES / 1048576));
        free(body.p);
        return;
    }
    sha256_ctx_ty ctx;
    uint8_t digest[32];
    sha256_init(&ctx);
    sha256_update(&ctx, body.p, body.len);
    sha256_final(&ctx, digest);

    char path[4200];
    l2_cache_path(s, base, path, sizeof(path));
    mkdir_p(base); /* 目录不存在也要能落盘 */
    char tmp[4300];
    unsigned long tag = (unsigned long)time(NULL) * 65599u
                      + (unsigned long)(uintptr_t)path;
#ifdef _WIN32
    tag = tag * 131 + (unsigned long)GetCurrentProcessId();
#endif
    snprintf(tmp, sizeof(tmp), "%.4100s.tmp.%lX", path, tag);
    FILE *fh = fopen(tmp, "wb");
    if (!fh) { free(body.p); return; }
    fwrite(digest, 1, 32, fh);
    fwrite(body.p, 1, body.len, fh);
    fflush(fh);
#ifdef _WIN32
    _commit(_fileno(fh));
#else
    fsync(fileno(fh));
#endif
    fclose(fh);
    free(body.p);
#ifdef _WIN32
    remove(path); /* Windows rename 不覆盖既有文件 */
#endif
    if (rename(tmp, path) != 0) {
        remove(tmp);
        if (!s->quiet)
            fprintf(stderr, "  [缓存] 写入失败（%s），本次结果未持久化；"
                            "可用 --cache-dir 指定可写目录\n", strerror(errno));
        return;
    }
    s->cache_bytes = body.len; /* 已 free，仅存计数用于状态 */
    snprintf(s->cache_path, sizeof(s->cache_path), "%.4200s", path);
}

/* ---- 加载 ---- */

bool l2_cache_load(l2_solver_ty *s, const char *path)
{
    char own[4200];
    if (!path) {
        char base[4096];
        cache_base_dir(s, base, sizeof(base));
        l2_cache_path(s, base, own, sizeof(own));
        path = own;
    }
    FILE *fh = fopen(path, "rb");
    if (!fh) return false;
    int ok = false;
    uint8_t *blob = NULL;
    long fsz;
    if (fseek(fh, 0, SEEK_END) != 0) { fclose(fh); return false; }
    fsz = ftell(fh);
    if (fsz < 32 || fsz > 2000000000L) { fclose(fh); return false; }
    rewind(fh);
    blob = (uint8_t *)malloc((size_t)fsz);
    if (!blob || fread(blob, 1, (size_t)fsz, fh) != (size_t)fsz) {
        free(blob); fclose(fh); return false;
    }
    fclose(fh);
    sha256_ctx_ty ctx;
    uint8_t digest[32];
    sha256_init(&ctx);
    sha256_update(&ctx, blob + 32, (size_t)fsz - 32);
    sha256_final(&ctx, digest);
    if (memcmp(digest, blob, 32) != 0) { free(blob); return false; }

    rd_ty r = { blob + 32, (size_t)fsz - 32, 0, 0 };
    if (rd_u32(&r) != MAGIC) goto done;
    uint32_t plen = rd_u32(&r);
    if (plen > 1024 || r.pos + plen > r.len) goto done;
    char params[1025];
    memcpy(params, r.p + r.pos, plen);
    params[plen] = '\0';
    r.pos += plen;
    char mine[256];
    l2_params_json(s, mine, sizeof(mine));
    if (strcmp(params, mine) != 0) goto done;

    /* 池 */
    uint64_t pn = rd_u64(&r);
    if (pn > (uint64_t)(r.len - r.pos)) goto done; /* 至少每节点 1 字节 */
    l2_pool_free(&s->pool);
    l2_pool_init(&s->pool);
    s->pool.n = (size_t)pn;
    s->pool.cap = (size_t)pn + 1;
    /* 按 cap 分配：若只分配 pn，续算时首个 add_node 会越界写（堆破坏） */
    s->pool.code = (int8_t *)malloc(s->pool.cap * sizeof(int8_t));
    s->pool.prec = (int8_t *)malloc(s->pool.cap * sizeof(int8_t));
    s->pool.left = (int32_t *)malloc(s->pool.cap * sizeof(int32_t));
    s->pool.right = (int32_t *)malloc(s->pool.cap * sizeof(int32_t));
    s->pool.length = (int32_t *)malloc(s->pool.cap * sizeof(int32_t));
    s->pool.twos = (int32_t *)malloc(s->pool.cap * sizeof(int32_t));
    rd_get(&r, s->pool.code, (size_t)pn);
    rd_get(&r, s->pool.prec, (size_t)pn);
    for (uint64_t i = 0; i < pn; i++) s->pool.left[i] = rd_i32(&r);
    for (uint64_t i = 0; i < pn; i++) s->pool.right[i] = rd_i32(&r);
    for (uint64_t i = 0; i < pn; i++) s->pool.length[i] = rd_i32(&r);
    for (uint64_t i = 0; i < pn; i++) s->pool.twos[i] = rd_i32(&r);
    if (r.bad) goto done;

    /* 层 */
    uint32_t nl = rd_u32(&r);
    if (nl > 64 || nl > (uint32_t)(r.len - r.pos)) goto done;
    bool got1 = false;
    for (uint32_t li = 0; li < nl; li++) {
        int32_t n = rd_i32(&r);
        uint64_t count = rd_u64(&r);
        if (n < 1 || n > s->max_n || count > (r.len - r.pos) / 16) {
            /* n 超过 max_n 或异常：与 Python 一致，停止加载 */
            if (n > s->max_n) break;
            goto done;
        }
        l2_map_ty *L = (l2_map_ty *)malloc(sizeof(l2_map_ty));
        l2_map_init(L, s->backend, 3 * sizeof(int32_t), (size_t)count + 16);
        for (uint64_t i = 0; i < count; i++) {
            bigfrac_ty k;
            bigfrac_init(&k);
            rd_bigint(&r, &k.num);
            rd_bigint(&r, &k.den);
            if (r.bad) { bigfrac_free(&k); l2_map_free(L); free(L); goto done; }
            bool created;
            int32_t *slot = (int32_t *)l2_map_put_move(L, &k, NULL, &created);
            slot[0] = rd_i32(&r);
            slot[1] = rd_i32(&r);
            slot[2] = rd_i32(&r);
            bigfrac_free(&k); /* put_move 已把 k 清零；这里释放的是残留（零初始化，安全） */
        }
        if (r.bad) { l2_map_free(L); free(L); goto done; }
        /* 直接落表（复刻 _load_cache 的 _store_layer 路径） */
        s->layers[n] = L;
        s->packed_built[n] = false;
        if (!s->keep_all) {
            for (size_t i = 0; i < L->count; i++) {
                bool cr;
                l2_map_put_copy(&s->seen, l2_map_key(L, i), NULL, &cr);
            }
        }
        if (n > s->depth) s->depth = n;
        got1 = got1 || (n == 1);
    }
    ok = got1 && s->depth >= 1;
    if (ok) {
        s->cache_loaded = true;
        s->cache_bytes = (size_t)fsz;
        snprintf(s->cache_path, sizeof(s->cache_path), "%.4200s", path);
    }
done:
    free(blob);
    return ok;
}

/* ---- 清理 ---- */

int l2_clear_cache(const char *cache_dir)
{
    char base[4096];
    l2_solver_ty fake;
    memset(&fake, 0, sizeof(fake));
    fake.cache_dir = cache_dir;
    cache_base_dir(&fake, base, sizeof(base));

    int removed = 0;
#ifdef _WIN32
    char pat[4200];
    snprintf(pat, sizeof(pat), "%s\\lambda2c_cache_v*.bin", base);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
    char full[4300];
            snprintf(full, sizeof(full), "%.4000s\\%.260s", base, fd.cFileName);
            if (DeleteFileA(full)) removed++;
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
#else
    DIR *d = opendir(base);
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            const char *nm = de->d_name;
            size_t l = strlen(nm);
            if (strncmp(nm, "lambda2c_cache_v", 16) == 0 && l > 4 &&
                strcmp(nm + l - 4, ".bin") == 0) {
                char full[4300];
                snprintf(full, sizeof(full), "%s/%s", base, nm);
                if (remove(full) == 0) removed++;
            }
        }
        closedir(d);
    }
#endif
    return removed;
}
