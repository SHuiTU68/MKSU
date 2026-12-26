// SPDX-License-Identifier: GPL-2.0
/*
 * magic_hide.ko -- make magic_mount's VFS state look native.
 *
 * magic_mount attaches real bind/move mounts built from a private tmpfs
 * workspace.  The mounts themselves are indistinguishable in layout (flags are
 * mirrored, nothing is stacked), but four observations still stand out:
 *
 *   1. /proc/<pid>/mountinfo and /proc/<pid>/mounts list the new mountpoints;
 *   2. statfs()/fstatfs() report the tmpfs (or module filesystem) magic, mount
 *      flags and block accounting on a skeleton directory;
 *   3. stat()/statx()/fstat() report the tmpfs or module filesystem st_dev and
 *      f2fs inode numbers on entries the skeleton owns;
 *   4. the module and its probes are listed in /proc/modules,
 *      /sys/kernel/debug/kprobes/list, /sys/module and /proc/kallsyms;
 *   5. every caller gets the same answer, including a process that still has
 *      to use the real partition;
 *   6. getxattr("security.selinux") reports the workspace filesystem's label
 *      instead of the one the covered path had.
 *
 * Point 5 is handled outside the hot hooks: four syscall wrappers are inline
 * hooked only while the observation window is open, to record *who* asked
 * (uid/pid/comm, gated by one atomic read), the module drains that table and
 * answers with an exempt-uid set that the visibility checks consult.  Deciding
 * a per-process policy inside the hot hook would put a second policy lookup on
 * every stat() in the system; this keeps the hot path as it was.
 *
 * Points 1-3 are handled by filtering / rewriting the *completed* result.
 * Every hook is a non-kprobe inline hook placed at the function entry, calling
 * the original prologue through a .text trampoline and then fixing its output:
 *
 *   - show_mountinfo()/show_vfsmnt()/show_vfsstat(): record seq_file->count
 *     before the call and, after the original returns, parse the freshly
 *     emitted line and rewind seq_file->count when its mountpoint belongs to a
 *     magic_mount target.  A directory target only hides the tmpfs skeleton
 *     stacked on it; the stock mount at that mountpoint (an overlayfs over the
 *     product partition, for example) stays listed, because a clean boot shows
 *     it too;
 *   - vfs_statfs()/vfs_getattr(): after a successful call, resolve the mount
 *     root in the anchor table and write the native f_type / dev / statfs
 *     counters into the caller's struct;
 *   - vfs_getxattr(): after a successful call, answer security.selinux from
 *     the native context sampled by userspace before the mount existed;
 *   - /proc/modules, /proc/kallsyms and the debugfs kprobes list are filtered
 *     by swapping the seq_operations show slot in .rodata;
 *   - /sys/module: kernfs_dir_fops.iterate_shared is wrapped so the directory
 *     actor drops our kobject name for the duration of one readdir.
 *
 * The module and its probe points are therefore never visible, and none of the
 * hiding code registers a kprobe or kretprobe.  That keeps it working on
 * kernels with a restricted kprobe table or without CONFIG_KPROBES, and it
 * cannot collide with ftrace/call-site patching on either architecture.
 *
 * Point 6 (getxattr): userspace samples the context of every target before the
 * mount exists and ships the distinct strings with the table, so the answer is
 * just a string copy from the anchor.  That fixes what getfilecon()/ls -Z/
 * stat -c %C report and makes the mount indistinguishable from a stock one to
 * anything that reads the label.  SELinux's own permission checks consume the
 * inode's in-kernel SID, which is neither readable nor writable without the
 * LSM internals; a module cannot change that half.
 *
 * The proc hooks do not depend only on the paths userspace records.  A line is
 * hidden when any of these signatures matches, so the mount table stays clean
 * even when userspace never published a record (the shipped mount core is the
 * Rust library, which does not talk to this module):
 *
 *   - the mountpoint is a private workspace (<base>/mm-<16 hex> or
 *     <base>/workdir) or lies below a recorded target;
 *   - the mountinfo root is a root-manager staging tree (/adb/modules,
 *     /data/adb/modules), which is how module file binds identify themselves;
 *   - the source token is a root-manager name (APatch/KSU/KernelSU/Magisk)
 *     or a staging path.
 *
 * Root and source are matched raw (they contain no escaped spaces), only the
 * mountpoint is unescaped.
 *
 * Cost model
 * ----------
 *  - The hot statfs/getattr/getxattr inline hooks are installed only while at
 *    least one record exists and the policy is not OFF.  Their replacement
 *    starts with one atomic read and, on a miss, just forwards through the
 *    trampoline, so unrelated stat/statfs calls only pay the wrapper check.
 *  - The anchor table is an RCU hash keyed by the mount root dentry (shared by
 *    every mount namespace copy), so a hit costs one hash, a linear probe and
 *    one pointer compare; no locks, no allocations.  Only the fields an
 *    anchor actually carries are written back.
 *  - The seq hooks only run while a proc/debugfs file is read, and their
 *    wrappers bail out as soon as the reader is not subject to the visibility
 *    policy.  mountinfo/mounts stay armed even when no record exists, because
 *    workspace mounts are matched by name.
 *
 * Control is driven from userspace through a private key type (see
 * magic_hide_uapi.h), so no control node exists to be discovered:
 *
 *     add_key("mh_sync", "sync", &page_ptr, 8, -1);
 *
 * 5.10 / 5.15 / 6.1 / 6.6 / 6.12 are handled: the vfs_getattr()/vfs_statfs()
 * signatures and the list show functions are identical on those trees.
 * vfs_getxattr() is the one exception - it gained an idmap argument in 5.12 -
 * so its signature is versioned below.
 */

#define pr_fmt(fmt) "magic_hide: " fmt

#include <linux/atomic.h>
#include <linux/capability.h>
#include <linux/ctype.h>
#include <linux/cred.h>
#include <linux/dcache.h>
#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/hash.h>
#include <linux/highmem.h>
#include <linux/init.h>
#include <linux/kconfig.h>
#include <linux/key-type.h>
#include <linux/key.h>
#include <linux/kernel.h>
#include <linux/list.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/mount.h>
#include <linux/mutex.h>
#include <linux/namei.h>
#include <linux/pagemap.h>
#include <linux/path.h>
#include <linux/ptrace.h>
#include <linux/rcupdate.h>
#include <linux/sched.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/stat.h>
#include <linux/statfs.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/version.h>

#include "hook/inline_hook.h"
#include "hook/patch_memory.h"
#include "infra/symbol_resolver.h"
#include "magic_hide_uapi.h"

/*
 * One slot per published mount.  Modules that add tens of thousands of files
 * bind each of them separately, so the table has to be large enough that the
 * common case never drops a record (a 14-bit table holds 16384 mounts).  The
 * probe chain is bounded: once a table with more records than slots fills up,
 * a miss must stay a handful of instructions instead of degenerating into a
 * full-table scan on every stat() in the system.
 */
#define MH_HOT_BITS 14
#define MH_HOT_SIZE (1u << MH_HOT_BITS)
#define MH_HOT_PROBES 64u

/* Probe identifiers; used by the per-probe entry/return handlers below. */
enum mh_kind {
    MH_K_MOUNTINFO = 0,
    MH_K_VFSMNT,
    MH_K_VFSSTAT,
    MH_K_STATFS,
    MH_K_GETATTR,
    MH_K_MODULES,
    MH_K_KPROBES,
    MH_K_KALLSYMS,
};

struct mh_anchor {
    struct list_head rule; /* g_anchors, RCU walked             */
    struct list_head dead; /* reset scratch list                */
    struct path path; /* mount root dentry, refs held      */
    bool have_path;
    char *name; /* raw mountpoint, no escaping       */
    unsigned int name_len;
    u32 flags;
    u32 id; /* publish order, used by the hit table */
    u32 sid; /* index into the SID pool, or MH_SID_NONE */
    u64 dev;
    u64 f_type;
    u32 m_flags; /* statfs().f_flags of the covered mount */
    struct mh_ustatfs st; /* block accounting of the covered mount */
    struct mh_ukstat ks; /* inode-level fields of the covered path */
};

static LIST_HEAD(g_anchors);
static DEFINE_MUTEX(g_mutex);
/*
 * Hide from every reader, including root.  Android's zygote_next native
 * isolated services keep the init mount namespace and run with root's fsuid,
 * so the old APPS default (hide only for fsuid != 0) left the whole root mount
 * table exposed to them.
 */
static enum mh_mode g_mode = MH_MODE_ALL;

/*
 * Hot lookup table.  Keyed by path->mnt->mnt_root, which is the same dentry
 * for every mount namespace copy of a mount, so app namespaces hit it too.
 */
static struct mh_anchor __rcu *g_hot[MH_HOT_SIZE];
static atomic_t g_hot_count = ATOMIC_INIT(0);
static atomic_t g_hot_type = ATOMIC_INIT(0);
static atomic_t g_hot_dev = ATOMIC_INIT(0);
static atomic_t g_hot_mflags = ATOMIC_INIT(0);
static atomic_t g_hot_stat = ATOMIC_INIT(0);
static atomic_t g_anchor_count = ATOMIC_INIT(0);

/*
 * Superblocks the anchors live on.  A getxattr("security.selinux") on any
 * other filesystem bails out before walking the parent chain, which keeps the
 * xattr hook free outside our own workspace.
 */
#define MH_SB_MAX 8
static struct super_block *g_sbs[MH_SB_MAX];
static int g_nsb;

/* Native SELinux contexts sampled by userspace before the mounts existed. */
static char *g_sid[MH_SID_MAX];
static u32 g_nsid;

/* ------------------------------------------------------------------ */
/* exempt uids (process-level policy)                                  */
/* ------------------------------------------------------------------ */

/*
 * Processes that must keep seeing the real state even while hiding is on, for
 * example a system service that mmaps from a partition magic_mount replaced.
 * The set is published by the module (MH_CMD_POLICY), sorted so the hot check
 * is a binary search, and read under RCU like the anchor table.
 */
#define MH_EXEMPT_MAX 64

struct mh_uidpair {
    u32 uid;
    u32 id;
};

struct mh_uidset {
    struct rcu_head rcu;
    u32 n; /* whole-uid exemptions */
    u32 uid[MH_EXEMPT_MAX];
    u32 np; /* (uid, record) exemptions */
    struct mh_uidpair pair[MH_POLICY_MAX];
};

static struct mh_uidset __rcu *g_exempt;

static bool mh_uid_exempt(u32 uid)
{
    struct mh_uidset *set;
    u32 lo = 0, hi;
    bool hit = false;

    rcu_read_lock();
    set = rcu_dereference(g_exempt);
    if (set && set->n) {
        hi = set->n;
        while (lo < hi) {
            u32 mid = lo + (hi - lo) / 2;

            if (set->uid[mid] == uid) {
                hit = true;
                break;
            }
            if (set->uid[mid] < uid)
                lo = mid + 1;
            else
                hi = mid;
        }
    }
    rcu_read_unlock();
    return hit;
}

/*
 * Per-mount exemption: this caller keeps the native view of one covered mount
 * while every other path stays hidden.  Being a positive match (it is only
 * asked after the hot lookup already resolved an anchor), it does not add a
 * second lookup to unrelated stat calls.
 */
