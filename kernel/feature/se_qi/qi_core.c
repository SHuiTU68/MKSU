// SPDX-License-Identifier: GPL-2.0
/*
 * qi_core: se_qi shadow selinux_policy lifecycle, KSU rules stamping,
 *          runtime symbol binding, and KSU_FEATURE_SELINUX_HIDE integration.
 */
#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>
#include <linux/mutex.h>
#include <linux/rcupdate.h>
#include <linux/string.h>
#include <linux/version.h>

#include "klog.h"
#include "infra/symbol_resolver.h"
#include "policy/feature.h"
#include "feature/selinux_hide.h"
#include "selinux/selinux.h"
#include "selinux/sepolicy.h"
#include "qi_internal.h"

#define ALL NULL

struct qi_syms g_qi_syms;
struct selinux_policy __rcu *g_qi_shadow_pol;
struct selinux_policy *g_qi_live_base;
u32 g_qi_su_type;
u32 g_qi_su_sid;
u32 g_qi_base_types_nprim;
bool g_qi_armed __read_mostly;
size_t g_qi_policy_base_len __read_mostly;

static struct selinux_policy *g_qi_stock_pol __read_mostly;
static bool g_qi_hiding __read_mostly = true;
static DEFINE_MUTEX(g_qi_init_mutex);

bool ksu_qi_active(void)
{
    return READ_ONCE(g_qi_armed) && READ_ONCE(g_qi_hiding);
}

bool ksu_qi_engine_active(void)
{
    return READ_ONCE(g_qi_armed);
}

static inline u32 qi_next_seqno(u32 cur)
{
    return cur == (u32)-1 ? 1u : cur + 1u;
}

/* Keep live policy seqno >= shadow seqno so pass-through decisions cache cleanly. */
static void qi_bump_live_seqno_locked(u32 seqno)
{
    struct selinux_policy *live =
        rcu_dereference_protected(selinux_state.policy, lockdep_is_held(&selinux_state.policy_mutex));

    if (live && live->latest_granting < seqno)
        WRITE_ONCE(live->latest_granting, seqno);
}

static bool qi_validate_symtab_prefix(struct policydb *old_db, struct policydb *new_db, u32 sym)
{
    struct symtab *old_st = &old_db->symtab[sym];
    struct symtab *new_st = &new_db->symtab[sym];
    u32 nprim = old_st->nprim;
    u32 i;

    if (new_st->nprim < nprim)
        return false;
    if (!nprim)
        return true;
    if (!old_db->sym_val_to_name[sym] || !new_db->sym_val_to_name[sym])
        return false;
    for (i = 0; i < nprim; i++) {
        const char *old_name = old_db->sym_val_to_name[sym][i];
        const char *new_name = new_db->sym_val_to_name[sym][i];

        if (!old_name || !new_name || strcmp(old_name, new_name) != 0)
            return false;
    }
    return true;
}

static bool qi_validate_tables(struct policydb *old_db, struct policydb *new_db)
{
    if (!qi_validate_symtab_prefix(old_db, new_db, SYM_TYPES))
        return false;
    return qi_validate_symtab_prefix(old_db, new_db, SYM_CLASSES);
}

static bool qi_copy_bool_states(struct policydb *dst, struct policydb *src)
{
    u32 i, nprim;

    if (!dst || !src || !g_qi_syms.evaluate_cond_nodes)
        return false;
    nprim = src->p_bools.nprim;
    if (nprim) {
        if (!src->bool_val_to_struct || !dst->bool_val_to_struct || !src->sym_val_to_name[SYM_BOOLS])
            return false;
    }
    for (i = 0; i < nprim; i++) {
        const char *name = src->sym_val_to_name[SYM_BOOLS][i];
        struct cond_bool_datum *src_bool = src->bool_val_to_struct[i];
        struct cond_bool_datum *dst_bool;

        if (!name || !src_bool)
            continue;
        dst_bool = symtab_search(&dst->p_bools, name);
        if (dst_bool)
            dst_bool->state = src_bool->state;
    }
    g_qi_syms.evaluate_cond_nodes(dst);
    return true;
}

static struct selinux_policy *qi_clone_shadow_with_bools(struct selinux_policy *old_shadow,
                                                         struct selinux_policy *live_pol, u32 *seqno_out)
{
    struct selinux_policy *new_shadow;
    u32 seq;

