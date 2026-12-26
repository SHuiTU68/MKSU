/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __KSU_INLINE_HOOK_H
#define __KSU_INLINE_HOOK_H

#include <linux/types.h>

#define KSU_INLINE_TRAMP_SIZE 64

#define KSU_INLINE_TRAMP_DEFINE(name)                                                                                  \
    static const u8 name[KSU_INLINE_TRAMP_SIZE] __attribute__((section(".text"), aligned(64), used)) = { 0 }

#if defined(__aarch64__)
#define KSU_INLINE_MAX_INSNS 5
struct ksu_inline_hook {
    unsigned long target;
    u32 saved[KSU_INLINE_MAX_INSNS];
    u32 n_insns;
    bool active;
};
#elif defined(__x86_64__)
#define KSU_INLINE_MAX_BYTES 32
struct ksu_inline_hook {
    unsigned long target;
    u8 saved[KSU_INLINE_MAX_BYTES];
    u32 saved_len;
    u32 patch_off;
    bool active;
};
#else
struct ksu_inline_hook {
    unsigned long target;
    bool active;
};
#endif

int ksu_inline_hook_install(struct ksu_inline_hook *h, unsigned long target, void *replace, const void *tramp_slot,
                            const char *tag);
void ksu_inline_hook_remove(struct ksu_inline_hook *h, const char *tag);

#endif /* __KSU_INLINE_HOOK_H */
