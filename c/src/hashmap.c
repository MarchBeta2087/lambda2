/* hashmap.c —— 插入序保持的键值映射，三种可换后端。
 *
 *   open   : 开放寻址线性探测（默认，缓存友好、峰值内存最省）
 *   chain  : 桶头 + next 链表（直观，指针追逐多一些）
 *   sorted : 缓冲增长有序数组 + 二分（无哈希槽，head 有序、buf≤64 线性）
 *
 * 关键契约：无论哪种后端，find 返回的是同一条目在 ent[] 里的【插入序下标】，
 * 遍历一律按 ent[] 下标 0..count-1 —— 与 Python dict 的迭代序等价。因此三种
 * 后端产出的层集合顺序、落表节点 id、最终表达式完全一致（差分对拍不挑后端）。
 */
#include "l2.h"

#include <stdlib.h>
#include <string.h>

#define MAP_NONE ((size_t)-1)

static int frac_key_cmp(const bigfrac_ty *a, const bigfrac_ty *b)
{
    int c = bigint_bin_cmp(&a->num, &b->num);
    if (c != 0) return c;
    return bigint_bin_cmp(&a->den, &b->den);
}

static uint32_t log2_ceil(size_t n)
{
    uint32_t s = 1;
    while (((size_t)1 << s) < n) s++;
    return s;
}

static bigfrac_ty *ent_key(l2_map_ty *m, size_t i)
{
    return (bigfrac_ty *)(void *)(m->ent + i * m->entry_sz);
}

void *l2_map_payload(l2_map_ty *m, size_t i)
{
    return (void *)(m->ent + i * m->entry_sz + sizeof(bigfrac_ty));
}

const bigfrac_ty *l2_map_key(const l2_map_ty *m, size_t i)
{
    return (const bigfrac_ty *)(const void *)(m->ent + i * m->entry_sz);
}

void l2_map_init(l2_map_ty *m, l2_map_backend_e be, size_t payload_sz, size_t hint)
{
    m->backend = be;
    m->payload_sz = payload_sz;
    m->entry_sz = sizeof(bigfrac_ty) + payload_sz;
    m->count = 0;
    m->ecap = hint ? hint : 16;
    m->ent = (uint8_t *)malloc(m->ecap * m->entry_sz);
    m->ehash = (uint64_t *)malloc(m->ecap * sizeof(uint64_t));
    m->slots = NULL;
    m->shift = 0;
    m->next = NULL;
    m->head = NULL;
    m->head_len = 0;
    m->buf = NULL;
    m->buf_len = 0;
    m->buf_cap = 0;
    if (be == L2_MAP_SORTED_E) {
        m->buf_cap = 64;
        m->buf = (int32_t *)malloc(m->buf_cap * sizeof(int32_t));
    } else {
        m->shift = log2_ceil(hint * 2 + 16);
        m->slots = (uint32_t *)calloc((size_t)1 << m->shift, sizeof(uint32_t));
        if (be == L2_MAP_CHAIN_E) {
            m->next = (int32_t *)malloc(m->ecap * sizeof(int32_t));
        }
    }
}

static void map_reserve_ent(l2_map_ty *m, size_t need)
{
    if (need <= m->ecap) return;
    size_t nc = m->ecap ? m->ecap : 16;
    while (nc < need) nc *= 2;
    m->ent = (uint8_t *)realloc(m->ent, nc * m->entry_sz);
    m->ehash = (uint64_t *)realloc(m->ehash, nc * sizeof(uint64_t));
    if (m->backend == L2_MAP_CHAIN_E) {
        m->next = (int32_t *)realloc(m->next, nc * sizeof(int32_t));
    }
    m->ecap = nc;
}

void l2_map_free(l2_map_ty *m)
{
    for (size_t i = 0; i < m->count; i++) {
        bigfrac_ty *k = ent_key(m, i);
        bigint_bin_free(&k->num);
        bigint_bin_free(&k->den);
    }
    free(m->ent);
    free(m->ehash);
    free(m->slots);
    free(m->next);
    free(m->head);
    free(m->buf);
    memset(m, 0, sizeof(*m));
}

/* ---- open / chain 索引 ---- */