    new_shadow = ksu_dup_sepolicy(old_shadow);
    if (IS_ERR(new_shadow))
        return new_shadow;
    if (!qi_copy_bool_states(&new_shadow->policydb, &live_pol->policydb)) {
        ksu_destroy_sepolicy(new_shadow);
        return ERR_PTR(-EOPNOTSUPP);
    }
    new_shadow->policydb.len = qi_shadow_policy_bound(&new_shadow->policydb);
    seq = old_shadow->latest_granting;
    if (live_pol->latest_granting > seq)
        seq = live_pol->latest_granting;
    seq = qi_next_seqno(seq);
    new_shadow->latest_granting = seq;
    *seqno_out = seq;
    return new_shadow;
}

static int qi_resolve_symbols(void)
{
    static const char *const sym_names[] = {
        "security_compute_av",
        "security_compute_av_user",
        "security_compute_xperms_decision",
        "context_struct_compute_av",
        "sidtab_search_entry_force",
        "security_context_to_sid_force",
        "cond_compute_xperms",
        "services_compute_xperms_decision",
        "ebitmap_destroy",
        "avc_has_perm",
        "sel_load_ops",
        "sel_policy_ops",
        "evaluate_cond_nodes",
        "sel_commit_bools_ops",
#ifdef CONFIG_KSU_SE_QI_INLINE
        "aarch64_insn_patch_text",
#endif
    };
    unsigned long addrs[ARRAY_SIZE(sym_names)] = { 0 };
    int rc;

    if (g_qi_syms.resolved)
        return 0;

    rc = ksu_lookup_kernel_symbols(sym_names, addrs, ARRAY_SIZE(sym_names));
    if (rc < 0)
        return rc;

    g_qi_syms.security_compute_av = addrs[0];
    g_qi_syms.security_compute_av_user = addrs[1];
    g_qi_syms.security_compute_xperms_decision = addrs[2];
    g_qi_syms.context_struct_compute_av = (void *)addrs[3];
    g_qi_syms.sidtab_search_entry_force = (void *)addrs[4];
    g_qi_syms.security_context_to_sid_force = (void *)addrs[5];
    g_qi_syms.cond_compute_xperms = (void *)addrs[6];
    g_qi_syms.services_compute_xperms_decision = (void *)addrs[7];
    g_qi_syms.ebitmap_destroy = (void *)addrs[8];
    g_qi_syms.avc_has_perm = (void *)addrs[9];
    g_qi_syms.sel_load_ops = (const struct file_operations *)addrs[10];
    g_qi_syms.sel_policy_ops = (const struct file_operations *)addrs[11];
    g_qi_syms.evaluate_cond_nodes = (void *)addrs[12];
    g_qi_syms.sel_commit_bools_ops = (const struct file_operations *)addrs[13];
#ifdef CONFIG_KSU_SE_QI_INLINE
    g_qi_syms.aarch64_insn_patch_text = (void *)addrs[14];
#endif

    g_qi_syms.sel_write_load = (unsigned long)ksu_resolve_symbol_for_functable_hook("sel_write_load");
    g_qi_syms.sel_open_policy = (unsigned long)ksu_resolve_symbol_for_functable_hook("sel_open_policy");
    g_qi_syms.sel_release_policy = (unsigned long)ksu_resolve_symbol_for_functable_hook("sel_release_policy");
    g_qi_syms.sel_commit_bools_write = (unsigned long)ksu_resolve_symbol_for_functable_hook("sel_commit_bools_write");

    if (!g_qi_syms.security_compute_av || !g_qi_syms.security_compute_av_user ||
        !g_qi_syms.security_compute_xperms_decision || !g_qi_syms.context_struct_compute_av ||
        !g_qi_syms.sidtab_search_entry_force || !g_qi_syms.security_context_to_sid_force ||
        !g_qi_syms.cond_compute_xperms || !g_qi_syms.services_compute_xperms_decision || !g_qi_syms.ebitmap_destroy
#ifdef CONFIG_KSU_SE_QI_INLINE
        || !g_qi_syms.aarch64_insn_patch_text
#endif
    ) {
        pr_err(
            "se_qi: required symbol missing (av=%lx avu=%lx xp=%lx ccav=%px stf=%px ctsf=%px cxp=%px sxp=%px ebd=%px)\n",
            g_qi_syms.security_compute_av, g_qi_syms.security_compute_av_user,
            g_qi_syms.security_compute_xperms_decision, g_qi_syms.context_struct_compute_av,
            g_qi_syms.sidtab_search_entry_force, g_qi_syms.security_context_to_sid_force, g_qi_syms.cond_compute_xperms,
            g_qi_syms.services_compute_xperms_decision, g_qi_syms.ebitmap_destroy);
        return -ENOENT;
    }

    g_qi_syms.resolved = true;
    pr_debug("se_qi: core symbols resolved (load_ops=%px policy_ops=%px)\n", g_qi_syms.sel_load_ops,
             g_qi_syms.sel_policy_ops);
    return 0;
}