static bool mh_anchor_exempt(u32 id)
{
    struct mh_uidset *set;
    u64 key;
    u32 lo = 0, hi;
    bool hit = false;

    key = ((u64)(u32)current_fsuid().val << 32) | id;
    rcu_read_lock();
    set = rcu_dereference(g_exempt);
    if (set && set->np) {
        hi = set->np;
        while (lo < hi) {
            u32 mid = lo + (hi - lo) / 2;
            u64 k = ((u64)set->pair[mid].uid << 32) | set->pair[mid].id;

            if (k == key) {
                hit = true;
                break;
            }
            if (k < key)
                lo = mid + 1;
            else
                hi = mid;
        }
    }
    rcu_read_unlock();
    return hit;
}

/* Called with g_mutex held. */
static int mh_set_policy(const struct mh_upolicy *in, u32 n)
{
    struct mh_uidset *set, *old;
    u32 i, j, nu = 0, np = 0;

    if (n > MH_POLICY_MAX)
        return -EINVAL;

    set = kzalloc(sizeof(*set), GFP_KERNEL);
    if (!set)
        return -ENOMEM;

    for (i = 0; i < n; i++) {
        if (in[i].id == MH_EXEMPT_ANY) {
            if (nu < MH_EXEMPT_MAX)
                set->uid[nu++] = in[i].uid;
        } else if (np < MH_POLICY_MAX) {
            set->pair[np].uid = in[i].uid;
            set->pair[np].id = in[i].id;
            np++;
        }
    }

    /* insertion sort; both arrays are small and written once per policy */
    for (i = 1; i < nu; i++) {
        u32 v = set->uid[i];

        for (j = i; j > 0 && set->uid[j - 1] > v; j--)
            set->uid[j] = set->uid[j - 1];
        set->uid[j] = v;
    }
    for (i = 1; i < np; i++) {
        struct mh_uidpair v = set->pair[i];

        for (j = i; j > 0; j--) {
            struct mh_uidpair *p = &set->pair[j - 1];

            if (p->uid < v.uid || (p->uid == v.uid && p->id <= v.id))
                break;
            set->pair[j] = *p;
        }
        set->pair[j] = v;
    }

    set->n = nu;
    set->np = np;
    old = rcu_dereference_protected(g_exempt, lockdep_is_held(&g_mutex));
    rcu_assign_pointer(g_exempt, set);
    if (old)
        kfree_rcu(old, rcu);
    return 0;
}

static bool mh_hide_for_current(void)
{
    enum mh_mode mode = READ_ONCE(g_mode);
    u32 uid;

    if (mode == MH_MODE_OFF)
        return false;
    uid = (u32)current_fsuid().val;
    if (mode == MH_MODE_APPS && uid == 0)
        return false;
    return !mh_uid_exempt(uid);
}

/* ------------------------------------------------------------------ */
/* caller observation (inline syscall hooks, no kprobe)                 */
/* ------------------------------------------------------------------ */

/*
 * The hooks below answer "what should this call return".  They cannot answer
 * "who is asking" without deciding inside the hot path, so caller identity
 * comes from four syscall wrappers (statx/newfstatat/statfs/fstatfs) whose
 * addresses userspace resolves from kallsyms (the wrappers are not reachable
 * by symbol name on arm64) and passes as module parameters or over the key
 * channel.  They are inline hooked only during the boot window and torn down
 * as soon as userspace has drained the table, so no kprobe is involved.
 *
 * The module drains that table through MH_CMD_EVENTS and answers with
 * MH_CMD_POLICY, so the exemption list is decided in userspace with the actual
 * process list in hand, not guessed inside the kernel.
 */
#define MH_HAVE_FTRACE 1

MODULE_INFO(mh_ftrace_cfg, "dft=" __stringify(IS_ENABLED(CONFIG_DYNAMIC_FTRACE)) " ft=" __stringify(
                               IS_ENABLED(CONFIG_FUNCTION_TRACER)));

#if MH_HAVE_FTRACE

static unsigned long g_ft_ip[4];
module_param_named(addr_statx, g_ft_ip[0], ulong, 0);
module_param_named(addr_newfstatat, g_ft_ip[1], ulong, 0);
module_param_named(addr_statfs, g_ft_ip[2], ulong, 0);
module_param_named(addr_fstatfs, g_ft_ip[3], ulong, 0);

struct mh_ev_slot {
    u32 uid;
    u32 pid;
    u32 op;
    atomic_t count;
    char comm[MH_COMM_LEN];
};

static struct mh_ev_slot g_ev[MH_EV_MAX];
static atomic_t g_ev_on = ATOMIC_INIT(0);
static atomic_t g_ft_calls = ATOMIC_INIT(0);
static atomic_t g_ft_matched = ATOMIC_INIT(0);
static bool g_ft_filtered;
static bool g_ft_armed;

KSU_INLINE_TRAMP_DEFINE(mh_ev_tramp_statx);
KSU_INLINE_TRAMP_DEFINE(mh_ev_tramp_newfstatat);
KSU_INLINE_TRAMP_DEFINE(mh_ev_tramp_statfs);
KSU_INLINE_TRAMP_DEFINE(mh_ev_tramp_fstatfs);
static const void *g_ev_tramp[4] = {
    mh_ev_tramp_statx,
    mh_ev_tramp_newfstatat,
    mh_ev_tramp_statfs,
    mh_ev_tramp_fstatfs,
};
static const char *const g_ev_tags[4] = {
    "sys_statx",
    "sys_newfstatat",
    "sys_statfs",
    "sys_fstatfs",
};
static struct ksu_inline_hook g_ev_hook[4];
static bool g_ev_live[4];

/*
 * Called once per published mount table (MH_CMD_RESET), not on every
 * enable/disable.  Re-arming the probes must not touch the totals: the report
 * path re-sends the addresses and re-enables, and a reset there made a boot
 * with 28 recorded callers report "matched=false calls=0".
 */
static void mh_ev_reset(void)
{
    atomic_set(&g_ft_calls, 0);
    atomic_set(&g_ft_matched, 0);
}

static void mh_ft_hit(u32 op)
{
    u32 uid = (u32)current_fsuid().val;
    struct mh_ev_slot *s = &g_ev[(uid * 2654435761u) % MH_EV_MAX];

    atomic_set(&g_ft_matched, 1);

    /*
	 * uid 0 is a valid key, so "empty" is count == 0, not uid == 0.  A slot
	 * cleared by a dump is re-initialised on its next hit.
	 */
    if (READ_ONCE(s->uid) != uid || !atomic_read(&s->count)) {
        WRITE_ONCE(s->pid, 0);
        atomic_set(&s->count, 0);
        memset(s->comm, 0, sizeof(s->comm));
        strscpy(s->comm, current->comm, sizeof(s->comm));
        WRITE_ONCE(s->uid, uid);
    }
    WRITE_ONCE(s->pid, current->pid);
    WRITE_ONCE(s->op, op);
    atomic_inc(&s->count);
}

typedef long (*mh_syswrap_fn)(const struct pt_regs *);

static inline long __nocfi mh_call_syswrap(u32 op, const struct pt_regs *regs)
{
    return ((mh_syswrap_fn)(unsigned long)g_ev_tramp[op])(regs);
}

static void mh_obs_hit(u32 op)
{
    if (!atomic_read(&g_ev_on))
        return;
    atomic_inc(&g_ft_calls);
    mh_ft_hit(op);
}

static long mh_obs_statx(const struct pt_regs *regs)
{
    mh_obs_hit(0);
    return mh_call_syswrap(0, regs);
}

static long mh_obs_newfstatat(const struct pt_regs *regs)
{
    mh_obs_hit(1);
    return mh_call_syswrap(1, regs);
}

static long mh_obs_statfs(const struct pt_regs *regs)
{
    mh_obs_hit(2);
    return mh_call_syswrap(2, regs);
}

static long mh_obs_fstatfs(const struct pt_regs *regs)
{
    mh_obs_hit(3);
    return mh_call_syswrap(3, regs);
}

static void *mh_obs_replace(u32 op)
{
    switch (op) {
    case 0:
        return (void *)mh_obs_statx;
    case 1:
        return (void *)mh_obs_newfstatat;
    case 2:
        return (void *)mh_obs_statfs;
    case 3:
        return (void *)mh_obs_fstatfs;
    default:
        return NULL;
    }
}

static bool mh_ft_have_params(void)
{
    return g_ft_ip[0] || g_ft_ip[1] || g_ft_ip[2] || g_ft_ip[3];
}

static void mh_ft_register(void)
{
    u32 i;
    int armed = 0, rc;

    if (g_ft_armed)
        return;
    for (i = 0; i < 4; i++) {
        void *replace = mh_obs_replace(i);

        g_ev_live[i] = false;
        if (!g_ft_ip[i] || !replace)
            continue;
        rc = ksu_inline_hook_install(&g_ev_hook[i], g_ft_ip[i], replace, g_ev_tramp[i], g_ev_tags[i]);
        if (rc)
            pr_debug("cannot hook syscall %u: %d\n", i, rc);
        else {
            g_ev_live[i] = true;
            armed++;
        }
    }
    if (!armed)
        return;
    g_ft_filtered = true;
    g_ft_armed = true;
}

/* Drops every entry hook once the boot window is over. */
static void mh_ft_unregister(void)
{
    u32 i;

    atomic_set(&g_ev_on, 0);
    if (!g_ft_armed)
        return;
    for (i = 0; i < 4; i++) {
        if (g_ev_live[i]) {
            ksu_inline_hook_remove(&g_ev_hook[i], g_ev_tags[i]);
            g_ev_live[i] = false;
        }
    }
    g_ft_filtered = false;
    g_ft_armed = false;
}

/*
 * Addresses normally arrive as module parameters, but a load through a wrapper
 * that drops the argument string leaves them zero and the observer silently
 * dead.  Userspace already knows the values (it read kallsyms), so it can hand
 * them over the key channel at any time instead.
 */
static int mh_set_addrs(const mh_u64 *in, mh_u32 n)
{
    mh_u64 ips[4] = { 0 };
    u32 i;

    if (n < 1 || n > 4)
        return -EINVAL;
    for (i = 0; i < n; i++)
        ips[i] = in[i];

    /*
	 * The module re-sends the same four addresses whenever it re-arms the
	 * observer.  Tearing the probes down for an identical set would close and
	 * reopen the drain window for no reason.
	 */
    if (n == 4 && mh_ft_have_params()) {
        for (i = 0; i < 4; i++)
            if (g_ft_ip[i] != (unsigned long)ips[i])
                break;
        if (i == 4)
            return 0;
    }

    mh_ft_unregister();
    for (i = 0; i < 4; i++)
        g_ft_ip[i] = (unsigned long)ips[i];

    return (g_ft_ip[0] || g_ft_ip[1] || g_ft_ip[2] || g_ft_ip[3]) ? 0 : -EINVAL;
}

