// SPDX-License-Identifier: GPL-2.0-only
/*
 * AVC log spoof: rewrite the target SID of SELinux denials raised by the
 * su domain so that audit records read "priv_app" instead of "su".
 *
 * Implemented as an inline entry hook on slow_avc_audit(); the rewritten SID
 * is passed to the original function through its .text trampoline.  Only the
 * audit path is touched, the access checks themselves are not changed.
 */
#include <linux/cred.h>
#include <linux/init.h>
#include <linux/security.h>
#include <linux/string.h>
#include <linux/version.h>

#include "arch.h"
#include "hook/inline_hook.h"
#include "infra/symbol_resolver.h"
#include "klog.h" // IWYU pragma: keep
#include "policy/feature.h"

#include "avc_spoof.h"

static bool avc_spoof_enabled = false;
static bool avc_spoof_ready;
static u32 ksu_su_sid;
static u32 ksu_priv_app_sid;

#if defined(__aarch64__) || defined(__x86_64__)

KSU_INLINE_TRAMP_DEFINE(avc_spoof_tramp);
static struct ksu_inline_hook avc_spoof_hook;
static unsigned long avc_spoof_addr;

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 4, 0)
typedef int (*avc_audit_fn)(u32 ssid, u32 tsid, u16 tclass, u32 requested, u32 audited, u32 denied, int result,
                            void *a);

static inline int __nocfi avc_call_orig(u32 ssid, u32 tsid, u16 tclass, u32 requested, u32 audited, u32 denied,
                                        int result, void *a)
{
    return ((avc_audit_fn)(unsigned long)avc_spoof_tramp)(ssid, tsid, tclass, requested, audited, denied, result, a);
}

static int avc_spoof_audit(u32 ssid, u32 tsid, u16 tclass, u32 requested, u32 audited, u32 denied, int result, void *a)
{
    if (avc_spoof_enabled && avc_spoof_ready && current_uid().val != 0 && tsid == ksu_su_sid)
        tsid = ksu_priv_app_sid;
    return avc_call_orig(ssid, tsid, tclass, requested, audited, denied, result, a);
}
#else
typedef int (*avc_audit_fn)(void *state, u32 ssid, u32 tsid, u16 tclass, u32 requested, u32 audited, u32 denied,
                            int result, void *a);

static inline int __nocfi avc_call_orig(void *state, u32 ssid, u32 tsid, u16 tclass, u32 requested, u32 audited,
                                        u32 denied, int result, void *a)
{
    return ((avc_audit_fn)(unsigned long)avc_spoof_tramp)(state, ssid, tsid, tclass, requested, audited, denied, result,
                                                          a);
}

static int avc_spoof_audit(void *state, u32 ssid, u32 tsid, u16 tclass, u32 requested, u32 audited, u32 denied,
                           int result, void *a)
{
    if (avc_spoof_enabled && avc_spoof_ready && current_uid().val != 0 && tsid == ksu_su_sid)
        tsid = ksu_priv_app_sid;
    return avc_call_orig(state, ssid, tsid, tclass, requested, audited, denied, result, a);
}
#endif

static void avc_spoof_install_hook(void)
{
    static const char *const names[] = { "slow_avc_audit" };
    unsigned long addrs[1] = { 0 };
    int rc;

    if (ksu_lookup_kernel_symbols(names, addrs, 1) <= 0 || !addrs[0]) {
        pr_err("avc_spoof: slow_avc_audit symbol not found\n");
        return;
    }
    avc_spoof_addr = addrs[0];
    rc = ksu_inline_hook_install(&avc_spoof_hook, avc_spoof_addr, (void *)avc_spoof_audit, avc_spoof_tramp,
                                 "slow_avc_audit");
    if (rc)
        pr_err("avc_spoof: failed to hook slow_avc_audit: %d\n", rc);
}

#else

static void avc_spoof_install_hook(void)
{
    pr_warn("avc_spoof: unsupported architecture\n");
}

#endif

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

    avc_spoof_install_hook();
}

void __exit ksu_avc_spoof_exit(void)
{
#if defined(__aarch64__) || defined(__x86_64__)
    if (avc_spoof_hook.active)
        ksu_inline_hook_remove(&avc_spoof_hook, "slow_avc_audit");
#endif
    ksu_unregister_feature_handler(KSU_FEATURE_AVC_SPOOF);
}
