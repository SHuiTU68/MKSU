// SPDX-License-Identifier: GPL-2.0-only
/*
 * AVC log spoof: rewrite the target SID of SELinux denials raised by the
 * su domain so that audit records read "priv_app" instead of "su".
 *
 * Implemented as a kretprobe whose entry handler runs before slow_avc_audit()
 * reads its arguments; only the audit path is touched, the access checks
 * themselves are not changed.
 */
#include <linux/cred.h>
#include <linux/init.h>
#include <linux/kprobes.h>
#include <linux/ptrace.h>
#include <linux/security.h>
#include <linux/string.h>
#include <linux/version.h>
#include <asm/ptrace.h>

#include "arch.h"
#include "klog.h" // IWYU pragma: keep
#include "policy/feature.h"

#include "avc_spoof.h"

static bool avc_spoof_enabled = false;
static bool avc_spoof_ready;
static u32 ksu_su_sid;
static u32 ksu_priv_app_sid;

#if defined(__aarch64__)
static u32 audit_tsid(struct pt_regs *regs)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 4, 0)
    return (u32)regs->regs[1];
#else
    return (u32)regs->regs[2];
#endif
}

static void audit_set_tsid(struct pt_regs *regs, u32 sid)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 4, 0)
    regs->regs[1] = sid;
#else
    regs->regs[2] = sid;
#endif
}
#elif defined(__x86_64__)
static u32 audit_tsid(struct pt_regs *regs)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 4, 0)
    return (u32)regs->si;
#else
    return (u32)regs->dx;
#endif
}

static void audit_set_tsid(struct pt_regs *regs, u32 sid)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 4, 0)
    regs->si = sid;
#else
    regs->dx = sid;
#endif
}
#else
static u32 audit_tsid(struct pt_regs *regs)
{
    return 0;
}

static void audit_set_tsid(struct pt_regs *regs, u32 sid)
{
}
#endif

/* Runs before slow_avc_audit() is entered, so the rewritten SID is what the
 * audit record is built from.  Returning 0 means "no return instance". */
static int avc_spoof_entry(struct kretprobe_instance *ri, struct pt_regs *regs)
{
    u32 tsid;

    if (!avc_spoof_enabled || !avc_spoof_ready)
        return 0;
    if (current_uid().val == 0)
        return 0;

    tsid = audit_tsid(regs);
    if (tsid != ksu_su_sid)
        return 0;

    audit_set_tsid(regs, ksu_priv_app_sid);
    return 0;
}

static struct kretprobe avc_spoof_kr = {
    .kp = {
        .symbol_name = "slow_avc_audit",
    },
    .entry_handler = avc_spoof_entry,
    .maxactive = 64,
};

static bool avc_spoof_kr_registered;

static int avc_spoof_resolve_sids(void)
{
    u32 sid;
    int ret;

    if (avc_spoof_ready)
        return 0;

    ret = security_secctx_to_secid("u:r:su:s0", 9, &sid);
    if (ret)
        return ret;
    ksu_su_sid = sid;

    ret = security_secctx_to_secid("u:r:priv_app:s0:c512,c768", 25, &sid);
    if (ret)
        return ret;
    ksu_priv_app_sid = sid;

    avc_spoof_ready = true;
    return 0;
}

static int avc_spoof_feature_get(u64 *value)
{
    *value = avc_spoof_enabled ? 1 : 0;
    return 0;
}

static int avc_spoof_feature_set(u64 value)
{
    bool enable = value != 0;
    int ret = 0;

    if (enable) {
        ret = avc_spoof_resolve_sids();
        if (ret) {
            pr_warn("avc_spoof: sid lookup failed: %d\n", ret);
            return ret;
        }
    }
    avc_spoof_enabled = enable;
    pr_info("avc_spoof: set to %d\n", enable);
    return 0;
}

static const struct ksu_feature_handler avc_spoof_handler = {
    .feature_id = KSU_FEATURE_AVC_SPOOF,
    .name = "avc_spoof",
    .get_handler = avc_spoof_feature_get,
    .set_handler = avc_spoof_feature_set,
};

void __init ksu_avc_spoof_init(void)
{
    int ret;

    if (ksu_register_feature_handler(&avc_spoof_handler))
        pr_err("Failed to register avc_spoof feature handler\n");

    ret = avc_spoof_resolve_sids();
    if (ret)
        pr_info("avc_spoof: sids not resolvable yet: %d\n", ret);

#if IS_ENABLED(CONFIG_KPROBES)
    if (!register_kretprobe(&avc_spoof_kr)) {
        avc_spoof_kr_registered = true;
    } else {
        pr_err("avc_spoof: failed to register slow_avc_audit kretprobe\n");
    }
#else
    pr_warn("avc_spoof: CONFIG_KPROBES is disabled\n");
#endif
}

void __exit ksu_avc_spoof_exit(void)
{
#if IS_ENABLED(CONFIG_KPROBES)
    if (avc_spoof_kr_registered)
        unregister_kretprobe(&avc_spoof_kr);
    avc_spoof_kr_registered = false;
#endif
    ksu_unregister_feature_handler(KSU_FEATURE_AVC_SPOOF);
}
