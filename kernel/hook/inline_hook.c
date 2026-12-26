// SPDX-License-Identifier: GPL-2.0-only
/*
 * Small non-kprobe inline hook helper.
 *
 * ARM64: BTI/PAC/kCFI-safe trampoline slots in .text, patched through
 * aarch64_insn_patch_text().
 *
 * x86_64: 5-byte relative jump at the function entry (after ENDBR64 if
 * present), first instructions copied to a .text trampoline ending in a
 * relative jump back.  Instructions that cannot be copied verbatim
 * (RIP-relative or relative branches) make the install fail cleanly.
 */
#include <linux/kernel.h>
#include <linux/cpu.h>
#include <linux/limits.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/version.h>

#include "infra/symbol_resolver.h"
#include "hook/inline_hook.h"
#include "hook/patch_memory.h"

#if defined(__aarch64__)

#define IH_INSN_PACIASP 0xd503233fu
#define IH_INSN_PACIBSP 0xd503237fu
#define IH_INSN_BTI_C 0xd503245fu
#define IH_INSN_BTI_J 0xd503249fu
#define IH_INSN_BTI_JC 0xd50324dfu
#define IH_INSN_LDR_X17_8 0x58000051u /* ldr x17, #8 */
#define IH_INSN_BR_X17 0xd61f0220u /* br x17 */
#define IH_INSN_RET_X17 0xd65f0220u /* ret x17 (BTYPE=00, BTI-safe mid-fn jump) */

typedef int (*ih_patch_words_fn)(void *addrs[], u32 insns[], int cnt);
static ih_patch_words_fn g_ih_patch_words;
static bool g_ih_patch_words_tried;

static int ih_resolve_patch_words(void)
{
    static const char *const names[] = { "aarch64_insn_patch_text" };
    unsigned long addrs[1] = { 0 };

    if (!READ_ONCE(g_ih_patch_words_tried)) {
        if (ksu_lookup_kernel_symbols(names, addrs, 1) > 0 && addrs[0])
            WRITE_ONCE(g_ih_patch_words, (ih_patch_words_fn)addrs[0]);
        WRITE_ONCE(g_ih_patch_words_tried, true);
    }
    return g_ih_patch_words ? 0 : -ENOSYS;
}

static bool ih_insn_is_bti_or_pac(u32 insn)
{
    return insn == IH_INSN_PACIASP || insn == IH_INSN_PACIBSP || insn == IH_INSN_BTI_C || insn == IH_INSN_BTI_J ||
           insn == IH_INSN_BTI_JC;
}

static bool ih_insn_pc_relative(u32 insn)
{
    u32 op;

    if ((insn & 0x1f000000u) == 0x10000000u)
        return true;
    if ((insn & 0x7c000000u) == 0x14000000u)
        return true;
    if ((insn & 0xff000010u) == 0x54000000u)
        return true;
    if ((insn & 0x7e000000u) == 0x34000000u)
        return true;
    if ((insn & 0x7e000000u) == 0x36000000u)
        return true;
    op = insn & 0x3b000000u;
    if (op == 0x18000000u)
        return true;
    return false;
}

static bool ih_verify_words(unsigned long addr, const u32 *expected, u32 n)
{
    u32 i, v;

    for (i = 0; i < n; i++) {
        if (copy_from_kernel_nofault(&v, (const void *)(addr + i * 4u), sizeof(v)) || v != expected[i])
            return false;
    }
    return true;
}

static int __nocfi ih_patch_words(void **addrs, u32 *insns, int cnt)
{
    int rc;

    if (ih_resolve_patch_words())
        return -ENOSYS;
    cpus_read_lock();
    rc = g_ih_patch_words(addrs, insns, cnt);
    cpus_read_unlock();
    return rc;
}