static void qi_stamp_root_domain_rules(struct policydb *db, const char *dom)
{
    ksu_permissive(db, dom);
    ksu_typeattribute(db, dom, "mlstrustedsubject");
    ksu_typeattribute(db, dom, "netdomain");
    ksu_typeattribute(db, dom, "bluetoothdomain");

    ksu_allow(db, dom, ALL, ALL, ALL);
    if (db->policyvers >= POLICYDB_VERSION_XPERMS_IOCTL) {
        ksu_allowxperm(db, dom, ALL, "blk_file", ALL);
        ksu_allowxperm(db, dom, ALL, "fifo_file", ALL);
        ksu_allowxperm(db, dom, ALL, "chr_file", ALL);
        ksu_allowxperm(db, dom, ALL, "file", ALL);
    }

    ksu_allow(db, "init", dom, ALL, ALL);

    ksu_allow(db, "servicemanager", dom, "dir", "search");
    ksu_allow(db, "servicemanager", dom, "dir", "read");
    ksu_allow(db, "servicemanager", dom, "file", "open");
    ksu_allow(db, "servicemanager", dom, "file", "read");
    ksu_allow(db, "servicemanager", dom, "process", "getattr");
    ksu_allow(db, "domain", dom, "process", "sigchld");

    ksu_allow(db, "logd", dom, "dir", "search");
    ksu_allow(db, "logd", dom, "file", "read");
    ksu_allow(db, "logd", dom, "file", "open");
    ksu_allow(db, "logd", dom, "file", "getattr");

    ksu_allow(db, "domain", dom, "fd", "use");
    ksu_allow(db, "domain", dom, "fifo_file", "write");
    ksu_allow(db, "domain", dom, "fifo_file", "read");
    ksu_allow(db, "domain", dom, "fifo_file", "open");
    ksu_allow(db, "domain", dom, "fifo_file", "getattr");
    ksu_allow(db, "domain", dom, "unix_stream_socket", "read");
    ksu_allow(db, "domain", dom, "unix_stream_socket", "write");
    ksu_allow(db, "domain", dom, "unix_stream_socket", "connectto");
    ksu_allow(db, "domain", dom, "unix_stream_socket", "getopt");
    ksu_allow(db, "domain", dom, "unix_stream_socket", "getattr");

    ksu_allow(db, "domain", dom, "memfd_file", "execute");
    ksu_allow(db, "domain", dom, "memfd_file", "getattr");
    ksu_allow(db, "domain", dom, "memfd_file", "map");
    ksu_allow(db, "domain", dom, "memfd_file", "read");
    ksu_allow(db, "domain", dom, "memfd_file", "write");

    ksu_allow(db, "hwservicemanager", dom, "dir", "search");
    ksu_allow(db, "hwservicemanager", dom, "file", "read");
    ksu_allow(db, "hwservicemanager", dom, "file", "open");
    ksu_allow(db, "hwservicemanager", dom, "process", "getattr");

    ksu_allow(db, "domain", dom, "binder", ALL);
    ksu_allow(db, "logd", dom, "process", "getattr");
    ksu_allow(db, "system_server", dom, "process", "getpgid");
    ksu_allow(db, "system_server", dom, "process", "sigkill");

    ksu_dontaudit(db, "domain", dom, ALL, ALL);
}

static void qi_apply_ksu_rules_to_db(struct policydb *db)
{
    qi_stamp_root_domain_rules(db, KSU_QI_SU_DOMAIN);

    ksu_type(db, KERNEL_SU_DOMAIN, "domain");
    qi_stamp_root_domain_rules(db, KERNEL_SU_DOMAIN);

    ksu_type(db, KERNEL_SU_FILE, "file_type");
    ksu_typeattribute(db, KERNEL_SU_FILE, "mlstrustedobject");
    ksu_allow(db, "domain", KERNEL_SU_FILE, ALL, ALL);

    ksu_dontaudit(db, "domain", KERNEL_SU_FILE, ALL, ALL);
}

/* ---------- Public entry: arm se_qi instead of mutating live ---------- */