static u32 mh_events_dump(struct mh_upayload *pl, bool on)
{
    struct mh_uevent *out = (struct mh_uevent *)pl->buf;
    u32 i, n = 0;

    if (on) {
        mh_ft_register();
        atomic_set(&g_ev_on, 1);
    } else {
        mh_ft_unregister();
    }

    for (i = 0; i < MH_EV_MAX; i++) {
        struct mh_ev_slot *s = &g_ev[i];
        int cnt = atomic_read(&s->count);

        if (!cnt)
            continue;
        out[n].uid = READ_ONCE(s->uid);
        out[n].pid = READ_ONCE(s->pid);
        out[n].op = READ_ONCE(s->op);
        out[n].count = (u32)cnt;
        memcpy(out[n].comm, s->comm, MH_COMM_LEN);
        atomic_set(&s->count, 0);
        n++;
    }

    /*
	 * Diagnostics for the module: bit0 armed, bit1 filter installed, bit2
	 * addresses received, bit3 this call was the enabling one, bit4 at least
	 * one callback matched an address, bit5 the inline observer exists here.
	 * reserved carries the number of callbacks entered, which separates
	 * "never called" from "called with unexpected ip".
	 */
    pl->hdr.mode = (g_ft_armed ? 1u : 0u) | (g_ft_filtered ? 2u : 0u) | (mh_ft_have_params() ? 4u : 0u) |
                   (on ? 8u : 0u) | (atomic_read(&g_ft_matched) ? 16u : 0u) | (MH_HAVE_FTRACE ? 32u : 0u);
    pl->hdr.reserved = (u32)atomic_read(&g_ft_calls);
    return n;
}

#endif /* MH_HAVE_FTRACE */

/*
 * Who touched a covered mount.  Unlike the syscall observer above, this needs no
 * probes of its own: it is incremented in the hot path only after a lookup has
 * already matched a published record, so it answers "who looked at the thing we
 * are hiding" instead of "who called stat".  The table is a fixed 32 buckets of
 * (uid, record id), which fits in one page together with its header.
 */
static DEFINE_SPINLOCK(g_hit_mu);
static atomic_t g_hit_on = ATOMIC_INIT(0);
static struct mh_uhit g_hits[MH_HIT_MAX];

static void mh_hit_clear(void)
{
    unsigned long flags;

    spin_lock_irqsave(&g_hit_mu, flags);
    memset(g_hits, 0, sizeof(g_hits));
    spin_unlock_irqrestore(&g_hit_mu, flags);
}

static void mh_hit_record(u32 id)
{
    u32 uid = (u32)__kuid_val(current_fsuid());
    unsigned long flags;
    int i, slot = -1;

    if (!atomic_read(&g_hit_on))
        return;

    spin_lock_irqsave(&g_hit_mu, flags);
    for (i = 0; i < MH_HIT_MAX; i++) {
        if (!g_hits[i].count) {
            if (slot < 0)
                slot = i;
            continue;
        }
        if (g_hits[i].uid == uid && g_hits[i].id == id) {
            g_hits[i].count++;
            spin_unlock_irqrestore(&g_hit_mu, flags);
            return;
        }
    }
    if (slot < 0) {
        /* Full: evict the least seen bucket so a noisy caller cannot
		 * crowd out the rare one we care about. */
        u64 min = ~0ull;

        for (i = 0; i < MH_HIT_MAX; i++) {
            if (g_hits[i].count < min) {
                min = g_hits[i].count;
                slot = i;
            }
        }
    }
    g_hits[slot].uid = uid;
    g_hits[slot].id = id;
    g_hits[slot].count = 1;
    memcpy(g_hits[slot].comm, current->comm, MH_COMM_LEN);
    g_hits[slot].comm[MH_COMM_LEN - 1] = 0;
    spin_unlock_irqrestore(&g_hit_mu, flags);
}

static u32 mh_hits_dump(struct mh_upayload *pl, bool on)
{
    struct mh_uhit *out = (struct mh_uhit *)pl->buf;
    unsigned long flags;
    u32 i, n = 0;

    atomic_set(&g_hit_on, on ? 1 : 0);

    spin_lock_irqsave(&g_hit_mu, flags);
    for (i = 0; i < MH_HIT_MAX; i++) {
        if (!g_hits[i].count)
            continue;
        out[n++] = g_hits[i];
        memset(&g_hits[i], 0, sizeof(g_hits[i]));
    }
    spin_unlock_irqrestore(&g_hit_mu, flags);
    return n;
}

/* ------------------------------------------------------------------ */
/* anchor table                                                        */
/* ------------------------------------------------------------------ */

static unsigned int mh_slot(const struct dentry *d, unsigned int probe)
{
    return ((unsigned int)hash_ptr((void *)d, MH_HOT_BITS) + probe) & (MH_HOT_SIZE - 1);
}

/* Must be called with rcu_read_lock() held. */
static struct mh_anchor *mh_hot_lookup_dentry(const struct dentry *key)
{
    unsigned int i;

    if (!key || !atomic_read(&g_hot_count))
        return NULL;

    for (i = 0; i < MH_HOT_PROBES; i++) {
        struct mh_anchor *a = rcu_dereference(g_hot[mh_slot(key, i)]);

        if (!a)
            return NULL;
        if (a->path.dentry == key)
            return a;
    }
    return NULL;
}

/* Must be called with rcu_read_lock() held. */
static struct mh_anchor *mh_hot_lookup(const struct vfsmount *mnt)
{
    return mh_hot_lookup_dentry(READ_ONCE(mnt->mnt_root));
}

/* Called with g_mutex held. */
static int mh_hot_insert(struct mh_anchor *a)
{
    unsigned int i;

    for (i = 0; i < MH_HOT_PROBES; i++) {
        unsigned int s = mh_slot(a->path.dentry, i);

        if (!rcu_dereference_protected(g_hot[s], 1)) {
            rcu_assign_pointer(g_hot[s], a);
            atomic_inc(&g_hot_count);
            if (a->flags & MH_REC_F_TYPE)
                atomic_inc(&g_hot_type);
            if (a->flags & MH_REC_F_DEV)
                atomic_inc(&g_hot_dev);
            if (a->flags & MH_REC_F_MFLAGS)
                atomic_inc(&g_hot_mflags);
            if (a->flags & MH_REC_F_STAT)
                atomic_inc(&g_hot_stat);
            return 0;
        }
    }
    return -ENOSPC;
}

static void mh_hot_register(void);

/* Called with g_mutex held. */
static void mh_sb_remember(struct super_block *sb)
{
    int i;

    if (!sb)
        return;
    for (i = 0; i < g_nsb; i++)
        if (g_sbs[i] == sb)
            return;
    if (g_nsb < MH_SB_MAX)
        WRITE_ONCE(g_sbs[g_nsb++], sb);
}

static bool mh_sb_known(const struct super_block *sb)
{
    int i;

    if (!sb)
        return false;
    for (i = 0; i < READ_ONCE(g_nsb); i++)
        if (READ_ONCE(g_sbs[i]) == sb)
            return true;
    return false;
}

static void mh_sid_clear(void)
{
    u32 i;

    for (i = 0; i < g_nsid; i++) {
        kfree(g_sid[i]);
        g_sid[i] = NULL;
    }
    WRITE_ONCE(g_nsid, 0);
}

/*
 * `n` NUL-terminated contexts packed into buf.  Called from ->preparse() with
 * g_mutex held; the xattr probe is not registered yet at that point, so no
 * reader can race the free.
 */
static int mh_sid_set(const char *buf, u32 n, u32 size)
{
    u32 i, off = 0;

    if (n > MH_SID_MAX)
        return -EINVAL;
    mh_sid_clear();
    for (i = 0; i < n; i++) {
        size_t left = (size > off) ? size - off : 0;
        const char *s = buf + off;
        size_t len;

        if (!left)
            goto bad;
        len = strnlen(s, left);
        if (len >= left || len >= MH_SID_LEN)
            goto bad;
        g_sid[i] = kstrndup(s, len, GFP_KERNEL);
        if (!g_sid[i])
            goto bad;
        WRITE_ONCE(g_nsid, i + 1);
        off += len + 1;
    }
    return 0;
bad:
    mh_sid_clear();
    return -EINVAL;
}

/* Called with g_mutex held. */
static void mh_hot_clear(void)
{
    unsigned int i;

    for (i = 0; i < MH_HOT_SIZE; i++)
        rcu_assign_pointer(g_hot[i], NULL);
    atomic_set(&g_hot_count, 0);
    atomic_set(&g_hot_type, 0);
    atomic_set(&g_hot_dev, 0);
    atomic_set(&g_hot_mflags, 0);
    atomic_set(&g_hot_stat, 0);
}

/* One parsed /proc mount line: what it points at and what it is made of. */
struct mh_line {
    char point[MH_PATH_MAX];
    const char *fstype;
    size_t fstype_len;
    const char *root;
    size_t root_len;
    const char *source;
    size_t source_len;
    bool have_point;
};

/*
 * The recorded name that covers `path`.  A mountpoint is hidden when it
 * equals a recorded target or lies below one: magic_mount replaces whole
 * directories, so any sub-mount attached inside a replaced directory belongs
 * to the same workspace.
 */
static struct mh_anchor *mh_name_match(const char *path, size_t len)
{
    struct mh_anchor *a, *best = NULL;

    if (!len)
        return NULL;

    list_for_each_entry_rcu (a, &g_anchors, rule) {
        if (a->name_len > len || memcmp(a->name, path, a->name_len))
            continue;
        if (!(a->name_len == len || path[a->name_len] == '/'))
            continue;
        /*
		 * The longest match wins: a module file record has to hide its own
		 * bind even though the directory record above it also matches.
		 */
        if (!best || a->name_len > best->name_len)
            best = a;
    }
    return best;
}

/*
 * Does `a` hide this proc line?  A file record describes a bind of a module
 * file, which has no stock counterpart, so the line goes away.  A directory
 * record instead sits on an existing mountpoint: magic_mount stacks a tmpfs
 * skeleton there while the stock mount beneath it (overlayfs on
 * /product/overlay, for example) is part of a clean boot.  Hiding that stock
 * line would make the mount table differ from stock, so only the tmpfs line
 * is dropped.
 */
static bool mh_record_hides(const struct mh_anchor *a, const struct mh_line *l)
{
    /* A mount attached below a target is one of our mirrors or binds. */
    if (a->name_len != strlen(l->point))
        return true;
    if (!a->have_path || !d_is_dir(a->path.dentry))
        return true;
    if (!l->fstype || !l->fstype_len)
        return true;
    return l->fstype_len == 5 && !memcmp(l->fstype, "tmpfs", 5);
}

static void mh_anchor_free(struct mh_anchor *a)
{
    if (a->have_path)
        path_put(&a->path);
    kfree(a->name);
    kfree(a);
}

/*
 * Drop every published record.  Runs from ->preparse(), i.e. process context,
 * so synchronize_rcu() and path_put() may sleep here.
 */
static void mh_records_reset(void)
{
    struct mh_anchor *a, *tmp;
    LIST_HEAD(dead_list);

    mutex_lock(&g_mutex);
    list_for_each_entry_safe (a, tmp, &g_anchors, rule) {
        list_del_rcu(&a->rule);
        list_add_tail(&a->dead, &dead_list);
    }
    mh_hot_clear();
    g_nsb = 0;
    mh_sid_clear();
    atomic_set(&g_anchor_count, 0);
    mutex_unlock(&g_mutex);

    /* Record ids restart at 0, so stale hit buckets would point at the
	 * wrong path after a republish. */
    mh_hit_clear();
    mh_ev_reset();

    synchronize_rcu();

    list_for_each_entry_safe (a, tmp, &dead_list, dead) {
        list_del(&a->dead);
        mh_anchor_free(a);
    }
}

