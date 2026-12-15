/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "native_capsules.h"
#include "fenestra_capsule.h"
#include "fenestra_pack_registry.h"
#include "fenestra_wlm_native.h"
#include "fenestra_z8_file_read.h"
#include "capsule_rendezvous.h"

#define CODE_BEGIN UINT64_C(0x40200000)
#define CODE_END UINT64_C(0x41600000)
#define BLOCK_SIZE UINT64_C(0x200000)
#define BLOCK_COUNT 10u
#define ALIAS_DELTA UINT64_C(0x9cf600000)
#define DESC_LEAF_ROX UINT64_C(0x7c3)

/* Stubs for external targets referenced by other functions in native_capsules.c. */
uint32_t fx_z8_file_read(int32_t fd, void *data, uint32_t bytes, uint32_t *done) {
    (void)fd;
    (void)data;
    (void)bytes;
    if (done) *done = 0u;
    abort();
}
FxResult fx_z8_capsule_rendezvous_run(FxZ8CapsuleRendezvous *r, FxResult (*work)(void *), void *arg) {
    (void)r;
    (void)work;
    (void)arg;
    abort();
}
FxResult fx_z8_capsule_exclusion_enter(FxZ8CapsuleRendezvous *r, uint64_t *lease) {
    (void)r;
    (void)lease;
    abort();
}
FxResult fx_z8_capsule_exclusion_leave(FxZ8CapsuleRendezvous *r, uint64_t lease, uint32_t outcome) {
    (void)r;
    (void)lease;
    (void)outcome;
    abort();
}
FxResult fx_capsule_init(FxCapsuleControl *c, const uint8_t target[32], uint64_t dep, FxCapsuleIO io) {
    (void)c;
    (void)target;
    (void)dep;
    (void)io;
    abort();
}
FxResult fx_capsule_prepare(FxCapsuleControl *c, const uint8_t *pkg, uint32_t bytes, const uint8_t expected[32]) {
    (void)c;
    (void)pkg;
    (void)bytes;
    (void)expected;
    abort();
}
FxResult fx_capsule_prepare_unreachable(FxCapsuleControl *c, const uint8_t *pkg, uint32_t bytes, const uint8_t expected[32]) {
    (void)c;
    (void)pkg;
    (void)bytes;
    (void)expected;
    abort();
}
FxResult fx_capsule_commit(FxCapsuleControl *c) {
    (void)c;
    abort();
}
FxResult fx_capsule_disarm(FxCapsuleControl *c) {
    (void)c;
    abort();
}
FxResult fx_capsule_rearm(FxCapsuleControl *c) {
    (void)c;
    abort();
}
FxResult fx_capsule_record(const FxCapsuleControl *c, uint32_t index, FxCapsuleRecord *out) {
    (void)c;
    (void)index;
    (void)out;
    abort();
}
void fx_pack_registry_init(FxPackRegistry *r, const FxPlatform *base, FxPackRegistryIO io) {
    (void)r;
    (void)base;
    (void)io;
    abort();
}
FxResult fx_pack_registry_stage(FxPackRegistry *r, FxNativePackEntry entry) {
    (void)r;
    (void)entry;
    abort();
}
FxResult fx_pack_registry_stage_many(FxPackRegistry *r, const FxNativePackEntry *entries, uint32_t count) {
    (void)r;
    (void)entries;
    (void)count;
    abort();
}
FxResult fx_pack_registry_abort(FxPackRegistry *r) {
    (void)r;
    abort();
}
void fx_pack_registry_publish(FxPackRegistry *r) {
    (void)r;
    abort();
}
FxResult fx_wlm_native_compose(const FxWlmNativeView *views, uint32_t count, const uint8_t target[32],
                               uint64_t requires_id, FxWlmNativeMemory mem, FxWlmNativePlan *out) {
    (void)views;
    (void)count;
    (void)target;
    (void)requires_id;
    (void)mem;
    (void)out;
    abort();
}

typedef struct {
    uintptr_t root_addr[2];
    uint64_t pa_low[2][BLOCK_COUNT];
    uint64_t pa_high[2][BLOCK_COUNT];
    uint64_t desc_low[2][BLOCK_COUNT];
    uint64_t desc_high[2][BLOCK_COUNT];
    uint64_t fail_va;
    int fail_translate;
    int fail_attributes;
    int fail_walk;
    int fail_walk_null;
} MockMmu;

