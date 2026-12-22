#ifndef L2_H
#define L2_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nex/bigint/bin/nex_bigint_bin.h"
#include "nex/bigfrac/nex_bigfrac.h"

/* ------------------------------------------------------------------ */
/* 与 lambda2.py v1.2.0 完全同源的常量 —— 编码值参与全序比较，          */
/* 顺序必须与 OPS = ('', '+', '-', '*', '/', '^') 逐位一致             */
/* ------------------------------------------------------------------ */

enum {
    L2_LEAF = 0,   /* 叶子类型码，兼作备选槽的空哨兵（真实候选 code ≥ 1） */
    L2_C_ADD = 1,
    L2_C_SUB = 2,
    L2_C_MUL = 3,
    L2_C_DIV = 4,
    L2_C_POW = 5
};

#define L2_ATOM 4                  /* 叶子的等效优先级（永不加括号） */
extern const int8_t L2_OP_PREC[6]; /* 与 code 对齐：{0,1,1,2,2,3} */
extern int8_t L2_PAD_L[6][5];
extern int8_t L2_PAD_R[6][5];

#define L2_REC_SLOTS 12 /* 每条记录 12 个 int32 槽 */
#define L2_ALT2 4       /* 阈值 ≥2 备选槽起始下标 */
#define L2_ALT3 8       /* 阈值 ≥3 备选槽起始下标 */

#define L2_CHUNKS_PER_SPLIT 16 /* 与线程数无关：任务顺序 → 合并顺序 → 节点 id 固定 */
#define L2_VERSION "1.2.0"     /* 与 Python 基线同参数 → 同指纹 */
#define L2_CVERSION "0.1.0"
#define L2_CACHE_FORMAT "2"

/* ------------------------------------------------------------------ */
/* 值（bigfrac 键）辅助：哈希 / 移动 / 拷贝 / 格式化 / 解析             */
/* ------------------------------------------------------------------ */

uint64_t l2_hash_frac(const bigfrac_ty *v);
/* 把 v 置为「零初始化」状态（不释放任何内存，供接管后清零源对象）。 */
static inline void l2_frac_zero(bigfrac_ty *v)
{
    v->num.sign = BIGINT_SIGN_ZERO_E;
    v->num.limbs = NULL;
    v->num.len = 0;
    v->num.cap = 0;
    v->den.sign = BIGINT_SIGN_ZERO_E;
    v->den.limbs = NULL;
    v->den.len = 0;
    v->den.cap = 0;
}
void l2_move_frac(bigfrac_ty *dst, bigfrac_ty *src); /* dst 旧内容不回收 */
void l2_copy_frac(bigfrac_ty *dst, const bigfrac_ty *src);
int l2_frac_eq(const bigfrac_ty *a, const bigfrac_ty *b);
void l2_set_i64(bigfrac_ty *v, int64_t num, int64_t den);
bool l2_frac_is_int(const bigfrac_ty *v);
bool l2_frac_is_zero(const bigfrac_ty *v);
/* Fraction 风格字符串：整数 "11"，分数 "-5/4"；返回写入长度 */
size_t l2_frac_str(const bigfrac_ty *v, char *buf, size_t cap);
/* 动态分配版（exact 模式下值可达 4096 位）；调用方 free。 */
char *l2_frac_str_dyn(const bigfrac_ty *v);
/* Fraction(str) 语义：p / p\/q / 小数 / 科学计数；成功返回 true */
bool l2_frac_parse(bigfrac_ty *v, const char *s);
/* |v| > lim（lim > 0） */
bool l2_frac_abs_gt(const bigfrac_ty *v, const bigint_bin_ty *lim);
/* a 的分子/分母位长是否都 ≤ bits（abs(v) 的位长判定，同 Python 护栏） */
bool l2_frac_bits_le(const bigfrac_ty *v, size_t bits);

/* ------------------------------------------------------------------ */
/* 节点池：并行数组，无去重（复刻 NodePool）                            */
/* ------------------------------------------------------------------ */

typedef struct {
    int8_t *code;
    int32_t *left;
    int32_t *right;
    int8_t *prec;
    int32_t *length;
    int32_t *twos;
    size_t n, cap;
} l2_pool_ty;

void l2_pool_init(l2_pool_ty *p);
void l2_pool_free(l2_pool_ty *p);
int32_t l2_pool_add_leaf(l2_pool_ty *p, int32_t twos);
int32_t l2_pool_add_node(l2_pool_ty *p, int32_t code, int32_t l, int32_t r);

/* 渲染表达式树（括号规则唯一真源）；buf 容量 ≥ length[node]+1 */
size_t l2_render(const l2_pool_ty *p, int32_t node, char *buf);
/* 求值表达式树 → 精确有理数（调用方 bigfrac_free） */
void l2_eval(const l2_pool_ty *p, int32_t node, bigfrac_ty *out);

/* ------------------------------------------------------------------ */
/* 层存储：插入序保持的哈希表，三种可换后端（Q3 三选一）                 */
/* ------------------------------------------------------------------ */