/*
 * Rebind the published identity to the mounts that exist right now.
 *
 * The hot table is keyed by the root dentry of each covered mount, which is
 * what makes a lookup a single hash probe.  A dentry is only valid for one
 * mount instance though: if anything mounts over a target again (a root
 * manager remounting a partition, a module installed later, a bind redone),
 * the new mount has a fresh root dentry and every published record silently
 * stops matching.  Re-resolving the recorded paths repairs that without
 * touching the sampled identity (dev, f_type, inode), so a late mount is
 * handled the same way as one that existed at publish time.
 *
 * Runs from ->preparse(), i.e. process context, so kern_path() may sleep.
 */
static int mh_records_refresh(void)
{
    struct mh_anchor *a;
    int ret = 0;

    mutex_lock(&g_mutex);
    mh_hot_clear();
    list_for_each_entry (a, &g_anchors, rule) {
        struct path p;

        /* procfs-only record: there is no mount to bind to. */
        if (!a->flags)
            continue;
        /* Path gone: keep the old dentry so nothing regresses. */
        if (kern_path(a->name, LOOKUP_FOLLOW, &p)) {
            pr_debug("magic_hide: cannot re-resolve %s\n", a->name);
            if (a->have_path && mh_hot_insert(a) < 0)
                ret = -ENOSPC;
            continue;
        }
        if (a->have_path)
            path_put(&a->path);
        a->path = p;
        a->have_path = true;
        if (mh_hot_insert(a) < 0) {
            path_put(&a->path);
            a->have_path = false;
            ret = -ENOSPC;
        }
    }
    mutex_unlock(&g_mutex);

    mh_hot_register();
    return ret;
}

static int mh_records_add(const char *name, unsigned int len, u32 flags, u64 dev, u64 f_type, u32 m_flags,
                          const struct mh_ustatfs *st, const struct mh_ukstat *ks, u32 sid)
{
    struct mh_anchor *a;

    if (!len || len >= MH_PATH_MAX || name[0] != '/')
        return -EINVAL;

    a = kzalloc(sizeof(*a), GFP_KERNEL);
    if (!a)
        return -ENOMEM;
    INIT_LIST_HEAD(&a->rule);
    INIT_LIST_HEAD(&a->dead);
    a->name = kstrndup(name, len, GFP_KERNEL);
    if (!a->name) {
        kfree(a);
        return -ENOMEM;
    }
    a->name_len = len;
    a->flags = flags & (MH_REC_F_TYPE | MH_REC_F_DEV | MH_REC_F_MFLAGS | MH_REC_F_STAT | MH_REC_F_INO | MH_REC_F_DSIZE);
    a->dev = dev;
    a->f_type = f_type;
    a->m_flags = m_flags;
    if (st)
        a->st = *st;
    if (ks)
        a->ks = *ks;
    a->sid = sid < READ_ONCE(g_nsid) ? sid : MH_SID_NONE;
    if (kern_path(a->name, LOOKUP_FOLLOW, &a->path) == 0)
        a->have_path = true;

    mutex_lock(&g_mutex);
    mh_sb_remember(a->have_path ? a->path.dentry->d_sb : NULL);
    if (!a->have_path || !a->flags || mh_hot_insert(a) < 0)
        a->flags = 0; /* procfs hiding only */
    a->id = (u32)atomic_read(&g_anchor_count);
    list_add_tail_rcu(&a->rule, &g_anchors);
    atomic_inc(&g_anchor_count);
    mutex_unlock(&g_mutex);
    return 0;
}

/* ------------------------------------------------------------------ */
/* procfs record parsing                                               */
/* ------------------------------------------------------------------ */

static bool mh_copy_unescaped(const char *src, size_t n, char *dst, size_t dstsz)
{
    size_t i = 0, o = 0;

    while (i < n) {
        char c = src[i];

        if (c == '\\' && i + 3 < n && src[i + 1] >= '0' && src[i + 1] <= '7' && src[i + 2] >= '0' &&
            src[i + 2] <= '7' && src[i + 3] >= '0' && src[i + 3] <= '7') {
            c = (char)((src[i + 1] - '0') * 64 + (src[i + 2] - '0') * 8 + (src[i + 3] - '0'));
            i += 4;
        } else {
            i++;
        }
        if (o + 1 >= dstsz)
            return false;
        dst[o++] = c;
    }
    if (!o)
        return false;
    dst[o] = '\0';
    return true;
}

/*
 * Embedded spaces/tabs/newlines/backslashes are octal escaped by seq_escape(),
 * so a line can be split on single spaces; only the mountpoint is unescaped.
 */
static bool mh_next_token(const char *buf, size_t len, size_t *pos, const char **tok, size_t *toklen)
{
    size_t i = *pos;

    while (i < len && buf[i] == ' ')
        i++;
    if (i >= len || buf[i] == '\n') {
        *pos = i;
        return false;
    }

    *tok = buf + i;
    while (i < len && buf[i] != ' ' && buf[i] != '\n')
        i++;
    *toklen = (size_t)(buf + i - *tok);
    *pos = i;
    return true;
}

/* "id parent dev root mountpoint opts... - fstype source superopts" */
static bool mh_parse_mountinfo(const char *buf, size_t len, struct mh_line *l)
{
    size_t pos = 0, tlen;
    const char *tok;
    unsigned int field = 0;
    unsigned int tail = 0;

    memset(l, 0, sizeof(*l));
    while (mh_next_token(buf, len, &pos, &tok, &tlen)) {
        if (tail) {
            /* The fstype comes first, the source token second. */
            if (tail == 1) {
                l->fstype = tok;
                l->fstype_len = tlen;
            } else if (tail == 2) {
                l->source = tok;
                l->source_len = tlen;
            }
            tail++;
            continue;
        }
        if (tlen == 1 && tok[0] == '-') {
            tail = 1; /* next token is the fstype */
            continue;
        }
        if (field == 3) {
            l->root = tok;
            l->root_len = tlen;
        } else if (field == 4) {
            l->have_point = mh_copy_unescaped(tok, tlen, l->point, sizeof(l->point));
        }
        field++;
    }
    return l->have_point;
}

/* "source mountpoint fstype opts 0 0" */
static bool mh_parse_vfsmnt(const char *buf, size_t len, struct mh_line *l)
{
    size_t pos = 0, tlen;
    const char *tok;
    unsigned int field = 0;

    memset(l, 0, sizeof(*l));
    while (mh_next_token(buf, len, &pos, &tok, &tlen)) {
        if (field == 0) {
            l->source = tok;
            l->source_len = tlen;
        } else if (field == 1) {
            l->have_point = mh_copy_unescaped(tok, tlen, l->point, sizeof(l->point));
        } else if (field == 2) {
            l->fstype = tok;
            l->fstype_len = tlen;
        }
        field++;
    }
    return l->have_point;
}

/*
 * /proc/<pid>/mountstats lines are prose, not the mountinfo column layout:
 *
 *   device <dev> mounted on <point> with fstype <type> <opts> <numbers>
 *
 * So take the token after "device" as the source and the token after the
 * "mounted on" pair as the mountpoint.  The device name itself may contain
 * spaces, which is why the columns are not simply counted.
 */
static bool mh_parse_vfsstat(const char *buf, size_t len, struct mh_line *l)
{
    size_t pos = 0, tlen;
    const char *tok;
    bool want_dev = false, want_fstype = false;
    unsigned int state = 0; /* 0 idle, 1 after "mounted", 2 after "on" */

    memset(l, 0, sizeof(*l));
    while (mh_next_token(buf, len, &pos, &tok, &tlen)) {
        if (state == 2) {
            l->have_point = mh_copy_unescaped(tok, tlen, l->point, sizeof(l->point));
            state = 0;
            continue;
        }
        if (state == 1) {
            if (tlen == 2 && !memcmp(tok, "on", 2)) {
                state = 2;
                continue;
            }
            state = 0;
        }
        if (want_dev) {
            l->source = tok;
            l->source_len = tlen;
            want_dev = false;
            continue;
        }
        if (want_fstype) {
            l->fstype = tok;
            l->fstype_len = tlen;
            want_fstype = false;
            continue;
        }
        if (tlen == 6 && !memcmp(tok, "device", 6)) {
            want_dev = true;
            continue;
        }
        if (tlen == 6 && !memcmp(tok, "fstype", 6)) {
            want_fstype = true;
            continue;
        }
        if (tlen == 7 && !memcmp(tok, "mounted", 7))
            state = 1;
    }
    return l->have_point;
}

/* Root-manager staging trees that module file binds are rooted in. */
static bool mh_staging_path(const char *s, size_t n)
{
    static const char *const prefixes[] = {
        "/adb/modules",
        "/data/adb/modules",
    };
    unsigned int i;

    for (i = 0; i < ARRAY_SIZE(prefixes); i++) {
        size_t pl = strlen(prefixes[i]);

        if (n < pl || memcmp(s, prefixes[i], pl))
            continue;
        if (n == pl || s[pl] == '/')
            return true;
    }
    return false;
}

/* The tmpfs source string a root manager passes to its mount helper. */
static bool mh_source_token(const char *s, size_t n)
{
    static const char *const names[] = {
        "APatch", "KSU", "KernelSU", "Magisk", "magisk", "magic_mount", "MagicMount",
    };
    unsigned int i;

    for (i = 0; i < ARRAY_SIZE(names); i++)
        if (n == strlen(names[i]) && !memcmp(s, names[i], n))
            return true;
    return false;
}

