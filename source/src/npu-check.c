// SPDX-License-Identifier: MIT
// RK3576 RKNN sanity check. Each core must compute the whole reference matrix.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <rknn_matmul_api.h>

#define DIM 64
#define CALL(fn) do { int err = (fn); if (err != 0) {                     \
        fprintf(stderr, "NPU %d: %s returned %d\n", index, #fn, err);     \
        goto done; } } while (0)

static int check(int index)
{
    int failed = 1, rc;
    rknn_matmul_ctx ctx = 0;
    rknn_matmul_info info = { .M=DIM, .N=DIM, .K=DIM,
        .type=RKNN_INT8_MM_INT8_TO_INT32, .B_layout=0, .AC_layout=0 };
    rknn_matmul_io_attr io = {0};
    rknn_tensor_mem *a=NULL, *b=NULL, *c=NULL;
    int8_t x[DIM][DIM], y[DIM][DIM];
    rc = rknn_matmul_create(&ctx, &info, &io);
    if (rc) {
        fprintf(stderr, "NPU %d: rknn_matmul_create returned %d\n", index, rc);
        return 1;
    }
    CALL(rknn_matmul_set_core_mask(ctx, index ? RKNN_NPU_CORE_1 : RKNN_NPU_CORE_0));
    if (io.A.size < sizeof(x) || io.B.size < sizeof(y) || io.C.size < DIM*DIM*sizeof(int32_t)) {
        fprintf(stderr, "NPU %d: invalid buffer dimensions\n", index);
        goto done;
    }
    a = rknn_create_mem(ctx, io.A.size);
    b = rknn_create_mem(ctx, io.B.size);
    c = rknn_create_mem(ctx, io.C.size);
    if (!a || !b || !c || !a->virt_addr || !b->virt_addr || !c->virt_addr) {
        fprintf(stderr, "NPU %d: memory allocation failed\n", index);
        goto done;
    }
    for (int i = 0; i < DIM; i++)
        for (int j = 0; j < DIM; j++) {
            x[i][j] = (3*i + 7*j + index) % 17 - 8;
            y[i][j] = (11*i + 2*j + 1) % 19 - 9;
        }
    memset(a->virt_addr, 0, io.A.size);
    memset(b->virt_addr, 0, io.B.size);
    memset(c->virt_addr, 0x7f, io.C.size);
    memcpy(a->virt_addr, x, sizeof(x));
    memcpy(b->virt_addr, y, sizeof(y));
    /* Normal-layout weights must be complete when B is bound. */
    CALL(rknn_matmul_set_io_mem(ctx, a, &io.A));
    CALL(rknn_matmul_set_io_mem(ctx, b, &io.B));
    CALL(rknn_matmul_set_io_mem(ctx, c, &io.C));
    CALL(rknn_mem_sync(ctx, a, RKNN_MEMORY_SYNC_TO_DEVICE));
    CALL(rknn_mem_sync(ctx, b, RKNN_MEMORY_SYNC_TO_DEVICE));
    CALL(rknn_mem_sync(ctx, c, RKNN_MEMORY_SYNC_TO_DEVICE));
    CALL(rknn_matmul_run(ctx));
    CALL(rknn_mem_sync(ctx, c, RKNN_MEMORY_SYNC_FROM_DEVICE));
    const int32_t *result = c->virt_addr;
    for (int i = 0; i < DIM; i++)
        for (int j = 0; j < DIM; j++) {
            int32_t ref = 0;
            for (int k = 0; k < DIM; k++) ref += x[i][k] * y[k][j];
            if (result[i*DIM+j] != ref) {
                fprintf(stderr, "NPU %d: [%d,%d] got %d, expected %d\n",
                        index, i, j, result[i*DIM+j], ref);
                goto done;
            }
        }
    printf("NPU %d: INT8 64x64, all 4096 outputs match CPU\n", index);
    failed = 0;
done:
    if (c) rknn_destroy_mem(ctx, c);
    if (b) rknn_destroy_mem(ctx, b);
    if (a) rknn_destroy_mem(ctx, a);
    rknn_matmul_destroy(ctx);
    return failed;
}

int main(void)
{
    int a = check(0);
    int b = check(1);
    return a || b;
}