static MockMmu g_mmu;

static int locate_va(const FxNativeMmuContext *ctx, uint64_t va, uint32_t *root_idx, uint32_t *block_idx, int *is_high) {
    assert(ctx != NULL);
    assert(ctx->private_roots == 0u);
    if (ctx->root == g_mmu.root_addr[0]) *root_idx = 0u;
    else if (ctx->root == g_mmu.root_addr[1]) *root_idx = 1u;
    else return 0;

    if (va >= CODE_BEGIN && va < CODE_END && ((va - CODE_BEGIN) % BLOCK_SIZE) == 0u) {
        *block_idx = (uint32_t)((va - CODE_BEGIN) / BLOCK_SIZE);
        *is_high = 0;
        return 1;
    }
    if (va >= CODE_BEGIN + ALIAS_DELTA && va < CODE_END + ALIAS_DELTA &&
        ((va - (CODE_BEGIN + ALIAS_DELTA)) % BLOCK_SIZE) == 0u) {
        *block_idx = (uint32_t)((va - (CODE_BEGIN + ALIAS_DELTA)) / BLOCK_SIZE);
        *is_high = 1;
        return 1;
    }
    return 0;
}

static int32_t mock_translate(void *ctx, uint64_t va, uint64_t *pa, int32_t asid) {
    assert(asid == -1);
    if (g_mmu.fail_translate && va == g_mmu.fail_va) return -26;
    uint32_t r = 0u, b = 0u;
    int high = 0;
    if (!locate_va((const FxNativeMmuContext *)ctx, va, &r, &b, &high)) return -26;
    *pa = high ? g_mmu.pa_high[r][b] : g_mmu.pa_low[r][b];
    return 0;
}

static int32_t mock_attributes(void *ctx, uint64_t va, uint32_t *attr, int32_t asid) {
    assert(asid == -1);
    if (g_mmu.fail_attributes && va == g_mmu.fail_va) return -1;
    uint32_t r = 0u, b = 0u;
    int high = 0;
    if (!locate_va((const FxNativeMmuContext *)ctx, va, &r, &b, &high)) return -1;
    *attr = 3u;
    return 0;
}

static uint32_t mock_walk(void *ctx, uint64_t va, uint64_t **entry, void *p1, void *p2, void *p3, int32_t asid) {
    (void)p1;
    (void)p2;
    (void)p3;
    assert(asid == -1);
    if (g_mmu.fail_walk && va == g_mmu.fail_va) return 0u;
    if (g_mmu.fail_walk_null && va == g_mmu.fail_va) {
        *entry = NULL;
        return 1u;
    }
    uint32_t r = 0u, b = 0u;
    int high = 0;
    if (!locate_va((const FxNativeMmuContext *)ctx, va, &r, &b, &high)) return 0u;
    *entry = high ? &g_mmu.desc_high[r][b] : &g_mmu.desc_low[r][b];
    return 1u;
}

static void reset_converged(FxNativeMmuContext *ctx) {
    memset(&g_mmu, 0, sizeof(g_mmu));
    memset(ctx, 0, sizeof(*ctx));
    g_mmu.root_addr[0] = (uintptr_t)0x801000000ull;
    g_mmu.root_addr[1] = (uintptr_t)0x802000000ull;
    ctx->root = g_mmu.root_addr[0];
    ctx->pages = 64u;
    for (uint32_t r = 0u; r < 2u; ++r) {
        for (uint32_t b = 0u; b < BLOCK_COUNT; ++b) {
            uint64_t dram_pa = UINT64_C(0x800200000) + (uint64_t)b * BLOCK_SIZE;
            g_mmu.pa_low[r][b] = dram_pa;
            g_mmu.pa_high[r][b] = dram_pa;
            g_mmu.desc_low[r][b] = (dram_pa & UINT64_C(0xffffff000)) | DESC_LEAF_ROX;
            g_mmu.desc_high[r][b] = (dram_pa & UINT64_C(0xffffff000)) | DESC_LEAF_ROX;
        }
    }
}