int ksu_qi_apply_kernelsu_rules(void)
{
    struct selinux_policy *live_pol, *shadow_pol, *old_shadow;
    struct type_datum *su_td;
    u32 su_sid = 0;
    u32 live_seqno;
    int rc;

    mutex_lock(&g_qi_init_mutex);

    if (READ_ONCE(g_qi_armed)) {
        mutex_unlock(&g_qi_init_mutex);
        return 0;
    }

    rc = qi_resolve_symbols();
    if (rc) {
        mutex_unlock(&g_qi_init_mutex);
        return rc;
    }

    rc = security_secctx_to_secid(KSU_QI_SU_CONTEXT, sizeof(KSU_QI_SU_CONTEXT) - 1, &su_sid);
    if (rc || !su_sid) {
        pr_err("se_qi: stock %s missing in live (rc=%d), falling back\n", KSU_QI_SU_CONTEXT, rc);
        mutex_unlock(&g_qi_init_mutex);
        return -ENOENT;
    }

    mutex_lock(&selinux_state.policy_mutex);
    live_pol = rcu_dereference_protected(selinux_state.policy, lockdep_is_held(&selinux_state.policy_mutex));
    if (!live_pol) {
        mutex_unlock(&selinux_state.policy_mutex);
        mutex_unlock(&g_qi_init_mutex);
        return -EINVAL;
    }

    su_td = symtab_search(&live_pol->policydb.p_types, KSU_QI_SU_DOMAIN);
    if (!su_td || su_td->attribute || !su_td->value) {
        mutex_unlock(&selinux_state.policy_mutex);
        mutex_unlock(&g_qi_init_mutex);
        return -ENOENT;
    }

    shadow_pol = ksu_dup_sepolicy(live_pol);
    if (IS_ERR(shadow_pol)) {
        rc = PTR_ERR(shadow_pol);
        pr_err("se_qi: ksu_dup_sepolicy failed rc=%d\n", rc);
        mutex_unlock(&selinux_state.policy_mutex);
        mutex_unlock(&g_qi_init_mutex);
        return rc;
    }

    WRITE_ONCE(g_qi_policy_base_len, live_pol->policydb.len);
    qi_apply_ksu_rules_to_db(&shadow_pol->policydb);
    shadow_pol->policydb.len = qi_shadow_policy_bound(&shadow_pol->policydb);
    live_seqno = live_pol->latest_granting;
    shadow_pol->latest_granting = live_seqno;

    old_shadow = rcu_dereference_protected(g_qi_shadow_pol, lockdep_is_held(&selinux_state.policy_mutex));
    WRITE_ONCE(g_qi_su_type, su_td->value);
    WRITE_ONCE(g_qi_su_sid, su_sid);
    WRITE_ONCE(g_qi_base_types_nprim, live_pol->policydb.p_types.nprim);
    WRITE_ONCE(g_qi_live_base, live_pol);
    WRITE_ONCE(g_qi_stock_pol, live_pol);
    rcu_assign_pointer(g_qi_shadow_pol, shadow_pol);

    mutex_unlock(&selinux_state.policy_mutex);

    if (old_shadow) {
        synchronize_rcu();
        ksu_destroy_sepolicy(old_shadow);
    }

    if (!READ_ONCE(g_qi_armed)) {
        rc = qi_decision_install_runtime();
        if (rc) {
            pr_err("se_qi: runtime hook install failed rc=%d, rolling back\n", rc);
            mutex_lock(&selinux_state.policy_mutex);
            old_shadow = rcu_dereference_protected(g_qi_shadow_pol, lockdep_is_held(&selinux_state.policy_mutex));
            rcu_assign_pointer(g_qi_shadow_pol, NULL);
            mutex_unlock(&selinux_state.policy_mutex);
            if (old_shadow) {
                synchronize_rcu();
                ksu_destroy_sepolicy(old_shadow);
            }
            WRITE_ONCE(g_qi_stock_pol, NULL);
            WRITE_ONCE(g_qi_live_base, NULL);
            WRITE_ONCE(g_qi_hiding, false);
            mutex_unlock(&g_qi_init_mutex);
            return rc;
        }
        WRITE_ONCE(g_qi_hiding, true);
        WRITE_ONCE(g_qi_armed, true);
    }

    qi_avc_ss_reset(live_seqno);

    pr_debug("se_qi: armed (live untouched, latest_granting=%u, su_type=%u, su_sid=%u, base_types=%u)\n", live_seqno,
             g_qi_su_type, g_qi_su_sid, g_qi_base_types_nprim);
    mutex_unlock(&g_qi_init_mutex);
    return 0;
}

/* ---------- handle_sepolicy() shadow transaction API ---------- */

