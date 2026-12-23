#ifndef L2_SHA256_H
#define L2_SHA256_H

#include <stddef.h>
#include <stdint.h>

/* 缓存摘要与参数指纹用（与 Python hashlib.sha256 逐位一致）。 */

typedef struct {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t buf[64];
    size_t buflen;
} sha256_ctx_ty;

void sha256_init(sha256_ctx_ty *ctx);
void sha256_update(sha256_ctx_ty *ctx, const void *data, size_t len);
void sha256_final(sha256_ctx_ty *ctx, uint8_t out[32]);

#endif /* L2_SHA256_H */