static void index_rebuild(l2_map_ty *m)
{
    size_t ns = (size_t)1 << m->shift;
    if (m->backend == L2_MAP_CHAIN_E) {
        memset(m->slots, 0, ns * sizeof(uint32_t));
        for (size_t i = 0; i < m->count; i++) {
            uint32_t h = (uint32_t)(m->ehash[i] & (ns - 1));
            m->next[i] = (int32_t)(m->slots[h] ? m->slots[h] - 1 : 0xFFFFFFFFu);
            m->slots[h] = (uint32_t)i + 1;
        }
    } else {
        memset(m->slots, 0, ns * sizeof(uint32_t));
        for (size_t i = 0; i < m->count; i++) {
            uint32_t h = (uint32_t)(m->ehash[i] & (ns - 1));
            while (m->slots[h]) h = (h + 1) & (uint32_t)(ns - 1);
            m->slots[h] = (uint32_t)i + 1;
        }
    }
}

static void open_insert(l2_map_ty *m, size_t i, uint64_t h)
{
    size_t ns = (size_t)1 << m->shift;
    uint32_t p = (uint32_t)(h & (ns - 1));
    while (m->slots[p]) p = (p + 1) & (uint32_t)(ns - 1);
    m->slots[p] = (uint32_t)i + 1;
}

static void chain_insert(l2_map_ty *m, size_t i, uint64_t h)
{
    size_t ns = (size_t)1 << m->shift;
    uint32_t p = (uint32_t)(h & (ns - 1));
    m->next[i] = (int32_t)(m->slots[p] ? m->slots[p] - 1 : 0xFFFFFFFFu);
    m->slots[p] = (uint32_t)i + 1;
}

/* ---- sorted：缓冲增长有序数组 ---- */

static int sorted_less(l2_map_ty *m, int32_t a, int32_t b)
{
    if (m->ehash[a] != m->ehash[b]) return m->ehash[a] < m->ehash[b];
    return frac_key_cmp(ent_key(m, (size_t)a), ent_key(m, (size_t)b)) < 0;
}

static void sorted_merge(l2_map_ty *m)
{
    if (m->buf_len == 0) return;
    /* 排序 buf */
    for (size_t i = 1; i < m->buf_len; i++) {
        int32_t v = m->buf[i];
        size_t j = i;
        while (j > 0 && sorted_less(m, v, m->buf[j - 1])) { m->buf[j] = m->buf[j - 1]; j--; }
        m->buf[j] = v;
    }
    /* 归并 head + buf → new head */
    size_t nl = m->head_len + m->buf_len;
    int32_t *nh = (int32_t *)malloc(nl * sizeof(int32_t));
    size_t i = 0, j = 0, k = 0;
    while (i < m->head_len && j < m->buf_len) {
        if (sorted_less(m, m->head[i], m->buf[j])) nh[k++] = m->head[i++];
        else nh[k++] = m->buf[j++];
    }
    while (i < m->head_len) nh[k++] = m->head[i++];
    while (j < m->buf_len) nh[k++] = m->buf[j++];
    free(m->head);
    m->head = nh;
    m->head_len = nl;
    m->buf_len = 0;
}

static size_t sorted_find(const l2_map_ty *m, const bigfrac_ty *key, uint64_t h)
{
    l2_map_ty *mm = (l2_map_ty *)(void *)m; /* 只读查找：ent_key 需非 const 入参 */
    /* 二分 head */
    size_t lo = 0, hi = m->head_len;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int32_t e = m->head[mid];
        if (m->ehash[e] < h) lo = mid + 1;
        else if (m->ehash[e] > h) hi = mid;
        else {
            int c = frac_key_cmp(ent_key(mm, (size_t)e), key);
            if (c < 0) lo = mid + 1;
            else if (c > 0) hi = mid;
            else return (size_t)e;
        }
    }
    /* 线性 buf */
    for (size_t t = 0; t < m->buf_len; t++) {
        int32_t e = m->buf[t];
        if (m->ehash[e] == h && l2_frac_eq(ent_key(mm, (size_t)e), key)) return (size_t)e;
    }
    return MAP_NONE;
}

/* ---- 统一 find ---- */