int ksu_qi_handle_sepolicy_begin(struct selinux_policy **new_pol, struct selinux_policy **old_pol)
{
    struct selinux_policy *cur, *dup;

    mutex_lock(&g_qi_init_mutex);
    mutex_lock(&selinux_state.policy_mutex);
    cur = rcu_dereference_protected(g_qi_shadow_pol, lockdep_is_held(&selinux_state.policy_mutex));
    if (!cur) {
        mutex_unlock(&selinux_state.policy_mutex);
        mutex_unlock(&g_qi_init_mutex);
        return -ENODEV;
    }
    dup = ksu_dup_sepolicy(cur);
    if (IS_ERR(dup)) {
        mutex_unlock(&selinux_state.policy_mutex);
        mutex_unlock(&g_qi_init_mutex);
        return PTR_ERR(dup);
    }
    *old_pol = cur;
    *new_pol = dup;
    return 0;
}

void ksu_qi_handle_sepolicy_commit(struct selinux_policy *new_pol, struct selinux_policy *old_pol)
{
    struct selinux_policy *live_pol;
    u32 new_seqno = qi_next_seqno(old_pol ? old_pol->latest_granting : 1u);
    bool hidden;

    live_pol = rcu_dereference_protected(selinux_state.policy, lockdep_is_held(&selinux_state.policy_mutex));
    hidden = (live_pol == READ_ONCE(g_qi_live_base));
    new_pol->latest_granting = new_seqno;
    new_pol->policydb.len = qi_shadow_policy_bound(&new_pol->policydb);

    rcu_assign_pointer(g_qi_shadow_pol, new_pol);
    if (!hidden) {
        if (live_pol == old_pol)
            rcu_assign_pointer(selinux_state.policy, new_pol);
        else
            pr_warn("se_qi: live policy drifted during sepolicy commit\n");
    } else {
        qi_bump_live_seqno_locked(new_seqno);
    }
    mutex_unlock(&selinux_state.policy_mutex);

    synchronize_rcu();
    ksu_destroy_sepolicy(old_pol);
    qi_avc_ss_reset(new_seqno);
    mutex_unlock(&g_qi_init_mutex);
}

void ksu_qi_handle_sepolicy_abort(struct selinux_policy *new_pol)
{
    if (new_pol)
        ksu_destroy_sepolicy(new_pol);
    mutex_unlock(&selinux_state.policy_mutex);
    mutex_unlock(&g_qi_init_mutex);
}

/* ---------- /sys/fs/selinux/{load,policy} shadow helpers ---------- */

int qi_serialize_shadow_policy(void **out_buf, size_t *out_len)
{
    struct selinux_policy *cur;
    struct policy_file fp;
    void *data;
    size_t len;
    int rc;

    mutex_lock(&selinux_state.policy_mutex);
    cur = rcu_dereference_protected(g_qi_shadow_pol, lockdep_is_held(&selinux_state.policy_mutex));
    if (!cur) {
        mutex_unlock(&selinux_state.policy_mutex);
        return -ENODEV;
    }

    len = qi_shadow_policy_bound(&cur->policydb);
    data = vmalloc(len);
    if (!data) {
        mutex_unlock(&selinux_state.policy_mutex);
        return -ENOMEM;
    }

    fp.data = data;
    fp.len = len;
    rc = policydb_write(&cur->policydb, &fp);
    if (rc) {
        mutex_unlock(&selinux_state.policy_mutex);
        vfree(data);
        return rc;
    }
    len -= fp.len;
#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 18, 0)
    if (len >= 24) {
        u32 *config_ptr = (u32 *)((unsigned long)data + 20);

        if (cur->policydb.android_netlink_route)
            *config_ptr |= POLICYDB_CONFIG_ANDROID_NETLINK_ROUTE;
        if (cur->policydb.android_netlink_getneigh)
            *config_ptr |= POLICYDB_CONFIG_ANDROID_NETLINK_GETNEIGH;
    }
#endif
    mutex_unlock(&selinux_state.policy_mutex);

    *out_buf = data;
    *out_len = len;
    return 0;
}

