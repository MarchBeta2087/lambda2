/* test_cache.c —— 缓存往返：冷启动落盘 → 热启动加载 → 增量续算，
 * 三者产出的「插入序 expr=value」指纹必须完全一致。 */
#include "l2.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#else
#include <sys/stat.h>
#endif

static int fails = 0;
#define CHECK(cond, fmt, ...) do { \
    if (!(cond)) { printf("FAIL %s:%d " fmt "\n", __FILE__, __LINE__, ##__VA_ARGS__); fails++; } \
} while (0)

/* 层的规范指纹（插入序） */
static uint64_t layer_signature(l2_solver_ty *s)
{
    uint64_t h = 1469598103934665603ULL;
    for (int n = 1; n <= s->depth; n++) {
        l2_map_ty *L = s->layers[n];
        h = (h ^ (uint64_t)n) * 1099511628211ULL;
        for (size_t i = 0; i < L->count; i++) {
            int32_t nid = ((int32_t *)l2_map_payload(L, i))[0];
            char *e = malloc((size_t)s->pool.length[nid] + 1);
            l2_render(&s->pool, nid, e);
            for (const char *q = e; *q; q++) h = (h ^ (unsigned char)*q) * 1099511628211ULL;
            h = (h ^ 0x5AU) * 1099511628211ULL;
            char *vs = l2_frac_str_dyn(l2_map_key(L, i));
            for (const char *q = vs; *q; q++) h = (h ^ (unsigned char)*q) * 1099511628211ULL;
            free(e);
            free(vs);
        }
    }
    return h;
}

int main(void)
{
#ifdef _WIN32
    char dir[] = ".\\l2_cache_test_dir";
#else
    char dir[] = "./l2_cache_test_dir";
#endif
#ifdef _WIN32
    _mkdir(dir);
#else
    mkdir(dir, 0777);
#endif
    /* 清掉旧缓存 */
    l2_clear_cache(dir);

    l2_params_ty prm = { 1000000, 20, 0, false, false };

    /* 冷启动到 6 */
    l2_solver_ty s1;
    l2_solver_init(&s1, &prm, 6, 1, L2_MAP_OPEN_E, true, true, dir);
    CHECK(s1.cache_bytes > 0, "cold save");
    CHECK(s1.depth == 6, "cold depth=%d", s1.depth);

    /* 热启动到 6：应直接吃缓存 */
    l2_solver_ty s2;
    l2_solver_init(&s2, &prm, 6, 1, L2_MAP_OPEN_E, true, true, dir);
    CHECK(s2.cache_loaded, "warm load");
    CHECK(s2.depth == 6, "warm depth=%d", s2.depth);

    /* 从 6 缓存续到 8 */
    l2_solver_ty s3;
    l2_solver_init(&s3, &prm, 8, 1, L2_MAP_OPEN_E, true, true, dir);
    CHECK(s3.cache_loaded && s3.depth == 8, "deepen depth=%d", s3.depth);

    /* 全新冷算到 8 作为基准 */
    l2_solver_ty s4;
    l2_solver_init(&s4, &prm, 8, 1, L2_MAP_OPEN_E, false, true, dir);

    uint64_t h3 = layer_signature(&s3), h4 = layer_signature(&s4), h1 = layer_signature(&s1), h2 = layer_signature(&s2);
    CHECK(h1 == h2, "cold vs warm sig");
    /* 注意：s3 的前 6 层来自缓存、后 2 层新算，必须与全冷 s4 完全一致 */
    CHECK(h3 == h4, "deepen vs cold8 sig: %016llx vs %016llx",
          (unsigned long long)h3, (unsigned long long)h4);

    /* 指纹算法与 Python 对齐：canonical JSON + sha256 前 16 位（已知向量） */
    l2_solver_ty s5;
    l2_solver_init(&s5, &prm, 7, 1, L2_MAP_OPEN_E, false, true, dir);
    char pj[256];
    l2_params_json(&s5, pj, sizeof(pj));
    CHECK(strcmp(pj, "{\"bits\":80,\"exact\":false,\"exp\":20,\"format\":\"2\","
                     "\"keep_all\":false,\"limit\":1000000,\"version\":\"1.2.0\"}") == 0,
          "params json = %s", pj);

    l2_solver_free(&s1);
    l2_solver_free(&s2);
    l2_solver_free(&s3);
    l2_solver_free(&s4);
    l2_solver_free(&s5);
    printf("%d cache files remain\n", l2_clear_cache(dir));
    printf(fails ? "test_cache: %d FAILURES\n" : "test_cache: OK\n", fails);
    return fails ? 1 : 0;
}