static bool mh_is_hex(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

/*
 * The C core mounts its private tmpfs workspace at <base>/mm-<16 hex>; the
 * Rust core used by the shipped Lua module mounts <base>/workdir.  Both bases
 * are /debug_ramdisk, /sbin or /tmp.  The workspace is detached and removed on
 * success, but a concurrent reader or an interrupted run can still expose the
 * workspace (and every sub-mount inside it), so those names are hidden by
 * pattern instead of through a userspace record.
 */
static bool mh_ws_path_n(const char *path, size_t n)
{
    static const char *const bases[] = {
        "/debug_ramdisk/mm-",
        "/sbin/mm-",
        "/tmp/mm-",
    };
    static const char *const dirs[] = {
        "/debug_ramdisk/workdir",         "/sbin/workdir",         "/tmp/workdir",
        "/data/adb/ksu/magic_mount_work", "/data/adb/ksu/workdir",
    };
    unsigned int i;

    for (i = 0; i < ARRAY_SIZE(dirs); i++) {
        size_t dl = strlen(dirs[i]);

        if (n < dl || memcmp(path, dirs[i], dl))
            continue;
        if (n == dl || path[dl] == '/')
            return true;
    }

    for (i = 0; i < ARRAY_SIZE(bases); i++) {
        size_t bl = strlen(bases[i]);
        const char *p;
        unsigned int j;

        if (n < bl || memcmp(path, bases[i], bl))
            continue;
        p = path + bl;
        if (n < bl + 16)
            continue;
        for (j = 0; j < 16; j++)
            if (!mh_is_hex(p[j]))
                break;
        if (j != 16)
            continue;
        if (bl + 16 == n || p[16] == '/')
            return true;
    }
    return false;
}

/*
 * Rebuild the mount-root string mountinfo prints: "/" followed by the path
 * from the superblock root to the mount root.  /proc/mounts has no such
 * column, but its hook receives the mount object.  Returns 0 when the walk
 * does not reach the superblock root or the path does not fit.
 */
static size_t mh_mount_root(struct vfsmount *mnt, char *buf, size_t buflen)
{
    struct dentry *d, *root;
    size_t len = 0;
    unsigned int depth = 32;

    if (!mnt || !mnt->mnt_root || !mnt->mnt_sb || !mnt->mnt_sb->s_root)
        return 0;
    d = mnt->mnt_root;
    root = mnt->mnt_sb->s_root;
    while (d != root) {
        size_t nl;

        if (!depth-- || IS_ROOT(d))
            return 0;
        nl = d->d_name.len;
        if (len + nl + 1 >= buflen)
            return 0;
        /* Prepend "/name": the walk runs leaf -> superblock root. */
        memmove(buf + nl + 1, buf, len);
        buf[0] = '/';
        memcpy(buf + 1, d->d_name.name, nl);
        len += nl + 1;
        d = READ_ONCE(d->d_parent);
    }
    if (!len) {
        buf[0] = '/';
        len = 1;
    }
    return len;
}

#define MH_ROOT_BUF 256

static bool mh_line_hidden(enum mh_kind kind, const char *buf, size_t len, struct vfsmount *mnt)
{
    struct mh_line l;
    char rootbuf[MH_ROOT_BUF];
    bool ok;

    switch (kind) {
    case MH_K_MOUNTINFO:
        ok = mh_parse_mountinfo(buf, len, &l);
        break;
    case MH_K_VFSSTAT:
        ok = mh_parse_vfsstat(buf, len, &l);
        break;
    default:
        ok = mh_parse_vfsmnt(buf, len, &l);
        break;
    }
    if (!ok)
        return false;

    /*
	 * /proc/mounts and /proc/mountstats have no root column, while
	 * mountinfo does and one of the signatures below keys on it.  Without it
	 * the same mount would be hidden from one file and listed by the other,
	 * which is exactly the cross-view difference a detector looks for.  Both
	 * show functions are handed the mount, so the string mountinfo prints can
	 * be rebuilt here.
	 */
    if (kind == MH_K_VFSMNT || kind == MH_K_VFSSTAT) {
        size_t rl = mh_mount_root(mnt, rootbuf, sizeof(rootbuf));

        if (rl) {
            l.root = rootbuf;
            l.root_len = rl;
        }
    }

    if (mh_ws_path_n(l.point, strlen(l.point)))
        return true;
    if (atomic_read(&g_anchor_count)) {
        struct mh_anchor *a;
        bool hide;

        rcu_read_lock();
        a = mh_name_match(l.point, strlen(l.point));
        hide = a && mh_record_hides(a, &l) && !mh_anchor_exempt(a->id);
        rcu_read_unlock();
        if (hide)
            return true;
    }
    if (l.source && (mh_source_token(l.source, l.source_len) || mh_staging_path(l.source, l.source_len)))
        return true;
    /*
	 * Module file binds show up with the root-manager staging tree as both
	 * the mountinfo root and the mountstats device, so check the root for
	 * the workspace pattern too: a moved skeleton can carry a root below a
	 * private workspace.
	 */
    if (l.root && (mh_staging_path(l.root, l.root_len) || mh_ws_path_n(l.root, l.root_len)))
        return true;
    return false;
}

/* "vfs_getattr+0x0" style token: one of the entry points probed here. */
static bool mh_probe_self_line(const char *s, size_t n)
{
    static const char *const syms[] = {
        "vfs_getattr",
        "vfs_statfs",
        "show_mountinfo",
        "show_vfsmnt",
        "show_vfsstat",
        "m_show",
        "show_kprobe_addr",
        "s_show",
        "kernfs_fop_readdir",
        "proc_tgid_io_accounting",
        "proc_tid_io_accounting",
        "security_compute_av",
        "security_compute_av_user",
        "security_compute_xperms_decision",
        "input_handle_event",
        "sys_reboot",
        "__arm64_sys_reboot",
        "__x64_sys_reboot",
    };
    unsigned int i;

    for (i = 0; i < ARRAY_SIZE(syms); i++) {
        size_t sl = strlen(syms[i]), j;

        for (j = 0; j + sl + 3 <= n; j++) {
            if (memcmp(s + j, syms[i], sl))
                continue;
            if (j > 0 && (isalnum(s[j - 1]) || s[j - 1] == '_'))
                continue;
            if (s[j + sl] != '+' || s[j + sl + 1] != '0' || s[j + sl + 2] != 'x')
                continue;
            return true;
        }
    }
    return false;
}

/*
 * Hide show_kprobe_addr() lines belonging to this module.  The whole bucket is
 * emitted by a single call, so matching lines are compacted out one by one
 * instead of truncating everything the call appended.
 */
static void mh_filter_lines(struct seq_file *m, size_t start, size_t end)
{
    size_t r = start, w = start;

    while (r < end) {
        size_t e = r;
        bool keep;

        while (e < end && m->buf[e] != '\n')
            e++;
        if (e < end)
            e++; /* include the newline */
        keep = !mh_probe_self_line(m->buf + r, e - r);
        if (keep) {
            if (w != r)
                memmove(m->buf + w, m->buf + r, e - r);
            w += e - r;
        }
        r = e;
    }
    m->count = w;
}

/* ------------------------------------------------------------------ */
/* inline hooks: proc/debugfs views and module identity                 */
/* ------------------------------------------------------------------ */

/* Substring test for a fixed token, used by the kallsyms filter. */
static bool mh_has_token(const char *s, size_t n, const char *tok)
{
    size_t tl = strlen(tok), i;

    if (n < tl)
        return false;
    for (i = 0; i + tl <= n; i++)
        if (!memcmp(s + i, tok, tl))
            return true;
    return false;
}

/* Name of the root-solution module we must keep out of /sys/module. */
static bool mh_is_self_name(const char *name, size_t len)
{
    if (len == 10 && !memcmp(name, "magic_hide", 10))
        return true;
#ifdef MODULE
    if (THIS_MODULE && len == strlen(THIS_MODULE->name) && !memcmp(name, THIS_MODULE->name, len))
        return true;
#endif
    return false;
}

/* `/proc/kallsyms` tags module symbols as "[name]". */
static bool mh_is_self_tag(const char *s, size_t n)
{
    static const char tag[] = "[magic_hide]";

    if (mh_has_token(s, n, tag))
        return true;
#ifdef MODULE
    if (THIS_MODULE) {
        char self[64];
        size_t len = strlen(THIS_MODULE->name);

        if (len + 3 <= sizeof(self)) {
            self[0] = '[';
            memcpy(self + 1, THIS_MODULE->name, len);
            self[len + 1] = ']';
            self[len + 2] = '\0';
            if (mh_has_token(s, n, self))
                return true;
        }
    }
#endif
    return false;
}

typedef int (*mh_show_mnt_fn)(struct seq_file *, struct vfsmount *);
typedef int (*mh_show_fn)(struct seq_file *, void *);
typedef int (*mh_readdir_fn)(struct file *, struct dir_context *);

KSU_INLINE_TRAMP_DEFINE(mh_tramp_mountinfo);
KSU_INLINE_TRAMP_DEFINE(mh_tramp_vfsmnt);
KSU_INLINE_TRAMP_DEFINE(mh_tramp_vfsstat);
KSU_INLINE_TRAMP_DEFINE(mh_tramp_statfs);
KSU_INLINE_TRAMP_DEFINE(mh_tramp_getattr);
KSU_INLINE_TRAMP_DEFINE(mh_tramp_xattr);

static struct ksu_inline_hook g_hook_mountinfo;
static struct ksu_inline_hook g_hook_vfsmnt;
static struct ksu_inline_hook g_hook_vfsstat;
static struct ksu_inline_hook g_hook_statfs;
static struct ksu_inline_hook g_hook_getattr;
static struct ksu_inline_hook g_hook_xattr;

static unsigned long g_addr_show_mountinfo;
static unsigned long g_addr_show_vfsmnt;
static unsigned long g_addr_show_vfsstat;
static unsigned long g_addr_vfs_statfs;
static unsigned long g_addr_vfs_getattr;
static unsigned long g_addr_vfs_getxattr;

static struct seq_operations *g_modules_op;
static struct seq_operations *g_kallsyms_op;
static struct seq_operations *g_kprobes_sops;
static struct file_operations *g_kernfs_dir_fops;

static mh_show_fn g_orig_modules_show;
static mh_show_fn g_orig_kallsyms_show;
static mh_show_fn g_orig_kprobes_show;
static bool g_modules_slot_patched;
static bool g_kallsyms_slot_patched;
static bool g_kprobes_slot_patched;
static bool g_dir_slot_patched;
static mh_readdir_fn g_orig_readdir;
static DEFINE_MUTEX(g_hook_mutex);

static inline int __nocfi mh_call_show_mnt(const void *tramp, struct seq_file *m, struct vfsmount *mnt)
{
    return ((mh_show_mnt_fn)(unsigned long)tramp)(m, mnt);
}

static inline int __nocfi mh_call_show(mh_show_fn fn, struct seq_file *m, void *p)
{
    return fn ? fn(m, p) : 0;
}

static inline int __nocfi mh_call_readdir(struct file *file, struct dir_context *ctx)
{
    return g_orig_readdir ? g_orig_readdir(file, ctx) : 0;
}

#define MH_DECOY_SOURCE "/dev/block/dm-999"
#define MH_DECOY_DEV "253:999"
#define MH_DECOY_FSTYPE "erofs"

/*
 * Dropping a line from mountinfo/mounts leaves a mount ID gap.  Detectors
 * replay the NativeTest mount-ID loophole: consecutive visible rows must not
 * jump over hidden mounts, and the historical Bionic TLS entry gives them a
 * stable predecessor.  Keep every row but rewrite hidden mounts as harmless
 * read-only block-device entries; IDs and parents stay intact so the table is
 * gap-free and the visible device set does not grow.
 */
bool ksu_magic_hide_decoy_line(const char *text, size_t len)
{
    static const char mark[] = MH_DECOY_SOURCE;
    size_t i, ml = sizeof(mark) - 1;

    if (len < ml)
        return false;
    for (i = 0; i + ml <= len; i++)
        if (!memcmp(text + i, mark, ml))
            return true;
    return false;
}

static bool mh_line_token(const char *s, size_t len, unsigned int index, const char **out, size_t *out_len)
{
    size_t p = 0;
    unsigned int field = 0;

    while (p < len) {
        size_t begin;

        while (p < len && (s[p] == ' ' || s[p] == '\t'))
            p++;
        if (p >= len || s[p] == '\n')
            break;
        begin = p;
        while (p < len && s[p] != ' ' && s[p] != '\t' && s[p] != '\n')
            p++;
        if (field++ == index) {
            *out = s + begin;
            *out_len = p - begin;
            return true;
        }
    }
    return false;
}

static bool mh_rewrite_mount_decoy(struct seq_file *m, size_t start, enum mh_kind kind)
{
    char *line = m->buf + start;
    size_t len = m->count - start;
    const char *id, *parent, *dev, *point;
    size_t idl, parentl, devl, pl;
    char prefix[128];
    const char *suffix;
    size_t suffix_len, new_len;
    int prefix_len;

    if (kind == MH_K_MOUNTINFO) {
        if (!mh_line_token(line, len, 0, &id, &idl) || !mh_line_token(line, len, 1, &parent, &parentl) ||
            !mh_line_token(line, len, 2, &dev, &devl) || !mh_line_token(line, len, 4, &point, &pl))
            return false;
        if (devl >= 2 && dev[0] == '0' && dev[1] == ':') {
            dev = MH_DECOY_DEV;
            devl = sizeof(MH_DECOY_DEV) - 1;
        }
        prefix_len =
            scnprintf(prefix, sizeof(prefix), "%.*s %.*s %.*s / ", (int)idl, id, (int)parentl, parent, (int)devl, dev);
        suffix = " ro - " MH_DECOY_FSTYPE " " MH_DECOY_SOURCE " ro\n";
    } else if (kind == MH_K_VFSMNT) {
        if (!mh_line_token(line, len, 1, &point, &pl))
            return false;
        prefix_len = scnprintf(prefix, sizeof(prefix), MH_DECOY_SOURCE " ");
        suffix = " " MH_DECOY_FSTYPE " ro 0 0\n";
    } else {
        return false;
    }
    if (prefix_len <= 0 || prefix_len >= (int)sizeof(prefix) || pl == 0)
        return false;
    suffix_len = strlen(suffix);
    new_len = (size_t)prefix_len + pl + suffix_len;
    if (new_len > m->size - start)
        return false;
    /* The target token lives inside the line; move it to its new slot first. */
    memmove(line + prefix_len, point, pl);
    memcpy(line, prefix, (size_t)prefix_len);
    memcpy(line + prefix_len + pl, suffix, suffix_len);
    m->count = start + new_len;
    return true;
}

static int mh_show_mountinfo_common(struct seq_file *m, struct vfsmount *mnt, enum mh_kind kind, const void *tramp)
{
    size_t start = (m && m->buf) ? m->count : 0;
    bool hide = mh_hide_for_current();
    int ret = mh_call_show_mnt(tramp, m, mnt);

    if (hide && m && m->buf && m->count > start && m->count <= m->size &&
        mh_line_hidden(kind, m->buf + start, m->count - start, mnt)) {
        if (!mh_rewrite_mount_decoy(m, start, kind))
            m->count = start;
    }
    return ret;
}

static int mh_show_mountinfo_wrap(struct seq_file *m, struct vfsmount *mnt)
{
    return mh_show_mountinfo_common(m, mnt, MH_K_MOUNTINFO, mh_tramp_mountinfo);
}

static int mh_show_vfsmnt_wrap(struct seq_file *m, struct vfsmount *mnt)
{
    return mh_show_mountinfo_common(m, mnt, MH_K_VFSMNT, mh_tramp_vfsmnt);
}

static int mh_show_vfsstat_wrap(struct seq_file *m, struct vfsmount *mnt)
{
    return mh_show_mountinfo_common(m, mnt, MH_K_VFSSTAT, mh_tramp_vfsstat);
}

static int mh_modules_show_wrap(struct seq_file *m, void *p)
{
    if (!m)
        return 0;
#ifdef MODULE
    /* m_show() is handed &module->list, not the module itself. */
    if (THIS_MODULE && p == (void *)&THIS_MODULE->list)
        return 0;
#endif
    return mh_call_show(READ_ONCE(g_orig_modules_show), m, p);
}

static int mh_kallsyms_show_wrap(struct seq_file *m, void *p)
{
    size_t start = (m && m->buf) ? m->count : 0;
    int ret = mh_call_show(READ_ONCE(g_orig_kallsyms_show), m, p);

    if (m && m->buf && m->count > start && m->count <= m->size && mh_is_self_tag(m->buf + start, m->count - start))
        m->count = start;
    return ret;
}

static int mh_kprobes_show_wrap(struct seq_file *m, void *p)
{
    size_t start = (m && m->buf) ? m->count : 0;
    int ret = mh_call_show(READ_ONCE(g_orig_kprobes_show), m, p);

    if (m && m->buf && m->count > start && m->count <= m->size)
        mh_filter_lines(m, start, m->count);
    return ret;
}

static int mh_patch_ptr_slot(void *slot, void *replacement, void **orig_out, const char *tag)
{
    void *cur = NULL;
    void *now = NULL;
    int rc;

    if (!slot || !replacement)
        return -EINVAL;
    if (copy_from_kernel_nofault(&cur, slot, sizeof(cur)) || !cur)
        return -ENOENT;
    rc = ksu_patch_text(slot, &replacement, sizeof(replacement), KSU_PATCH_TEXT_FLUSH_DCACHE);
    if (rc) {
        pr_debug("cannot patch %s slot: %d\n", tag, rc);
        return rc;
    }
    if (copy_from_kernel_nofault(&now, slot, sizeof(now)) || now != replacement) {
        (void)ksu_patch_text(slot, &cur, sizeof(cur), KSU_PATCH_TEXT_FLUSH_DCACHE);
        return -EIO;
    }
    if (orig_out)
        *orig_out = cur;
    return 0;
}

static void mh_restore_ptr_slot(void *slot, void *expected, void *orig, const char *tag)
{
    void *now = NULL;

    if (!slot || !expected || !orig)
        return;
    if (copy_from_kernel_nofault(&now, slot, sizeof(now)) || now != expected) {
        pr_debug("magic_hide: %s slot was replaced externally\n", tag);
        return;
    }
    (void)ksu_patch_text(slot, &orig, sizeof(orig), KSU_PATCH_TEXT_FLUSH_DCACHE);
}

/* ------------------------------------------------------------------ */
/* inline hook: /sys/module listing                                    */
/* ------------------------------------------------------------------ */

/*
 * /sys/module is a kernfs directory, so the entry name is emitted through
 * dir_context->actor, not a seq_file buffer.  kernfs_dir_fops.iterate_shared
 * is wrapped and the actor swapped for the duration of one readdir so the one
 * name never reaches userspace.
 */
#define MH_DIR_SLOTS 4

static struct {
    struct dir_context *ctx;
    filldir_t orig;
    bool used;
} g_dir_slots[MH_DIR_SLOTS];
/*
 * Every /sys/module listing uses the same VFS actor (filldir64), so the last
 * one seen also serves as the fallback if all slots are busy.
 */
static filldir_t g_dir_orig;
static DEFINE_SPINLOCK(g_dir_lock);

/* filldir_t returns int up to 5.15 and bool from 6.1 on. */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 1, 0)
#define MH_FILLDIR_RET bool
#else
#define MH_FILLDIR_RET int
#endif