int qi_absorb_load_blob(const void *data, size_t len)
{
    struct selinux_policy *old_shadow, *new_pol, *live_pol;
    struct policy_file fp;
    struct type_datum *su_td;
    u32 new_seqno;
    bool hidden;
    int rc;

    mutex_lock(&g_qi_init_mutex);
    mutex_lock(&selinux_state.policy_mutex);
    old_shadow = rcu_dereference_protected(g_qi_shadow_pol, lockdep_is_held(&selinux_state.policy_mutex));
    live_pol = rcu_dereference_protected(selinux_state.policy, lockdep_is_held(&selinux_state.policy_mutex));
    if (!old_shadow || !live_pol) {
        mutex_unlock(&selinux_state.policy_mutex);
        mutex_unlock(&g_qi_init_mutex);
        return -ENODEV;
    }
    hidden = (live_pol == READ_ONCE(g_qi_live_base));
    if (!hidden && live_pol != old_shadow) {
        pr_warn("se_qi: /load rejected (live policy drifted)\n");
        mutex_unlock(&selinux_state.policy_mutex);
        mutex_unlock(&g_qi_init_mutex);
        return -EBUSY;
    }

    new_pol = kmemdup(old_shadow, sizeof(*old_shadow), GFP_KERNEL);
    if (!new_pol) {
        mutex_unlock(&selinux_state.policy_mutex);
        mutex_unlock(&g_qi_init_mutex);
        return -ENOMEM;
    }
    memset(&new_pol->policydb, 0, sizeof(new_pol->policydb));

    fp.data = (void *)data;
    fp.len = len;
    rc = policydb_read(&new_pol->policydb, &fp);
    if (rc) {
        kfree(new_pol);
        mutex_unlock(&selinux_state.policy_mutex);
        mutex_unlock(&g_qi_init_mutex);
        return rc;
    }
    new_pol->policydb.len = len;

    su_td = symtab_search(&new_pol->policydb.p_types, KSU_QI_SU_DOMAIN);
    if (!su_td || su_td->value != g_qi_su_type || new_pol->policydb.p_types.nprim < g_qi_base_types_nprim) {
        pr_warn("se_qi: /load rejected (base type table shifted)\n");
        ksu_destroy_sepolicy(new_pol);
        mutex_unlock(&selinux_state.policy_mutex);
        mutex_unlock(&g_qi_init_mutex);
        return -EINVAL;
    }

    qi_apply_ksu_rules_to_db(&new_pol->policydb);
    if (!qi_validate_tables(&old_shadow->policydb, &new_pol->policydb)) {
        pr_warn("se_qi: /load rejected (type/class table incompatible with live sidtab)\n");
        ksu_destroy_sepolicy(new_pol);
        mutex_unlock(&selinux_state.policy_mutex);
        mutex_unlock(&g_qi_init_mutex);
        return -EINVAL;
    }
    if (!qi_copy_bool_states(&new_pol->policydb, &old_shadow->policydb)) {
        pr_warn("se_qi: /load rejected (boolean table update failed)\n");
        ksu_destroy_sepolicy(new_pol);
        mutex_unlock(&selinux_state.policy_mutex);
        mutex_unlock(&g_qi_init_mutex);
        return -EINVAL;
    }
    if ((size_t)len > READ_ONCE(g_qi_policy_base_len))
        WRITE_ONCE(g_qi_policy_base_len, (size_t)len);
    new_pol->policydb.len = qi_shadow_policy_bound(&new_pol->policydb);

    new_seqno = qi_next_seqno(old_shadow->latest_granting);
    new_pol->latest_granting = new_seqno;
    rcu_assign_pointer(g_qi_shadow_pol, new_pol);
    if (!hidden)
        rcu_assign_pointer(selinux_state.policy, new_pol);
    else
        qi_bump_live_seqno_locked(new_seqno);
    mutex_unlock(&selinux_state.policy_mutex);

    synchronize_rcu();
    ksu_destroy_sepolicy(old_shadow);
    qi_avc_ss_reset(new_seqno);
    mutex_unlock(&g_qi_init_mutex);
    pr_debug("se_qi: absorbed /load (%zu bytes) into %s policy\n", len,
             hidden ? "shadow (live untouched)" : "live shadow");
    return 0;
}

/* ---------- Domain & force-SID helpers for kernel/selinux/selinux.c ---------- */

const char *ksu_qi_map_domain(const char *domain)
{
    if (!domain || !ksu_qi_active())
        return domain;
    if (strcmp(domain, KERNEL_SU_CONTEXT) == 0)
        return KSU_QI_SU_CONTEXT;
    return domain;
}

int __nocfi ksu_qi_ctx_to_sid_force(const char *ctx, u32 len, u32 *sid)
{
    if (!ctx || !len || !sid)
        return -EINVAL;
    if (!g_qi_syms.security_context_to_sid_force)
        return -ENOSYS;
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 4, 0)
    return g_qi_syms.security_context_to_sid_force(ctx, len, sid);
#else
    return g_qi_syms.security_context_to_sid_force(&selinux_state, ctx, len, sid);
#endif
}

/* ---------- Boolean transaction sync (security_set_bools replaces live) ---------- */