int ksu_inline_hook_install(struct ksu_inline_hook *h, unsigned long target, void *replace, const void *tramp_slot,
                            const char *tag)
{
    u32 first = 0, n, i, tn;
    u32 orig[KSU_INLINE_MAX_INSNS];
    u32 entry[KSU_INLINE_MAX_INSNS];
    u32 tramp[KSU_INLINE_MAX_INSNS + 5];
    void *addrs[KSU_INLINE_MAX_INSNS + 5];
    unsigned long back, rep;
    bool pad_bti;
    int rc;

    if (!h || !target || !replace || !tramp_slot)
        return -EINVAL;
    if (h->active)
        return 0;
    if (ih_resolve_patch_words())
        return -ENOSYS;

    if (copy_from_kernel_nofault(&first, (const void *)target, sizeof(first)))
        return -EFAULT;

    pad_bti = ih_insn_is_bti_or_pac(first);
    n = pad_bti ? 5u : 4u;

    for (i = 0; i < n; i++) {
        if (copy_from_kernel_nofault(&orig[i], (const void *)(target + i * 4u), sizeof(orig[i])))
            return -EFAULT;
        if (ih_insn_pc_relative(orig[i])) {
            pr_debug("inline_hook: %s prologue+%u insn=%08x is PC-relative\n", tag, i, orig[i]);
            return -EOPNOTSUPP;
        }
    }

    tn = 0;
    tramp[tn++] = IH_INSN_BTI_JC;
    for (i = 0; i < n; i++)
        tramp[tn++] = orig[i];
    back = target + (unsigned long)n * 4u;
    tramp[tn++] = IH_INSN_LDR_X17_8;
    tramp[tn++] = IH_INSN_RET_X17;
    tramp[tn++] = (u32)(back & 0xffffffffu);
    tramp[tn++] = (u32)(back >> 32);

    for (i = 0; i < tn; i++)
        addrs[i] = (void *)((unsigned long)tramp_slot + i * 4u);
    rc = ih_patch_words(addrs, tramp, (int)tn);
    if (rc || !ih_verify_words((unsigned long)tramp_slot, tramp, tn)) {
        pr_debug("inline_hook: %s tramp patch failed rc=%d\n", tag, rc);
        return rc ? rc : -EIO;
    }

    rep = (unsigned long)replace;
    i = 0;
    if (pad_bti)
        entry[i++] = IH_INSN_BTI_JC;
    entry[i++] = IH_INSN_LDR_X17_8;
    entry[i++] = IH_INSN_BR_X17;
    entry[i++] = (u32)(rep & 0xffffffffu);
    entry[i++] = (u32)(rep >> 32);

    for (i = 0; i < n; i++)
        addrs[i] = (void *)(target + i * 4u);
    rc = ih_patch_words(addrs, entry, (int)n);
    if (rc || !ih_verify_words(target, entry, n)) {
        (void)ih_patch_words(addrs, orig, (int)n);
        pr_debug("inline_hook: %s entry patch failed rc=%d\n", tag, rc);
        return rc ? rc : -EIO;
    }

    h->target = target;
    h->n_insns = n;
    memcpy(h->saved, orig, n * sizeof(u32));
    h->active = true;
    pr_debug("inline_hook: installed on %s (%u insns, bti=%d)\n", tag, n, pad_bti);
    return 0;
}

void ksu_inline_hook_remove(struct ksu_inline_hook *h, const char *tag)
{
    void *addrs[KSU_INLINE_MAX_INSNS];
    u32 i;
    int rc;

    if (!h || !h->active)
        return;
    for (i = 0; i < h->n_insns; i++)
        addrs[i] = (void *)(h->target + i * 4u);
    rc = ih_patch_words(addrs, h->saved, (int)h->n_insns);
    if (rc)
        pr_warn("inline_hook: %s restore failed rc=%d\n", tag, rc);
    h->active = false;
}

#elif defined(__x86_64__)

#include <asm/insn.h>
#include <asm/page.h>

typedef int (*ih_insn_decode_fn)(struct insn *insn, const void *kaddr, int buf_len, enum insn_mode m);
static ih_insn_decode_fn g_ih_insn_decode;
static bool g_ih_insn_decode_tried;

static int ih_resolve_decoder(void)
{
    static const char *const names[] = { "insn_decode" };
    unsigned long addrs[1] = { 0 };

    if (!READ_ONCE(g_ih_insn_decode_tried)) {
        if (ksu_lookup_kernel_symbols(names, addrs, 1) > 0 && addrs[0])
            WRITE_ONCE(g_ih_insn_decode, (ih_insn_decode_fn)addrs[0]);
        WRITE_ONCE(g_ih_insn_decode_tried, true);
    }
    return g_ih_insn_decode ? 0 : -ENOSYS;
}

static bool ih_x86_insn_relative(const struct insn *insn)
{
    u8 b0, b1;

    if (insn->opcode.nbytes >= 1) {
        b0 = insn->opcode.bytes[0];
        if (b0 == 0xe8 || b0 == 0xe9 || b0 == 0xeb || (b0 >= 0x70 && b0 <= 0x7f) || (b0 >= 0xe0 && b0 <= 0xe3))
            return true;
    }
    if (insn->opcode.nbytes >= 2 && insn->opcode.bytes[0] == 0x0f) {
        b1 = insn->opcode.bytes[1];
        if (b1 >= 0x80 && b1 <= 0x8f)
            return true;
    }
    return false;
}

static bool ih_x86_insn_rip_rel(const struct insn *insn)
{
    return insn->modrm.nbytes && X86_MODRM_MOD(insn->modrm.value) == 0 && (insn->modrm.value & 7) == 5;
}

static int __nocfi ih_x86_decode(struct insn *insn, const void *addr)
{
    if (ih_resolve_decoder())
        return -ENOSYS;
    memset(insn, 0, sizeof(*insn));
    return g_ih_insn_decode(insn, addr, MAX_INSN_SIZE, INSN_MODE_KERN);
}