static MH_FILLDIR_RET mh_dir_actor(struct dir_context *ctx, const char *name, int namlen, loff_t off, u64 ino,
                                   unsigned int d_type)
{
    static const char self[] = "magic_hide";
    filldir_t orig = NULL;
    unsigned long flags;
    unsigned int i;

    /* Return 0 ("emitted") without emitting: the name never reaches user. */
    if (namlen == (int)sizeof(self) - 1 && !memcmp(name, self, sizeof(self) - 1))
        return 0;
    if (namlen > 0 && mh_is_self_name(name, (size_t)namlen))
        return 0;

    spin_lock_irqsave(&g_dir_lock, flags);
    for (i = 0; i < MH_DIR_SLOTS; i++) {
        if (g_dir_slots[i].used && g_dir_slots[i].ctx == ctx) {
            orig = g_dir_slots[i].orig;
            break;
        }
    }
    spin_unlock_irqrestore(&g_dir_lock, flags);
    if (!orig)
        orig = READ_ONCE(g_dir_orig);

    /* No actor at all: keep iterating rather than aborting the listing. */
    return orig ? orig(ctx, name, namlen, off, ino, d_type) : 0;
}

static int mh_kernfs_readdir_wrap(struct file *file, struct dir_context *ctx)
{
    struct dentry *dir;
    filldir_t orig_actor;
    unsigned long flags;
    unsigned int i, slot = MH_DIR_SLOTS;
    int ret;

    if (!file || !ctx || !ctx->actor || !file->f_path.mnt)
        return mh_call_readdir(file, ctx);
    dir = file->f_path.dentry;
    if (!dir || dir->d_name.len != 6 || memcmp(dir->d_name.name, "module", 6))
        return mh_call_readdir(file, ctx);
    /* Top-level "module" of the sysfs mount: /sys/module. */
    if (dir->d_parent != file->f_path.mnt->mnt_root &&
        (dir->d_parent->d_name.len != 3 || memcmp(dir->d_parent->d_name.name, "sys", 3)))
        return mh_call_readdir(file, ctx);

    spin_lock_irqsave(&g_dir_lock, flags);
    for (i = 0; i < MH_DIR_SLOTS; i++)
        if (!g_dir_slots[i].used) {
            slot = i;
            break;
        }
    if (slot == MH_DIR_SLOTS) {
        spin_unlock_irqrestore(&g_dir_lock, flags);
        return mh_call_readdir(file, ctx);
    }
    orig_actor = ctx->actor;
    g_dir_slots[slot].used = true;
    g_dir_slots[slot].ctx = ctx;
    g_dir_slots[slot].orig = orig_actor;
    spin_unlock_irqrestore(&g_dir_lock, flags);

    WRITE_ONCE(g_dir_orig, orig_actor);
    WRITE_ONCE(ctx->actor, mh_dir_actor);
    ret = mh_call_readdir(file, ctx);
    if (READ_ONCE(ctx->actor) == mh_dir_actor)
        WRITE_ONCE(ctx->actor, orig_actor);

    spin_lock_irqsave(&g_dir_lock, flags);
    g_dir_slots[slot].used = false;
    g_dir_slots[slot].ctx = NULL;
    g_dir_slots[slot].orig = NULL;
    spin_unlock_irqrestore(&g_dir_lock, flags);
    return ret;
}

/* ------------------------------------------------------------------ */
/* inline hooks: security.selinux spoofing                             */
/* ------------------------------------------------------------------ */

/*
 * A file magic_mount serves from its workspace carries the label of that
 * filesystem (tmpfs), not the label the covered path had.  That is both a
 * fingerprint (`ls -Z`, `stat -c %C`, getfilecon) and a possible policy
 * mismatch, so report the context userspace sampled before the mount existed.
 *
 * The anchor is found by walking up from the dentry: a bind mount does not
 * start a new dentry tree, so the mount root is a plain ancestor.  Only paths
 * on a registered superblock take that walk.
 */
static struct mh_anchor *mh_dentry_anchor(struct dentry *d)
{
    int depth = 32;

    while (d && depth--) {
        struct mh_anchor *a = mh_hot_lookup_dentry(d);

        if (a)
            return a;
        if (d == d->d_parent)
            break;
        d = READ_ONCE(d->d_parent);
    }
    return NULL;
}

static ssize_t mh_xattr_fix(ssize_t ret, struct dentry *dentry, const char *name, void *value, size_t size)
{
    struct mh_anchor *a;
    const char *sid;
    size_t len;

    if (ret < 0)
        return ret;
    if (!READ_ONCE(g_nsid) || !dentry || !name)
        return ret;
    if (strcmp(name, "security.selinux") || !mh_sb_known(dentry->d_sb))
        return ret;

    rcu_read_lock();
    a = mh_dentry_anchor(dentry);
    if (!a || a->sid >= READ_ONCE(g_nsid)) {
        rcu_read_unlock();
        return ret;
    }
    sid = READ_ONCE(g_sid[a->sid]);
    len = sid ? strlen(sid) : 0;
    if (len) {
        /* size == 0 asks only for the length every getxattr() caller starts with */
        if (!value || !size) {
            ret = (ssize_t)len;
        } else if (len <= size) {
            memcpy(value, sid, len);
            ret = (ssize_t)len;
        } else {
            ret = -ERANGE;
        }
    }
    rcu_read_unlock();
    return ret;
}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 12, 0)
typedef ssize_t (*mh_xattr_fn)(void *, struct dentry *, const char *, void *, size_t);