size_t l2_map_find(const l2_map_ty *m, const bigfrac_ty *key)
{
    uint64_t h = l2_hash_frac(key);
    if (m->backend == L2_MAP_SORTED_E) return sorted_find(m, key, h);
    size_t ns = (size_t)1 << m->shift;
    uint32_t p = (uint32_t)(h & (ns - 1));
    if (m->backend == L2_MAP_OPEN_E) {
        while (m->slots[p]) {
            size_t i = (size_t)m->slots[p] - 1;
            if (m->ehash[i] == h && l2_frac_eq(ent_key((l2_map_ty *)m, i), key)) return i;
            p = (p + 1) & (uint32_t)(ns - 1);
        }
        return MAP_NONE;
    }
    /* chain */
    uint32_t cur = m->slots[p];
    while (cur) {
        size_t i = (size_t)cur - 1;
        if (m->ehash[i] == h && l2_frac_eq(ent_key((l2_map_ty *)m, i), key)) return i;
        cur = m->next[i] == -1 ? 0 : m->next[i] + 1;
    }
    return MAP_NONE;
}

/* ---- 统一 put（移动或深拷贝键，追加到 ent[]，返回插入序 idx） ---- */

static void *map_put_impl(l2_map_ty *m, bigfrac_ty *src, size_t *idx, bool *created,
        bool move)
{
    uint64_t h = l2_hash_frac(src);
    /* 查重 */
    size_t found = MAP_NONE;
    if (m->backend == L2_MAP_SORTED_E) {
        found = sorted_find(m, src, h);
    } else {
        size_t ns = (size_t)1 << m->shift;
        uint32_t p = (uint32_t)(h & (ns - 1));
        if (m->backend == L2_MAP_OPEN_E) {
            while (m->slots[p]) {
                size_t i = (size_t)m->slots[p] - 1;
                if (m->ehash[i] == h && l2_frac_eq(ent_key(m, i), src)) { found = i; break; }
                p = (p + 1) & (uint32_t)(ns - 1);
            }
        } else {
            uint32_t cur = m->slots[p];
            while (cur) {
                size_t i = (size_t)cur - 1;
                if (m->ehash[i] == h && l2_frac_eq(ent_key(m, i), src)) { found = i; break; }
                cur = m->next[i] == -1 ? 0 : m->next[i] + 1;
            }
        }
    }
    if (found != MAP_NONE) {
        if (idx) *idx = found;
        if (created) *created = false;
        return l2_map_payload(m, found);
    }
    /* 追加 */
    map_reserve_ent(m, m->count + 1);
    size_t i = m->count;
    bigfrac_ty *k = ent_key(m, i);
    if (move) {
        *k = *src;                        /* 接管肢内存（k 为未初始化裸内存，直接结构拷贝） */
        l2_frac_zero(src);
    } else {
        bigfrac_init(k);
        bigfrac_copy(k, src);
    }
    m->ehash[i] = h;
    m->count++;
    if (m->backend == L2_MAP_SORTED_E) {
        if (m->buf_len == m->buf_cap) {
            m->buf_cap *= 2;
            m->buf = (int32_t *)realloc(m->buf, m->buf_cap * sizeof(int32_t));
        }
        m->buf[m->buf_len++] = (int32_t)i;
        if (m->buf_len >= 64) sorted_merge(m);
    } else {
        /* 负载超阈值则倍增重建 */
        if (m->count * 2 > ((size_t)1 << m->shift)) {
            m->shift++;
            free(m->slots);
            m->slots = (uint32_t *)calloc((size_t)1 << m->shift, sizeof(uint32_t));
            index_rebuild(m);
        } else if (m->backend == L2_MAP_OPEN_E) {
            open_insert(m, i, h);
        } else {
            chain_insert(m, i, h);
        }
    }
    if (idx) *idx = i;
    if (created) *created = true;
    return l2_map_payload(m, i);
}

void *l2_map_put_move(l2_map_ty *m, bigfrac_ty *src, size_t *idx, bool *created)
{
    return map_put_impl(m, src, idx, created, true);
}

void *l2_map_put_copy(l2_map_ty *m, const bigfrac_ty *src, size_t *idx, bool *created)
{
    bigfrac_ty tmp = *src;                /* 复制结构，put_copy 再深拷贝肢 */
    return map_put_impl(m, &tmp, idx, created, false);
}