int ksu_inline_hook_install(struct ksu_inline_hook *h, unsigned long target, void *replace, const void *tramp_slot,
                            const char *tag)
{
    struct insn insn;
    u8 hdr[4], orig[KSU_INLINE_MAX_BYTES], patch[KSU_INLINE_MAX_BYTES], tramp[KSU_INLINE_TRAMP_SIZE];
    u32 off = 0, len = 0, tl;
    s32 rel;
    s64 diff;
    unsigned long rep, taddr, back;
    int rc;

    if (!h || !target || !replace || !tramp_slot)
        return -EINVAL;
    if (h->active)
        return 0;
    if (ih_resolve_decoder())
        return -ENOSYS;

    if (copy_from_kernel_nofault(hdr, (const void *)target, sizeof(hdr)))
        return -EFAULT;
    if (hdr[0] == 0xf3 && hdr[1] == 0x0f && hdr[2] == 0x1e && hdr[3] == 0xfa)
        off = 4;

    while (len < 5) {
        u32 ilen;

        if (len >= KSU_INLINE_MAX_BYTES - 8)
            return -EOPNOTSUPP;
        if (ih_x86_decode(&insn, (const void *)(target + off + len)))
            return -EOPNOTSUPP;
        ilen = insn.length;
        if (!ilen || ilen > 15 || len + ilen > KSU_INLINE_MAX_BYTES)
            return -EOPNOTSUPP;
        if (ih_x86_insn_relative(&insn) || ih_x86_insn_rip_rel(&insn)) {
            pr_debug("inline_hook: %s prologue+%u is not relocatable\n", tag, len);
            return -EOPNOTSUPP;
        }
        len += ilen;
    }

    if (((target + off) & ~PAGE_MASK) + len > PAGE_SIZE)
        return -EOPNOTSUPP;
    if (copy_from_kernel_nofault(orig, (const void *)(target + off), len))
        return -EFAULT;

    taddr = (unsigned long)tramp_slot;
    memset(tramp, 0x90, sizeof(tramp));
    tl = 0;
    tramp[tl++] = 0xf3;
    tramp[tl++] = 0x0f;
    tramp[tl++] = 0x1e;
    tramp[tl++] = 0xfa;
    memcpy(tramp + tl, orig, len);
    tl += len;
    back = target + off + len;
    diff = (s64)back - (s64)(taddr + tl + 5);
    if (diff < -(s64)0x80000000LL || diff > (s64)0x7fffffffLL)
        return -ERANGE;
    tramp[tl++] = 0xe9;
    rel = (s32)diff;
    memcpy(tramp + tl, &rel, sizeof(rel));
    tl += 4;

    rc = ksu_patch_text((void *)taddr, tramp, tl, 0);
    if (rc)
        return rc;
    if (copy_from_kernel_nofault(hdr, (const void *)taddr, sizeof(hdr)) || memcmp(hdr, tramp, sizeof(hdr)))
        return -EIO;

    rep = (unsigned long)replace;
    diff = (s64)rep - (s64)(target + off + 5);
    if (diff < -(s64)0x80000000LL || diff > (s64)0x7fffffffLL)
        return -ERANGE;
    memset(patch, 0x90, sizeof(patch));
    patch[0] = 0xe9;
    rel = (s32)diff;
    memcpy(patch + 1, &rel, sizeof(rel));

    rc = ksu_patch_text((void *)(target + off), patch, len, 0);
    if (rc) {
        pr_debug("inline_hook: %s entry patch failed rc=%d\n", tag, rc);
        return rc;
    }
    if (copy_from_kernel_nofault(hdr, (const void *)(target + off), 5) || hdr[0] != 0xe9) {
        (void)ksu_patch_text((void *)(target + off), orig, len, 0);
        return -EIO;
    }

    h->target = target;
    h->patch_off = off;
    h->saved_len = len;
    memcpy(h->saved, orig, len);
    h->active = true;
    pr_debug("inline_hook: installed on %s (off=%u len=%u)\n", tag, off, len);
    return 0;
}

void ksu_inline_hook_remove(struct ksu_inline_hook *h, const char *tag)
{
    int rc;

    if (!h || !h->active)
        return;
    rc = ksu_patch_text((void *)(h->target + h->patch_off), h->saved, h->saved_len, 0);
    if (rc)
        pr_warn("inline_hook: %s restore failed rc=%d\n", tag, rc);
    h->active = false;
}

#else

int ksu_inline_hook_install(struct ksu_inline_hook *h, unsigned long target, void *replace, const void *tramp_slot,
                            const char *tag)
{
    (void)h;
    (void)target;
    (void)replace;
    (void)tramp_slot;
    (void)tag;
    return -EOPNOTSUPP;
}

void ksu_inline_hook_remove(struct ksu_inline_hook *h, const char *tag)
{
    (void)h;
    (void)tag;
}

#endif