typedef enum { L2_MAP_OPEN_E = 0, L2_MAP_CHAIN_E, L2_MAP_SORTED_E } l2_map_backend_e;

typedef struct {
    uint8_t *ent;        /* 条目数组：[key(bigfrac_ty) | payload] 连续存放 */
    size_t count;
    size_t ecap;
    size_t entry_sz;
    size_t payload_sz;
    uint64_t *ehash;     /* 每条目的键哈希（rehash / sorted 复用） */
    /* 索引结构（按后端启用其一；find 一律返回 ent[] 插入序下标） */
    uint32_t *slots;     /* open: 线性探测槽 / chain: 桶头（0=空，i+1=条目号） */
    uint32_t shift;      /* open/chain 槽位数 = 1 << shift */
    int32_t *next;       /* chain: 同桶下一条（-1 终止） */
    int32_t *head;       /* sorted: 按 (hash,cmp) 升序的条目号，二分查找 */
    size_t head_len;
    int32_t *buf;        /* sorted: 未并入 head 的缓冲（≤64，线性扫） */
    size_t buf_len, buf_cap;
    l2_map_backend_e backend;
} l2_map_ty;

void l2_map_init(l2_map_ty *m, l2_map_backend_e be, size_t payload_sz, size_t hint);
void l2_map_free(l2_map_ty *m);
const bigfrac_ty *l2_map_key(const l2_map_ty *m, size_t i);
void *l2_map_payload(l2_map_ty *m, size_t i);
size_t l2_map_find(const l2_map_ty *m, const bigfrac_ty *key); /* 无则 SIZE_MAX */
/* 移动插入：新建时接管 src 肢内存（src 置零）；已存在则 src 不动。 */
void *l2_map_put_move(l2_map_ty *m, bigfrac_ty *src, size_t *idx, bool *created);
/* 深拷贝插入，语义同上但总是拷贝 */
void *l2_map_put_copy(l2_map_ty *m, const bigfrac_ty *src, size_t *idx, bool *created);

/* ------------------------------------------------------------------ */
/* 打包层视图（热循环入口）：复刻 _packed 八元组                          */
/* ------------------------------------------------------------------ */

typedef struct {
    const bigfrac_ty *v; /* 借用层键 */
    int32_t nid;         /* 最短式节点 */
    int32_t prec;        /* L2_OP_PREC[code] 或 ATOM */
    int32_t length;      /* 渲染长度 */
    int32_t n2, l2;      /* ≥2 备选（无则 -1，长度补 0） */
    int32_t n3, l3;      /* ≥3 备选 */
} l2_packed_ty;

/* ------------------------------------------------------------------ */
/* 求解器                                                              */
/* ------------------------------------------------------------------ */

typedef struct {
    int64_t limit, exp; /* 0 = 字面 0；INT64_MIN 表示 None（不限） */
    int64_t bits;
    bool exact, keep_all;
} l2_params_ty;

typedef struct {
    int32_t max_n;
    int32_t jobs;
    l2_map_backend_e backend;
    bool exact, keep_all, quiet, use_cache;
    const char *cache_dir;
    /* 护栏（复刻 __init__ 的分支） */
    int64_t val_limit;  /* INT64_MIN = None */
    int64_t exp_max;    /* INT64_MIN = None */
    int64_t max_bits;
    int64_t value_bits; /* INT64_MIN = None */
    int64_t pow_bits;
    bigint_bin_ty lim_bi; /* val_limit 的大整数形式（仅 !has 时无效） */
    bigint_bin_ty exp_bi, nexp_bi;
    bool has_lim, has_exp;

    int64_t skips[4]; /* limit, exp, pow, bits */
    l2_pool_ty pool;
    l2_map_ty **layers;   /* 1..depth */
    l2_packed_ty **packed; /* 惰性构建 */
    size_t *packed_len;
    bool *packed_built;
    l2_map_ty seen;
    int32_t depth;
    double build_seconds;
    bool cache_loaded;
    char cache_path[4320];
    size_t cache_bytes;
} l2_solver_ty;

void l2_solver_init(l2_solver_ty *s, const l2_params_ty *prm, int32_t max_n,
        int32_t jobs, l2_map_backend_e backend, bool use_cache,
        bool quiet, const char *cache_dir);
void l2_solver_free(l2_solver_ty *s);
/* 推进深度到 min(n, max_n)；返回是否新建了层 */
bool l2_ensure(l2_solver_ty *s, int32_t n);
/* 求解 x：返回层号（≤depth），*node 输出节点；未找到返回 0 */
int32_t l2_solve(l2_solver_ty *s, const bigfrac_ty *x, int32_t *node);
/* 自检：失败打印并返回 -1；成功返回复核值数 */
long long l2_self_verify(l2_solver_ty *s);

void l2_params_json(const l2_solver_ty *s, char *buf, size_t cap);
void l2_cache_path(const l2_solver_ty *s, const char *base, char *out, size_t cap);
bool l2_cache_load(l2_solver_ty *s, const char *path);
void l2_cache_save(l2_solver_ty *s);
int l2_clear_cache(const char *base);

#endif /* L2_H */