static FxResult poll_streak(const FxPlatform *base, FxZ8CodeReadyDiag *diag) {
    ++diag->polls;
    if (fx_z8_capsule_code_ready(base, diag)) {
        ++diag->streak;
        return diag->streak >= 2u ? FX_OK : FX_IO;
    }
    diag->streak = 0u;
    return FX_IO;
}

int main(void) {
    FxNativeMmuContext mmu_ctx;
    FxNamedBinding bindings[4] = {
        { "rtos.mmu.context", FX_BIND_TABLE, 0u, 1u, 0u, 0u, (uint32_t)sizeof(FxNativeMmuContext), (uint64_t)(uintptr_t)&mmu_ctx, {0} },
        { "rtos.mmu.context.translate", FX_BIND_FUNCTION, FX_CALL_U64_8, 1u, 0u, 0u, 0u, (uint64_t)(uintptr_t)mock_translate, {0} },
        { "rtos.mmu.context.attributes", FX_BIND_FUNCTION, FX_CALL_U64_8, 1u, 0u, 0u, 0u, (uint64_t)(uintptr_t)mock_attributes, {0} },
        { "rtos.mmu.context.walk", FX_BIND_FUNCTION, FX_CALL_U64_8, 1u, 0u, 0u, 0u, (uint64_t)(uintptr_t)mock_walk, {0} },
    };
    FxPlatform platform = { .abi = FX_PLATFORM_ABI, .count = 4u, .bindings = bindings };
    FxZ8CodeReadyDiag diag;

    /* Missing bindings / invalid base return 0. */
    memset(&diag, 0, sizeof(diag));
    assert(fx_z8_capsule_code_ready(NULL, &diag) == 0);
    FxPlatform incomplete = { .abi = FX_PLATFORM_ABI, .count = 3u, .bindings = bindings };
    assert(fx_z8_capsule_code_ready(&incomplete, &diag) == 0);

    /* Invalid (zero or unaligned) root returns 0 with diag. */
    reset_converged(&mmu_ctx);
    mmu_ctx.root = 0u;
    assert(fx_z8_capsule_code_ready(&platform, &diag) == 0);
    assert(diag.last_root == 0u && diag.last_pa_low == 0u);
    mmu_ctx.root = g_mmu.root_addr[0] + 0x100u;
    assert(fx_z8_capsule_code_ready(&platform, &diag) == 0);
    assert(diag.last_root == 0u && diag.last_pa_low == (uint64_t)mmu_ctx.root);

    /* 1. Mismatch on one 2MB block (Flash 1:1 PA != DRAM high-alias PA), then converge. */
    reset_converged(&mmu_ctx);
    memset(&diag, 0, sizeof(diag));
    g_mmu.pa_low[0][5] = CODE_BEGIN + 5u * BLOCK_SIZE;
    g_mmu.desc_low[0][5] = (g_mmu.pa_low[0][5] & UINT64_C(0xffffff000)) | DESC_LEAF_ROX;
    assert(fx_z8_capsule_code_ready(&platform, &diag) == 0);
    assert(diag.last_root == 0u);
    assert(diag.last_va == CODE_BEGIN + 5u * BLOCK_SIZE);
    assert(diag.last_pa_low == CODE_BEGIN + 5u * BLOCK_SIZE);
    assert(diag.last_pa_high == UINT64_C(0x800200000) + 5u * BLOCK_SIZE);
    /* Converge block 5 -> ready (also works with NULL diag). */
    g_mmu.pa_low[0][5] = g_mmu.pa_high[0][5];
    g_mmu.desc_low[0][5] = g_mmu.desc_high[0][5];
    assert(fx_z8_capsule_code_ready(&platform, &diag) == 1);
    assert(fx_z8_capsule_code_ready(&platform, NULL) == 1);

    /* 2. Multi-root (private_roots = 1): root 0 converged while root 1 lags behind, then converges. */
    reset_converged(&mmu_ctx);
    memset(&diag, 0, sizeof(diag));
    mmu_ctx.private_roots = 1u;
    mmu_ctx.roots[0] = g_mmu.root_addr[1];
    mmu_ctx.roots[1] = g_mmu.root_addr[0];
    mmu_ctx.roots[2] = g_mmu.root_addr[1];
    g_mmu.pa_low[1][3] = CODE_BEGIN + 3u * BLOCK_SIZE;
    g_mmu.pa_high[1][3] = CODE_BEGIN + 3u * BLOCK_SIZE;
    g_mmu.desc_low[1][3] = (g_mmu.pa_low[1][3] & UINT64_C(0xffffff000)) | DESC_LEAF_ROX;
    g_mmu.desc_high[1][3] = g_mmu.desc_low[1][3];
    assert(fx_z8_capsule_code_ready(&platform, &diag) == 0);
    assert(diag.last_root == 1u);
    assert(diag.last_va == CODE_BEGIN + 3u * BLOCK_SIZE);
    assert(diag.last_pa_low == CODE_BEGIN + 3u * BLOCK_SIZE);
    assert(diag.last_pa_high == CODE_BEGIN + 3u * BLOCK_SIZE);
    /* Root 1 converges -> ready. */
    g_mmu.pa_low[1][3] = g_mmu.pa_low[0][3];
    g_mmu.pa_high[1][3] = g_mmu.pa_high[0][3];
    g_mmu.desc_low[1][3] = g_mmu.desc_low[0][3];
    g_mmu.desc_high[1][3] = g_mmu.desc_high[0][3];
    assert(fx_z8_capsule_code_ready(&platform, &diag) == 1);

    /* 3. Failed translate / attributes / walk queries -> not ready (0). */
    reset_converged(&mmu_ctx);
    g_mmu.fail_va = CODE_BEGIN + 2u * BLOCK_SIZE;
    g_mmu.fail_translate = 1;
    assert(fx_z8_capsule_code_ready(&platform, &diag) == 0);
    assert(diag.last_va == g_mmu.fail_va);

    reset_converged(&mmu_ctx);
    g_mmu.fail_va = CODE_BEGIN + 4u * BLOCK_SIZE + ALIAS_DELTA;
    g_mmu.fail_attributes = 1;
    assert(fx_z8_capsule_code_ready(&platform, &diag) == 0);
    assert(diag.last_va == CODE_BEGIN + 4u * BLOCK_SIZE);

    reset_converged(&mmu_ctx);
    g_mmu.fail_va = CODE_BEGIN + 7u * BLOCK_SIZE;
    g_mmu.fail_walk = 1;
    assert(fx_z8_capsule_code_ready(&platform, &diag) == 0);
    assert(diag.last_va == g_mmu.fail_va);

    reset_converged(&mmu_ctx);
    g_mmu.fail_va = CODE_BEGIN + 8u * BLOCK_SIZE;
    g_mmu.fail_walk_null = 1;
    assert(fx_z8_capsule_code_ready(&platform, &diag) == 0);
    assert(diag.last_va == g_mmu.fail_va);

    /* 4. Regression after first ready poll: streak resets to 0 and requires 2 consecutive ready polls. */
    reset_converged(&mmu_ctx);
    memset(&diag, 0, sizeof(diag));
    assert(poll_streak(&platform, &diag) == FX_IO);
    assert(diag.polls == 1u && diag.streak == 1u);

    /* Regress block 9 back to Flash PA on poll 2. */
    g_mmu.pa_low[0][9] = CODE_BEGIN + 9u * BLOCK_SIZE;
    g_mmu.desc_low[0][9] = (g_mmu.pa_low[0][9] & UINT64_C(0xffffff000)) | DESC_LEAF_ROX;
    assert(poll_streak(&platform, &diag) == FX_IO);
    assert(diag.polls == 2u && diag.streak == 0u);
    assert(diag.last_va == CODE_BEGIN + 9u * BLOCK_SIZE);

    /* Recover block 9 -> poll 3 gives streak=1 (still FX_IO), poll 4 gives streak=2 (FX_OK). */
    g_mmu.pa_low[0][9] = g_mmu.pa_high[0][9];
    g_mmu.desc_low[0][9] = g_mmu.desc_high[0][9];
    assert(poll_streak(&platform, &diag) == FX_IO);
    assert(diag.polls == 3u && diag.streak == 1u);
    assert(poll_streak(&platform, &diag) == FX_OK);
    assert(diag.polls == 4u && diag.streak == 2u);

    puts("PASS: MMU code-bank readiness predicate, multi-root check, query failures and streak reset");
    return 0;
}