int qi_bool_commit_lock(struct selinux_policy **old_live, struct selinux_policy **old_shadow)
{
    mutex_lock(&g_qi_init_mutex);
    if (!READ_ONCE(g_qi_armed)) {
        mutex_unlock(&g_qi_init_mutex);
        return -EOPNOTSUPP;
    }

    mutex_lock(&selinux_state.policy_mutex);
    *old_live = rcu_dereference_protected(selinux_state.policy, lockdep_is_held(&selinux_state.policy_mutex));
    *old_shadow = rcu_dereference_protected(g_qi_shadow_pol, lockdep_is_held(&selinux_state.policy_mutex));
    mutex_unlock(&selinux_state.policy_mutex);
    return 0;
}

void qi_bool_commit_unlock(bool success, struct selinux_policy *old_live, struct selinux_policy *old_shadow)
{
    struct selinux_policy *live, *shadow, *stock, *to_destroy = NULL;
    u32 reset_seqno = 0;

    if (success) {
        mutex_lock(&selinux_state.policy_mutex);
        live = rcu_dereference_protected(selinux_state.policy, lockdep_is_held(&selinux_state.policy_mutex));
        shadow = rcu_dereference_protected(g_qi_shadow_pol, lockdep_is_held(&selinux_state.policy_mutex));
        stock = READ_ONCE(g_qi_stock_pol);

        if (old_live && old_live == stock) {
            /* Hidden mode: security_set_bools() replaced and freed stock live. */
            if (live && live != old_live) {
                WRITE_ONCE(g_qi_stock_pol, live);
                WRITE_ONCE(g_qi_live_base, live);
                if (shadow) {
                    struct selinux_policy *new_shadow;
                    u32 seq = 0;

                    new_shadow = qi_clone_shadow_with_bools(shadow, live, &seq);
                    if (!IS_ERR(new_shadow)) {
                        rcu_assign_pointer(g_qi_shadow_pol, new_shadow);
                        qi_bump_live_seqno_locked(seq);
                        to_destroy = shadow;
                        reset_seqno = seq;
                    } else {
                        pr_warn("se_qi: bool sync to shadow failed rc=%ld\n", PTR_ERR(new_shadow));
                        reset_seqno = live->latest_granting;
                    }
                }
            }
        } else if (old_live && old_live == old_shadow) {
            /* Unhidden mode: security_set_bools() replaced live shadow policy. */
            if (live && live != old_live) {
                rcu_assign_pointer(g_qi_shadow_pol, live);
                reset_seqno = live->latest_granting;
            }
        } else {
            pr_warn("se_qi: bool commit on drifted live policy\n");
        }
        mutex_unlock(&selinux_state.policy_mutex);

        if (to_destroy) {
            synchronize_rcu();
            ksu_destroy_sepolicy(to_destroy);
        }
        if (reset_seqno)
            qi_avc_ss_reset(reset_seqno);
    }
    mutex_unlock(&g_qi_init_mutex);
}

/* ---------- KSU_FEATURE_SELINUX_HIDE (ID 4) & selinux_hide.h hooks ---------- */

