/* pool.c —— NodePool 的并行数组实现（复刻 lambda2.py NodePool）。
 * 叶子不存文本：唯一出现的叶子文本是 '2'*k（拼接字面量与单 2），
 * 故 twos[k] 即渲染所需 '2' 的个数，无需 texts 表。
 */
#include "l2.h"

#include <stdlib.h>
#include <string.h>

const int8_t L2_OP_PREC[6] = { 0, 1, 1, 2, 2, 3 };

/* 由括号规则派生「加括号所需的额外字符数」，与 render() 同源（§_pad_tables）。 */
static const int8_t k_pad_init_done = 0;
int8_t L2_PAD_L[6][5];
int8_t L2_PAD_R[6][5];

static void pad_tables_init(void)
{
    static int done = 0;
    if (done) return;
    done = 1;
    for (int c = 0; c < 6; c++) {
        for (int cp = 0; cp < 5; cp++) {
            L2_PAD_L[c][cp] = 0;
            L2_PAD_R[c][cp] = 0;
        }
    }
    for (int c = 1; c <= 5; c++) {
        int p = L2_OP_PREC[c];
        int is_pow = (c == L2_C_POW);
        for (int cp = 1; cp < L2_ATOM; cp++) { /* ATOM 叶子两边都不加括号 */
            if (cp < p || (is_pow && cp == p)) L2_PAD_L[c][cp] = 2;
            if (cp < p || (cp == p && !is_pow)) L2_PAD_R[c][cp] = 2;
        }
    }
    (void)k_pad_init_done;
}

void l2_pool_init(l2_pool_ty *p)
{
    pad_tables_init();
    p->n = 0;
    p->cap = 0;
    p->code = NULL;
    p->left = NULL;
    p->right = NULL;
    p->prec = NULL;
    p->length = NULL;
    p->twos = NULL;
}

static void pool_reserve(l2_pool_ty *p, size_t need)
{
    if (need <= p->cap) return;
    size_t nc = p->cap ? p->cap : 64;
    while (nc < need) nc *= 2;
    p->code = (int8_t *)realloc(p->code, nc * sizeof(int8_t));
    p->left = (int32_t *)realloc(p->left, nc * sizeof(int32_t));
    p->right = (int32_t *)realloc(p->right, nc * sizeof(int32_t));
    p->prec = (int8_t *)realloc(p->prec, nc * sizeof(int8_t));
    p->length = (int32_t *)realloc(p->length, nc * sizeof(int32_t));
    p->twos = (int32_t *)realloc(p->twos, nc * sizeof(int32_t));
    p->cap = nc;
}

void l2_pool_free(l2_pool_ty *p)
{
    free(p->code);
    free(p->left);
    free(p->right);
    free(p->prec);
    free(p->length);
    free(p->twos);
    l2_pool_init(p);
}

int32_t l2_pool_add_leaf(l2_pool_ty *p, int32_t twos)
{
    pool_reserve(p, p->n + 1);
    int32_t i = (int32_t)p->n++;
    p->code[i] = L2_LEAF;
    p->left[i] = -1;
    p->right[i] = -1;
    p->prec[i] = L2_ATOM;
    p->length[i] = twos;
    p->twos[i] = twos;
    return i;
}

int32_t l2_pool_add_node(l2_pool_ty *p, int32_t code, int32_t l, int32_t r)
{
    pool_reserve(p, p->n + 1);
    int32_t i = (int32_t)p->n++;
    p->code[i] = (int8_t)code;
    p->left[i] = l;
    p->right[i] = r;
    p->prec[i] = L2_OP_PREC[code];
    p->length[i] = p->length[l] + p->length[r] + 1
                 + L2_PAD_L[code][p->prec[l]] + L2_PAD_R[code][p->prec[r]];
    p->twos[i] = p->twos[l] + p->twos[r];
    return i;
}