static inline ssize_t __nocfi mh_call_xattr(void *idmap, struct dentry *dentry, const char *name, void *value,
                                            size_t size)
{
    return ((mh_xattr_fn)(unsigned long)mh_tramp_xattr)(idmap, dentry, name, value, size);
}

static ssize_t mh_vfs_getxattr_wrap(void *idmap, struct dentry *dentry, const char *name, void *value, size_t size)
{
    ssize_t ret = mh_call_xattr(idmap, dentry, name, value, size);

    return mh_xattr_fix(ret, dentry, name, value, size);
}
#else
typedef ssize_t (*mh_xattr_fn)(struct dentry *, const char *, void *, size_t);

static inline ssize_t __nocfi mh_call_xattr(struct dentry *dentry, const char *name, void *value, size_t size)
{
    return ((mh_xattr_fn)(unsigned long)mh_tramp_xattr)(dentry, name, value, size);
}

static ssize_t mh_vfs_getxattr_wrap(struct dentry *dentry, const char *name, void *value, size_t size)
{
    ssize_t ret = mh_call_xattr(dentry, name, value, size);

    return mh_xattr_fix(ret, dentry, name, value, size);
}
#endif

/* ------------------------------------------------------------------ */
/* inline hooks: hot vfs_statfs / vfs_getattr                          */
/* ------------------------------------------------------------------ */

static void mh_fix_statfs(const struct path *path, struct kstatfs *buf)
{
    const u32 need = MH_REC_F_TYPE | MH_REC_F_MFLAGS | MH_REC_F_STAT;
    struct mh_anchor *a;
    u32 flags;

    if (!atomic_read(&g_hot_type) && !atomic_read(&g_hot_mflags) && !atomic_read(&g_hot_stat))
        return;
    if (!path || !path->mnt || !buf)
        return;

    rcu_read_lock();
    a = mh_hot_lookup(path->mnt);
    if (!a || !(a->flags & need)) {
        rcu_read_unlock();
        return;
    }
    if (!mh_hide_for_current()) {
        rcu_read_unlock();
        return;
    }
    flags = a->flags & need;
    mh_hit_record(a->id);
    /* This caller asked to keep the native view of this one mount. */
    if (mh_anchor_exempt(a->id)) {
        rcu_read_unlock();
        return;
    }
    if (flags & MH_REC_F_TYPE)
        buf->f_type = (long)a->f_type;
    if (flags & MH_REC_F_MFLAGS)
        buf->f_flags = (long)a->m_flags;
    /*
	 * Full block accounting: without these a skeleton tmpfs still
	 * reports its 64 MB size while the stock partition it hides
	 * reports gigabytes, which is an easy statfs() fingerprint.
	 */
    if (flags & MH_REC_F_STAT) {
        buf->f_bsize = (long)a->st.f_bsize;
        buf->f_blocks = (size_t)a->st.f_blocks;
        buf->f_bfree = (size_t)a->st.f_bfree;
        buf->f_bavail = (size_t)a->st.f_bavail;
        buf->f_files = (size_t)a->st.f_files;
        buf->f_ffree = (size_t)a->st.f_ffree;
        buf->f_namelen = (long)a->st.f_namelen;
        buf->f_frsize = (long)a->st.f_frsize;
        buf->f_fsid.val[0] = (int)(a->st.f_fsid & 0xffffffffu);
        buf->f_fsid.val[1] = (int)((a->st.f_fsid >> 32) & 0xffffffffu);
    }
    rcu_read_unlock();
}

static void mh_fix_getattr(const struct path *path, struct kstat *ks)
{
    const u32 need = MH_REC_F_DEV | MH_REC_F_INO | MH_REC_F_DSIZE;
    struct mh_anchor *a;
    u32 flags;

    if (!atomic_read(&g_hot_dev) || !path || !path->mnt || !ks)
        return;

    rcu_read_lock();
    a = mh_hot_lookup(path->mnt);
    if (!a || !(a->flags & need)) {
        rcu_read_unlock();
        return;
    }
    if (!mh_hide_for_current()) {
        rcu_read_unlock();
        return;
    }
    flags = a->flags & need;
    mh_hit_record(a->id);
    if (mh_anchor_exempt(a->id)) {
        rcu_read_unlock();
        return;
    }
    /*
	 * st_dev describes a filesystem and is valid for every path in
	 * the mount.  st_ino/size/blocks/nlink describe one inode, so
	 * they may only be applied to the mount root itself: a native
	 * entry inside a skeleton shares mnt_root with the replaced
	 * directory and would otherwise inherit its inode.
	 */
    if (path->dentry != path->mnt->mnt_root)
        flags &= ~(MH_REC_F_INO | MH_REC_F_DSIZE);
    if (flags & MH_REC_F_DEV)
        ks->dev = a->dev;
    /*
	 * f2fs stores the inode number as the inode block address, so a
	 * bind-mounted module file reports a value from a completely
	 * different range than its ext4/EROFS siblings.  Same for a
	 * skeleton directory's size/blocks, which a stock directory
	 * reports as one 4 KiB block.
	 */
    if (flags & MH_REC_F_INO)
        ks->ino = a->ks.ino;
    if (flags & MH_REC_F_DSIZE) {
        ks->size = a->ks.size;
        ks->blocks = a->ks.blocks;
        ks->nlink = a->ks.nlink;
    }
    rcu_read_unlock();
}

typedef int (*mh_statfs_fn)(const struct path *, struct kstatfs *);
typedef int (*mh_getattr_fn)(const struct path *, struct kstat *, u32, unsigned int);

static inline int __nocfi mh_call_statfs(const struct path *path, struct kstatfs *buf)
{
    return ((mh_statfs_fn)(unsigned long)mh_tramp_statfs)(path, buf);
}

static int mh_vfs_statfs_wrap(const struct path *path, struct kstatfs *buf)
{
    int ret = mh_call_statfs(path, buf);

    if (!ret)
        mh_fix_statfs(path, buf);
    return ret;
}

static inline int __nocfi mh_call_getattr(const struct path *path, struct kstat *stat, u32 request_mask,
                                          unsigned int flags)
{
    return ((mh_getattr_fn)(unsigned long)mh_tramp_getattr)(path, stat, request_mask, flags);
}

static int mh_vfs_getattr_wrap(const struct path *path, struct kstat *stat, u32 request_mask, unsigned int flags)
{
    int ret = mh_call_getattr(path, stat, request_mask, flags);

    if (!ret)
        mh_fix_getattr(path, stat);
    return ret;
}

static void mh_hot_unregister(void)
{
    mutex_lock(&g_hook_mutex);
    if (g_hook_xattr.active)
        ksu_inline_hook_remove(&g_hook_xattr, "vfs_getxattr");
    if (g_hook_getattr.active)
        ksu_inline_hook_remove(&g_hook_getattr, "vfs_getattr");
    if (g_hook_statfs.active)
        ksu_inline_hook_remove(&g_hook_statfs, "vfs_statfs");
    mutex_unlock(&g_hook_mutex);
}

static void mh_hot_register(void)
{
    int rc;

    if (READ_ONCE(g_mode) == MH_MODE_OFF)
        return;

    mutex_lock(&g_hook_mutex);
    if (!g_hook_statfs.active && g_addr_vfs_statfs &&
        (atomic_read(&g_hot_type) || atomic_read(&g_hot_mflags) || atomic_read(&g_hot_stat))) {
        rc = ksu_inline_hook_install(&g_hook_statfs, g_addr_vfs_statfs, (void *)mh_vfs_statfs_wrap, mh_tramp_statfs,
                                     "vfs_statfs");
        if (rc)
            pr_debug("cannot hook vfs_statfs: %d\n", rc);
    }
    if (!g_hook_getattr.active && g_addr_vfs_getattr && atomic_read(&g_hot_dev)) {
        rc = ksu_inline_hook_install(&g_hook_getattr, g_addr_vfs_getattr, (void *)mh_vfs_getattr_wrap, mh_tramp_getattr,
                                     "vfs_getattr");
        if (rc)
            pr_debug("cannot hook vfs_getattr: %d\n", rc);
    }
    if (!g_hook_xattr.active && g_addr_vfs_getxattr && READ_ONCE(g_nsid) && atomic_read(&g_hot_count)) {
        rc = ksu_inline_hook_install(&g_hook_xattr, g_addr_vfs_getxattr, (void *)mh_vfs_getxattr_wrap, mh_tramp_xattr,
                                     "vfs_getxattr");
        if (rc)
            pr_debug("cannot hook vfs_getxattr: %d\n", rc);
    }
    mutex_unlock(&g_hook_mutex);
}

/* ------------------------------------------------------------------ */
/* payload processing (key type -> preparse, process context)          */
/* ------------------------------------------------------------------ */

static int mh_payload_add(struct mh_upayload *pl)
{
    u32 count = pl->hdr.count;
    u32 dsize = pl->hdr.data_size;
    u32 recbytes, i;
    int ret = 0;

    if (dsize > MH_BUF_MAX)
        return -EINVAL;
    if (count > MH_BUF_MAX / sizeof(struct mh_urec))
        return -EINVAL;
    recbytes = count * (u32)sizeof(struct mh_urec);
    if (recbytes > dsize)
        return -EINVAL;

    for (i = 0; i < count; i++) {
        const struct mh_urec *rec = (const struct mh_urec *)(pl->buf + i * sizeof(*rec));
        u64 off = rec->path_off;
        u32 len = rec->path_len;
        const char *name;

        if (!len || len > MH_PATH_MAX || off < recbytes || off + len > dsize) {
            if (!ret)
                ret = -EINVAL;
            continue;
        }
        name = (const char *)pl->buf + off;
        if (memchr(name, 0, len)) {
            if (!ret)
                ret = -EINVAL;
            continue;
        }
        if (mh_records_add(name, len, rec->flags, rec->dev, rec->f_type, rec->m_flags,
                           (rec->flags & MH_REC_F_STAT) ? &rec->st : NULL,
                           (rec->flags & (MH_REC_F_INO | MH_REC_F_DSIZE)) ? &rec->ks : NULL, rec->sid) < 0 &&
            !ret)
            ret = -ENOMEM;
    }
    mh_hot_register();
    return ret;
}