static int qi_set_hiding_mode(bool enable)
{
    struct selinux_policy *live, *stock, *shadow, *old_stock = NULL, *new_stock = NULL;
    u32 new_seqno;

    if (!READ_ONCE(g_qi_armed))
        return enable ? -EOPNOTSUPP : 0;

    mutex_lock(&g_qi_init_mutex);
    if (READ_ONCE(g_qi_hiding) == enable) {
        mutex_unlock(&g_qi_init_mutex);
        return 0;
    }

    stock = READ_ONCE(g_qi_stock_pol);
    if (!stock) {
        mutex_unlock(&g_qi_init_mutex);
        return -ENODEV;
    }

    mutex_lock(&selinux_state.policy_mutex);
    live = rcu_dereference_protected(selinux_state.policy, lockdep_is_held(&selinux_state.policy_mutex));
    shadow = rcu_dereference_protected(g_qi_shadow_pol, lockdep_is_held(&selinux_state.policy_mutex));
    if (!live || !shadow) {
        mutex_unlock(&selinux_state.policy_mutex);
        mutex_unlock(&g_qi_init_mutex);
        return -ENODEV;
    }
    if (live != stock && live != shadow) {
        pr_warn("se_qi: live policy drifted, refusing to toggle hide\n");
        mutex_unlock(&selinux_state.policy_mutex);
        mutex_unlock(&g_qi_init_mutex);
        return -EBUSY;
    }

    new_seqno = shadow->latest_granting;
    if (live->latest_granting > new_seqno)
        new_seqno = live->latest_granting;
    new_seqno = qi_next_seqno(new_seqno);
    if (enable) {
        /*
         * Rebuild stock with the current boolean states so /boolean reads and
         * conditional decisions match the shadow policy. The new policy is
         * fully constructed before publishing, and old stock is freed after
         * an RCU grace period because it is no longer the live policy.
         */
        new_stock = ksu_dup_sepolicy(stock);
        if (IS_ERR(new_stock)) {
            int rc = PTR_ERR(new_stock);

            new_stock = NULL;
            mutex_unlock(&selinux_state.policy_mutex);
            mutex_unlock(&g_qi_init_mutex);
            return rc;
        }
        if (!qi_copy_bool_states(&new_stock->policydb, &shadow->policydb)) {
            ksu_destroy_sepolicy(new_stock);
            mutex_unlock(&selinux_state.policy_mutex);
            mutex_unlock(&g_qi_init_mutex);
            return -EOPNOTSUPP;
        }
        new_stock->latest_granting = new_seqno;
        if (new_stock->policydb.len > READ_ONCE(g_qi_policy_base_len))
            WRITE_ONCE(g_qi_policy_base_len, new_stock->policydb.len);
        WRITE_ONCE(shadow->latest_granting, new_seqno);
        old_stock = stock;
        WRITE_ONCE(g_qi_hiding, true);
        rcu_assign_pointer(selinux_state.policy, new_stock);
        WRITE_ONCE(g_qi_stock_pol, new_stock);
        WRITE_ONCE(g_qi_live_base, new_stock);
    } else {
        /* Swap live to the modified shadow while still hidden, then expose it. */
        WRITE_ONCE(shadow->latest_granting, new_seqno);
        rcu_assign_pointer(selinux_state.policy, shadow);
        WRITE_ONCE(g_qi_hiding, false);
    }
    mutex_unlock(&selinux_state.policy_mutex);

    if (old_stock) {
        synchronize_rcu();
        ksu_destroy_sepolicy(old_stock);
    }
    qi_avc_ss_reset(new_seqno);
    cache_sid();
    mutex_unlock(&g_qi_init_mutex);
    pr_info("se_qi: SELinux hiding %s (hotplug)\n", enable ? "enabled" : "disabled");
    return 0;
}

static int qi_feature_get(u64 *value)
{
    *value = ksu_qi_active() ? 1 : 0;
    return 0;
}

static int qi_feature_set(u64 value)
{
    return qi_set_hiding_mode(value != 0);
}

static const struct ksu_feature_handler qi_selinux_hide_handler = {
    .feature_id = KSU_FEATURE_SELINUX_HIDE,
    .name = "selinux_hide",
    .get_handler = qi_feature_get,
    .set_handler = qi_feature_set,
};

void ksu_selinux_hide_handle_second_stage(void)
{
}

void ksu_selinux_hide_handle_post_fs_data(void)
{
}

void ksu_selinux_hide_drop_backup_if_unused(void)
{
}

void __init ksu_selinux_hide_init(void)
{
    if (ksu_register_feature_handler(&qi_selinux_hide_handler))
        pr_err("se_qi: failed to register selinux_hide feature\n");
    qi_decision_install_early_lsm();
}

void __exit ksu_selinux_hide_exit(void)
{
    struct selinux_policy *old_shadow, *live, *stock;

    ksu_unregister_feature_handler(KSU_FEATURE_SELINUX_HIDE);
    mutex_lock(&g_qi_init_mutex);
    WRITE_ONCE(g_qi_armed, false);
    WRITE_ONCE(g_qi_hiding, false);
    qi_decision_remove_runtime();
    qi_decision_remove_early_lsm();

    mutex_lock(&selinux_state.policy_mutex);
    old_shadow = rcu_dereference_protected(g_qi_shadow_pol, lockdep_is_held(&selinux_state.policy_mutex));
    live = rcu_dereference_protected(selinux_state.policy, lockdep_is_held(&selinux_state.policy_mutex));
    stock = READ_ONCE(g_qi_stock_pol);
    if (stock && live == old_shadow)
        rcu_assign_pointer(selinux_state.policy, stock);
    rcu_assign_pointer(g_qi_shadow_pol, NULL);
    WRITE_ONCE(g_qi_live_base, NULL);
    WRITE_ONCE(g_qi_stock_pol, NULL);
    mutex_unlock(&selinux_state.policy_mutex);

    if (old_shadow) {
        synchronize_rcu();
        ksu_destroy_sepolicy(old_shadow);
    }
    mutex_unlock(&g_qi_init_mutex);
}