static int mh_process_payload(unsigned long user_addr)
{
    struct mh_upayload *pl;
    struct page *page;
    unsigned long off = offset_in_page(user_addr);
    int ret = 0;

    if (off + sizeof(struct mh_upayload) > PAGE_SIZE)
        return -EFAULT;
    if (get_user_pages_fast(user_addr, 1, FOLL_WRITE, &page) != 1)
        return -EFAULT;

    pl = (struct mh_upayload *)((char *)kmap(page) + off);
    if (pl->hdr.magic != MH_PAYLOAD_MAGIC || pl->hdr.version != MH_PAYLOAD_VERSION) {
        ret = -EINVAL;
        goto out;
    }

    pl->hdr.status = 0;
    switch (pl->hdr.cmd) {
    case MH_CMD_RESET:
        mh_hot_unregister();
        mh_records_reset();
        break;
    case MH_CMD_OFF:
        mh_hot_unregister();
        mh_records_reset();
        WRITE_ONCE(g_mode, MH_MODE_OFF);
        break;
    case MH_CMD_MODE:
        if (pl->hdr.mode > MH_MODE_OFF) {
            ret = -EINVAL;
            break;
        }
        WRITE_ONCE(g_mode, (enum mh_mode)pl->hdr.mode);
        if (pl->hdr.mode == MH_MODE_OFF)
            mh_hot_unregister();
        else
            mh_hot_register();
        break;
    case MH_CMD_ADD:
        ret = mh_payload_add(pl);
        break;
    case MH_CMD_REFRESH:
        ret = mh_records_refresh();
        break;
    case MH_CMD_POLICY:
        if (pl->hdr.count > MH_POLICY_MAX || pl->hdr.data_size < pl->hdr.count * (u32)sizeof(struct mh_upolicy) ||
            pl->hdr.data_size > MH_BUF_MAX) {
            ret = -EINVAL;
            break;
        }
        mutex_lock(&g_mutex);
        ret = mh_set_policy((const struct mh_upolicy *)pl->buf, pl->hdr.count);
        mutex_unlock(&g_mutex);
        break;
    case MH_CMD_CONFIG:
        if (pl->hdr.count < 1 || pl->hdr.count > 4 || pl->hdr.data_size < pl->hdr.count * (u32)sizeof(mh_u64)) {
            ret = -EINVAL;
            break;
        }
        ret = mh_set_addrs((const mh_u64 *)pl->buf, pl->hdr.count);
        break;
    case MH_CMD_EVENTS:
        pl->hdr.count = mh_events_dump(pl, pl->hdr.mode != 0);
        pl->hdr.data_size = pl->hdr.count * (u32)sizeof(struct mh_uevent);
        break;
    case MH_CMD_HITS:
        pl->hdr.count = mh_hits_dump(pl, pl->hdr.mode != 0);
        pl->hdr.data_size = pl->hdr.count * (u32)sizeof(struct mh_uhit);
        break;
    case MH_CMD_SID:
        if (pl->hdr.count > MH_SID_MAX || pl->hdr.data_size > MH_BUF_MAX) {
            ret = -EINVAL;
            break;
        }
        /* The return handler reads the pool locklessly: stop it first. */
        mh_hot_unregister();
        mutex_lock(&g_mutex);
        ret = mh_sid_set(pl->buf, pl->hdr.count, pl->hdr.data_size);
        mutex_unlock(&g_mutex);
        mh_hot_register();
        break;
    default:
        ret = -EINVAL;
        break;
    }
    pl->hdr.status = ret;

out:
    kunmap(page);
    set_page_dirty_lock(page);
    put_page(page);
    return ret;
}

#if IS_ENABLED(CONFIG_KEYS)
static int mh_key_preparse(struct key_preparsed_payload *prep)
{
    unsigned long user_addr = 0;

    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    if (prep->datalen != sizeof(u64))
        return -EINVAL;
    memcpy(&user_addr, prep->data, sizeof(user_addr));
    if (user_addr)
        mh_process_payload(user_addr);
    /* Cancel key creation: nothing shows up in /proc/keys. */
    return -ECANCELED;
}

static int mh_key_instantiate(struct key *key, struct key_preparsed_payload *prep)
{
    (void)key;
    (void)prep;
    return -EINVAL;
}

static void mh_key_free_preparse(struct key_preparsed_payload *prep)
{
    (void)prep;
}

static struct key_type mh_key_type = {
    .name = MH_KEY_TYPE,
    .preparse = mh_key_preparse,
    .instantiate = mh_key_instantiate,
    .free_preparse = mh_key_free_preparse,
};
static bool g_key_registered;
#endif /* CONFIG_KEYS */

/* ------------------------------------------------------------------ */
/* module setup                                                        */
/* ------------------------------------------------------------------ */

static int mh_resolve_symbols(void)
{
    static const char *const names[] = {
        "show_mountinfo", "show_vfsmnt", "show_vfsstat", "vfs_statfs",   "vfs_getattr",
        "vfs_getxattr",   "modules_op",  "kallsyms_op",  "kprobes_sops", "kernfs_dir_fops",
    };
    unsigned long addrs[ARRAY_SIZE(names)] = { 0 };
    int found;

    found = ksu_lookup_kernel_symbols(names, addrs, (u32)ARRAY_SIZE(names));
    if (found < 0)
        return found;

    g_addr_show_mountinfo = addrs[0];
    g_addr_show_vfsmnt = addrs[1];
    g_addr_show_vfsstat = addrs[2];
    g_addr_vfs_statfs = addrs[3];
    g_addr_vfs_getattr = addrs[4];
    g_addr_vfs_getxattr = addrs[5];
    g_modules_op = (struct seq_operations *)addrs[6];
    g_kallsyms_op = (struct seq_operations *)addrs[7];
    g_kprobes_sops = (struct seq_operations *)addrs[8];
    g_kernfs_dir_fops = (struct file_operations *)addrs[9];
    return found;
}

static int mh_install_core_hooks(void)
{
    void *orig = NULL;
    int installed = 0;
    int rc;

    if (g_addr_show_mountinfo) {
        rc = ksu_inline_hook_install(&g_hook_mountinfo, g_addr_show_mountinfo, (void *)mh_show_mountinfo_wrap,
                                     mh_tramp_mountinfo, "show_mountinfo");
        if (!rc)
            installed++;
        else
            pr_debug("cannot hook show_mountinfo: %d\n", rc);
    }
    if (g_addr_show_vfsmnt) {
        rc = ksu_inline_hook_install(&g_hook_vfsmnt, g_addr_show_vfsmnt, (void *)mh_show_vfsmnt_wrap, mh_tramp_vfsmnt,
                                     "show_vfsmnt");
        if (!rc)
            installed++;
        else
            pr_debug("cannot hook show_vfsmnt: %d\n", rc);
    }
    if (g_addr_show_vfsstat) {
        rc = ksu_inline_hook_install(&g_hook_vfsstat, g_addr_show_vfsstat, (void *)mh_show_vfsstat_wrap,
                                     mh_tramp_vfsstat, "show_vfsstat");
        if (!rc)
            installed++;
        else
            pr_debug("cannot hook show_vfsstat: %d\n", rc);
    }

    if (g_modules_op) {
        orig = NULL;
        rc = mh_patch_ptr_slot((void *)&g_modules_op->show, (void *)mh_modules_show_wrap, &orig, "modules_op.show");
        if (!rc) {
            g_orig_modules_show = (mh_show_fn)orig;
            g_modules_slot_patched = true;
            installed++;
        }
    }
    if (g_kallsyms_op) {
        orig = NULL;
        rc = mh_patch_ptr_slot((void *)&g_kallsyms_op->show, (void *)mh_kallsyms_show_wrap, &orig, "kallsyms_op.show");
        if (!rc) {
            g_orig_kallsyms_show = (mh_show_fn)orig;
            g_kallsyms_slot_patched = true;
            installed++;
        }
    }
    if (g_kprobes_sops) {
        orig = NULL;
        rc = mh_patch_ptr_slot((void *)&g_kprobes_sops->show, (void *)mh_kprobes_show_wrap, &orig, "kprobes_sops.show");
        if (!rc) {
            g_orig_kprobes_show = (mh_show_fn)orig;
            g_kprobes_slot_patched = true;
            installed++;
        }
    }
    if (g_kernfs_dir_fops) {
        orig = NULL;
        rc = mh_patch_ptr_slot((void *)&g_kernfs_dir_fops->iterate_shared, (void *)mh_kernfs_readdir_wrap, &orig,
                               "kernfs_dir_fops.iterate_shared");
        if (!rc) {
            g_orig_readdir = (mh_readdir_fn)orig;
            g_dir_slot_patched = true;
            installed++;
        }
    }
    return installed;
}

void ksu_magic_hide_init(void)
{
#if IS_ENABLED(CONFIG_KEYS)
    int ret = register_key_type(&mh_key_type);

    /*
	 * The control channel is optional now: records only refine the output,
	 * the signature rules do not need them.  Never fail the whole module
	 * because a private key type could not be registered.
	 */
    if (ret)
        pr_err("cannot register key type: %d (continuing)\n", ret);
    else
        g_key_registered = true;
#endif

    if (mh_resolve_symbols() <= 0)
        pr_warn("symbol lookup failed, some hooks may be unavailable\n");

    if (!mh_install_core_hooks()) {
#if IS_ENABLED(CONFIG_KEYS)
        if (g_key_registered)
            unregister_key_type(&mh_key_type);
#endif
        pr_err("no hook could be installed\n");
        return;
    }
    pr_info(
        "loaded: mountinfo=%d vfsmnt=%d vfsstat=%d modules=%d kprobes=%d kallsyms=%d readdir=%d mode=%d observer=%d params=%d\n",
        g_hook_mountinfo.active, g_hook_vfsmnt.active, g_hook_vfsstat.active, g_modules_slot_patched,
        g_kprobes_slot_patched, g_kallsyms_slot_patched, g_dir_slot_patched, (int)g_mode, MH_HAVE_FTRACE,
        mh_ft_have_params());
}

void ksu_magic_hide_exit(void)
{
    mh_ft_unregister();
#if IS_ENABLED(CONFIG_KEYS)
    if (g_key_registered)
        unregister_key_type(&mh_key_type);
#endif

    mh_hot_unregister();
    mh_records_reset();

    if (g_dir_slot_patched && g_kernfs_dir_fops) {
        mh_restore_ptr_slot((void *)&g_kernfs_dir_fops->iterate_shared, (void *)mh_kernfs_readdir_wrap,
                            (void *)g_orig_readdir, "kernfs_dir_fops.iterate_shared");
        g_dir_slot_patched = false;
    }
    if (g_kprobes_slot_patched && g_kprobes_sops) {
        mh_restore_ptr_slot((void *)&g_kprobes_sops->show, (void *)mh_kprobes_show_wrap, (void *)g_orig_kprobes_show,
                            "kprobes_sops.show");
        g_kprobes_slot_patched = false;
    }
    if (g_kallsyms_slot_patched && g_kallsyms_op) {
        mh_restore_ptr_slot((void *)&g_kallsyms_op->show, (void *)mh_kallsyms_show_wrap, (void *)g_orig_kallsyms_show,
                            "kallsyms_op.show");
        g_kallsyms_slot_patched = false;
    }
    if (g_modules_slot_patched && g_modules_op) {
        mh_restore_ptr_slot((void *)&g_modules_op->show, (void *)mh_modules_show_wrap, (void *)g_orig_modules_show,
                            "modules_op.show");
        g_modules_slot_patched = false;
    }
    if (g_hook_vfsstat.active)
        ksu_inline_hook_remove(&g_hook_vfsstat, "show_vfsstat");
    if (g_hook_vfsmnt.active)
        ksu_inline_hook_remove(&g_hook_vfsmnt, "show_vfsmnt");
    if (g_hook_mountinfo.active)
        ksu_inline_hook_remove(&g_hook_mountinfo, "show_mountinfo");
}
