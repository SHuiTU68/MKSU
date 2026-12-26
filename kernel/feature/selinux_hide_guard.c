// SPDX-License-Identifier: GPL-2.0-only
/*
 * Extra plumbing for the SELinux hiding feature.
 *
 * The hooks in this file only act while ksu_selinux_hide_effective() is true,
 * so the existing runtime toggle of SELinux hiding controls them as well:
 *
 *  - /proc/<pid>/io output is zeroed for app readers so Zygote/child I/O
 *    accounting cannot be used as a ptrace oracle (Duck Detector's system
 *    ptrace I/O probe).  The same map filtering below also drops Scudo VMA
 *    residue from proc maps.
 *  - /proc/<pid>/maps and /proc/<pid>/smaps hide anonymous executable VMAs
 *    (and Scudo named anon mappings) for app readers.
 *  - cross-process SELinux domain probes from apps are denied before the
 *    SELinux hooks run, so neither the target domain nor an AVC audit record
 *    leaks.
 */
#include <linux/cred.h>
#include <linux/err.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/limits.h>
#include <linux/mm.h>
#include <linux/mutex.h>
#include <linux/pid.h>
#include <linux/printk.h>
#include <linux/ptrace.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>
#include <linux/seq_file.h>
#include <linux/string.h>
#include <linux/version.h>

#include "klog.h" // IWYU pragma: keep
#include "feature/selinux_hide.h"
#include "hook/inline_hook.h"
#include "hook/lsm_hook.h"
#include "hook/patch_memory.h"
#include "infra/symbol_resolver.h"
#include "policy/allowlist.h"
#include "selinux/selinux.h"

#include "selinux_hide_guard.h"

#define GUARD_PROC_MAPS 0
#define GUARD_PROC_SMAPS 1
#define GUARD_PROC_MAP_COUNT 2

typedef int (*guard_open_fn)(struct inode *, struct file *);
typedef int (*guard_show_fn)(struct seq_file *, void *);

struct guard_map_hook {
    const char *name;
    struct file_operations *ops;
    guard_open_fn *open_slot;
    guard_open_fn original_open;
    guard_show_fn original_show;
    struct seq_operations seq_ops;
    bool seq_ready;
    bool patched;
};

static DEFINE_MUTEX(guard_mutex);
static struct guard_map_hook guard_map_hooks[GUARD_PROC_MAP_COUNT];

static bool guard_reader_filtered(void)
{
    uid_t uid = current_uid().val;

    if (!ksu_selinux_hide_effective())
        return false;
    return is_appuid(uid) || is_isolated_process(uid);
}

/* ---------- proc maps/smaps filtering ---------- */

static int __nocfi guard_call_open(guard_open_fn open, struct inode *inode, struct file *file)
{
    return open(inode, file);
}

static int __nocfi guard_call_show(guard_show_fn show, struct seq_file *m, void *v)
{
    return show(m, v);
}

static bool guard_path_contains(const char *path, size_t len, const char *needle)
{
    size_t needle_len = strlen(needle);
    size_t i;

    if (!needle_len || needle_len > len)
        return false;
    for (i = 0; i + needle_len <= len; i++) {
        if (!memcmp(path + i, needle, needle_len))
            return true;
    }
    return false;
}

static bool guard_is_benign_exec_path(const char *path, size_t len)
{
    static const char *const benign[] = {
        "[vdso]", "[vvar", "[uprobes]", "jit-code-cache", "jit-zygote-cache", "data-code-cache",
    };
    unsigned int i;

    for (i = 0; i < ARRAY_SIZE(benign); i++) {
        if (guard_path_contains(path, len, benign[i]))
            return true;
    }
    return false;
}

static bool guard_is_scudo_path(const char *path, size_t len)
{
    return guard_path_contains(path, len, "scudo") || guard_path_contains(path, len, "[anon:libc_malloc]");
}

static bool guard_path_starts(const char *path, size_t len, const char *prefix)
{
    size_t prefix_len = strlen(prefix);

    return prefix_len <= len && !memcmp(path, prefix, prefix_len);
}

static bool guard_map_record_hidden(const char *text, size_t len)
{
    const char *end = text + len;
    const char *line_end = memchr(text, '\n', len);
    const char *cursor = text;
    const char *perms = NULL;
    size_t perms_len = 0;
    size_t field;
    const char *path;
    size_t path_len;
    bool exec;

    if (line_end)
        end = line_end;
    for (field = 0; field <= 4 && cursor < end; field++) {
        const char *start;

        while (cursor < end && (*cursor == ' ' || *cursor == '\t'))
            cursor++;
        if (cursor == end)
            return false;
        start = cursor;
        while (cursor < end && *cursor != ' ' && *cursor != '\t')
            cursor++;
        if (field == 1) {
            perms = start;
            perms_len = cursor - start;
        }
    }
    if (!perms || perms_len < 3)
        return false;
    exec = perms[2] == 'x';

    while (cursor < end && (*cursor == ' ' || *cursor == '\t'))
        cursor++;
    path = cursor;
    path_len = end - path;
    while (path_len > 0 && (path[path_len - 1] == ' ' || path[path_len - 1] == '\t'))
        path_len--;

    if (path_len > 0 && guard_is_scudo_path(path, path_len))
        return true;
    if (!exec)
        return false;
    if (path_len == 0)
        return true;
    if (guard_is_benign_exec_path(path, path_len))
        return false;
    /*
     * Only anonymous executable VMAs are hidden.  File-backed executable
     * mappings must stay visible: readers use /proc/self/maps to locate
     * their own code, libc and signal handlers, and dropping those lines
     * makes detectors report an unmapped/anonymous handler (which is
     * exactly the anomaly this feature is supposed to hide from them).
     */
    return guard_path_starts(path, path_len, "[anon") || guard_path_starts(path, path_len, "/dev/zero");
}

static int __nocfi guard_maps_show_common(struct seq_file *m, void *v, unsigned int index)
{
    struct guard_map_hook *hook = &guard_map_hooks[index];
    struct vm_area_struct *vma = v;
    guard_show_fn show = READ_ONCE(hook->original_show);
    size_t start = m->count;
    int ret;

    if (!show)
        return 0;
    ret = guard_call_show(show, m, v);
    if (ret || seq_has_overflowed(m))
        return ret;
    /*
     * Only filter views of another process.  An app's own /proc/self/maps
     * is part of its runtime contract (allocators, crash handlers, JIT and
     * packers resolve their own segments from it); removing entries there
     * makes some apps abort or refuse to start.
     */
    if (vma && vma->vm_mm == current->mm)
        return 0;
    if (guard_reader_filtered() && m->count > start && guard_map_record_hidden(m->buf + start, m->count - start))
        m->count = start;
    return 0;
}

static int guard_show_maps(struct seq_file *m, void *v)
{
    return guard_maps_show_common(m, v, GUARD_PROC_MAPS);
}

static int guard_show_smaps(struct seq_file *m, void *v)
{
    return guard_maps_show_common(m, v, GUARD_PROC_SMAPS);
}

static guard_show_fn guard_show_for_index(unsigned int index)
{
    return index == GUARD_PROC_MAPS ? guard_show_maps : guard_show_smaps;
}

static int guard_maps_open_common(struct inode *inode, struct file *file, unsigned int index)
{
    struct guard_map_hook *hook = &guard_map_hooks[index];
    struct seq_file *m;
    int ret;

    ret = guard_call_open(hook->original_open, inode, file);
    if (ret || !guard_reader_filtered())
        return ret;

    m = file->private_data;
    if (!m || !m->op)
        return 0;

    mutex_lock(&guard_mutex);
    if (!hook->seq_ready) {
        hook->seq_ops = *m->op;
        hook->original_show = hook->seq_ops.show;
        hook->seq_ops.show = guard_show_for_index(index);
        smp_wmb();
        hook->seq_ready = true;
    }
    if (m->op->show == hook->original_show)
        m->op = &hook->seq_ops;
    mutex_unlock(&guard_mutex);
    return 0;
}

static int guard_open_maps(struct inode *inode, struct file *file)
{
    return guard_maps_open_common(inode, file, GUARD_PROC_MAPS);
}

static int guard_open_smaps(struct inode *inode, struct file *file)
{
    return guard_maps_open_common(inode, file, GUARD_PROC_SMAPS);
}

static guard_open_fn guard_open_for_index(unsigned int index)
{
    return index == GUARD_PROC_MAPS ? guard_open_maps : guard_open_smaps;
}

static int guard_resolve_map_hooks(void)
{
    static const char *const names[] = {
        "proc_pid_maps_operations",
        "proc_pid_smaps_operations",
    };
    unsigned long addrs[ARRAY_SIZE(names)];
    int found;
    unsigned int i;

    found = ksu_lookup_kernel_symbols(names, addrs, (u32)ARRAY_SIZE(names));
    if (found != (int)ARRAY_SIZE(names)) {
        pr_warn("selinux_hide_guard: maps symbol lookup failed: %d/%zu\n", found, ARRAY_SIZE(names));
        return found < 0 ? found : -ENOSYS;
    }
    for (i = 0; i < ARRAY_SIZE(names); i++) {
        if (!addrs[i]) {
            pr_warn("selinux_hide_guard: missing symbol %s\n", names[i]);
            return -ENOSYS;
        }
        guard_map_hooks[i].name = names[i];
        guard_map_hooks[i].ops = (struct file_operations *)addrs[i];
        guard_map_hooks[i].open_slot = &guard_map_hooks[i].ops->open;
    }
    return 0;
}

static int guard_install_map_hooks(void)
{
    int ret;
    unsigned int i;

    ret = guard_resolve_map_hooks();
    if (ret)
        return ret;

    mutex_lock(&guard_mutex);
    for (i = 0; i < ARRAY_SIZE(guard_map_hooks); i++) {
        struct guard_map_hook *hook = &guard_map_hooks[i];
        guard_open_fn wrapper = guard_open_for_index(i);

        if (hook->patched)
            continue;
        hook->original_open = READ_ONCE(*hook->open_slot);
        if (!hook->original_open) {
            pr_warn("selinux_hide_guard: %s has no open handler\n", hook->name);
            ret = -ENOSYS;
            break;
        }
        ret = ksu_patch_text(hook->open_slot, &wrapper, sizeof(wrapper), KSU_PATCH_TEXT_FLUSH_DCACHE);
        if (ret) {
            pr_err("selinux_hide_guard: failed to patch %s: %d\n", hook->name, ret);
            hook->original_open = NULL;
            break;
        }
        hook->patched = true;
    }
    mutex_unlock(&guard_mutex);

    if (ret) {
        for (i = 0; i < ARRAY_SIZE(guard_map_hooks); i++) {
            struct guard_map_hook *hook = &guard_map_hooks[i];

            if (hook->patched && READ_ONCE(*hook->open_slot) == guard_open_for_index(i)) {
                ksu_patch_text(hook->open_slot, &hook->original_open, sizeof(hook->original_open),
                               KSU_PATCH_TEXT_FLUSH_DCACHE);
                hook->patched = false;
            }
        }
    }
    return ret;
}

static void guard_restore_map_hooks(void)
{
    unsigned int i;

    mutex_lock(&guard_mutex);
    for (i = 0; i < ARRAY_SIZE(guard_map_hooks); i++) {
        struct guard_map_hook *hook = &guard_map_hooks[i];

        if (!hook->patched)
            continue;
        if (READ_ONCE(*hook->open_slot) != guard_open_for_index(i)) {
            pr_warn("selinux_hide_guard: %s open slot was replaced externally\n", hook->name);
            hook->patched = false;
            continue;
        }
        ksu_patch_text(hook->open_slot, &hook->original_open, sizeof(hook->original_open), KSU_PATCH_TEXT_FLUSH_DCACHE);
        hook->patched = false;
    }
    mutex_unlock(&guard_mutex);
}

/* ---------- cross-process domain probe interception ---------- */

typedef int (*guard_ptrace_access_fn)(struct task_struct *, unsigned int);

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 1, 0)
typedef int (*guard_getprocattr_fn)(struct task_struct *, const char *, char **);
static int __nocfi guard_getprocattr(struct task_struct *p, const char *name, char **value);
#else
typedef int (*guard_getprocattr_fn)(struct task_struct *, char *, char **);
static int __nocfi guard_getprocattr(struct task_struct *p, char *name, char **value);
#endif
static int __nocfi guard_ptrace_access_check(struct task_struct *child, unsigned int mode);

static struct ksu_lsm_hook guard_getprocattr_hook =
    KSU_LSM_HOOK_INIT(getprocattr, "selinux_getprocattr", guard_getprocattr, 0, .keep_original = true);
static struct ksu_lsm_hook guard_ptrace_access_hook = KSU_LSM_HOOK_INIT(
    ptrace_access_check, "selinux_ptrace_access_check", guard_ptrace_access_check, 0, .keep_original = true);

static bool guard_target_is_foreign_domain(struct task_struct *target)
{
    kuid_t target_uid_val;

    if (!target)
        return false;
    target_uid_val = task_uid(target);
    /*
     * Ignore ordinary app-to-app probes (including isolated children such
     * as WebView renderers) so credential/domain lookups between apps keep
     * working; only root/system domains are hidden from app readers.
     */
    return target_uid_val.val < 10000;
}

static int __nocfi guard_ptrace_access_check(struct task_struct *child, unsigned int mode)
{
    guard_ptrace_access_fn original = READ_ONCE(guard_ptrace_access_hook.original);

    if (guard_reader_filtered() && child && !same_thread_group(child, current) && guard_target_is_foreign_domain(child))
        return -EACCES;
    return original ? original(child, mode) : 0;
}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 1, 0)
static int __nocfi guard_getprocattr(struct task_struct *p, const char *name, char **value)
#else
static int __nocfi guard_getprocattr(struct task_struct *p, char *name, char **value)
#endif
{
    guard_getprocattr_fn original = READ_ONCE(guard_getprocattr_hook.original);

    if (guard_reader_filtered() && p && !same_thread_group(p, current) && guard_target_is_foreign_domain(p))
        return -EACCES;
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 1, 0)
    return original ? original(p, name, value) : -EINVAL;
#else
    return original ? original(p, name, value) : -EINVAL;
#endif
}

/* ---------- Zygote / task I/O accounting hiding ---------- */

#if defined(__aarch64__) || defined(__x86_64__)

static const char guard_zero_io[] =
    "rchar: 0\nwchar: 0\nsyscr: 0\nsyscw: 0\nread_bytes: 0\nwrite_bytes: 0\ncancelled_write_bytes: 0\n";

static void guard_scrub_io(struct seq_file *m)
{
    size_t len = sizeof(guard_zero_io) - 1;

    if (!m || !m->buf || m->size < len)
        return;
    memcpy(m->buf, guard_zero_io, len);
    m->from = 0;
    m->count = len;
}

typedef int (*guard_io_fn)(struct seq_file *, struct pid_namespace *, struct pid *, struct task_struct *);

KSU_INLINE_TRAMP_DEFINE(guard_io_tgid_tramp);
KSU_INLINE_TRAMP_DEFINE(guard_io_tid_tramp);

static struct ksu_inline_hook guard_io_tgid_hook;
static struct ksu_inline_hook guard_io_tid_hook;
static unsigned long guard_addr_io_tgid;
static unsigned long guard_addr_io_tid;

static inline int __nocfi guard_call_io(const void *tramp, struct seq_file *m, struct pid_namespace *ns,
                                        struct pid *pid, struct task_struct *task)
{
    return ((guard_io_fn)(unsigned long)tramp)(m, ns, pid, task);
}

static int guard_io_run(const void *tramp, struct seq_file *m, struct pid_namespace *ns, struct pid *pid,
                        struct task_struct *task)
{
    bool filtered = guard_reader_filtered();
    int ret = guard_call_io(tramp, m, ns, pid, task);

    if (!ret && filtered && guard_reader_filtered())
        guard_scrub_io(m);
    return ret;
}

static int guard_io_tgid_wrap(struct seq_file *m, struct pid_namespace *ns, struct pid *pid, struct task_struct *task)
{
    return guard_io_run(guard_io_tgid_tramp, m, ns, pid, task);
}

static int guard_io_tid_wrap(struct seq_file *m, struct pid_namespace *ns, struct pid *pid, struct task_struct *task)
{
    return guard_io_run(guard_io_tid_tramp, m, ns, pid, task);
}

static void guard_register_io_probes(void)
{
    static const char *const names[] = {
        "proc_tgid_io_accounting",
        "proc_tid_io_accounting",
    };
    unsigned long addrs[ARRAY_SIZE(names)] = { 0 };
    int found, rc;

    found = ksu_lookup_kernel_symbols(names, addrs, (u32)ARRAY_SIZE(names));
    if (found < 0)
        return;
    guard_addr_io_tgid = addrs[0];
    guard_addr_io_tid = addrs[1];

    if (guard_addr_io_tgid) {
        rc = ksu_inline_hook_install(&guard_io_tgid_hook, guard_addr_io_tgid, (void *)guard_io_tgid_wrap,
                                     guard_io_tgid_tramp, "proc_tgid_io_accounting");
        if (rc)
            pr_warn("selinux_hide_guard: hook %s failed: %d\n", names[0], rc);
    }
    if (guard_addr_io_tid) {
        rc = ksu_inline_hook_install(&guard_io_tid_hook, guard_addr_io_tid, (void *)guard_io_tid_wrap,
                                     guard_io_tid_tramp, "proc_tid_io_accounting");
        if (rc)
            pr_warn("selinux_hide_guard: hook %s failed: %d\n", names[1], rc);
    }
}

static void guard_unregister_io_probes(void)
{
    if (guard_io_tid_hook.active)
        ksu_inline_hook_remove(&guard_io_tid_hook, "proc_tid_io_accounting");
    if (guard_io_tgid_hook.active)
        ksu_inline_hook_remove(&guard_io_tgid_hook, "proc_tgid_io_accounting");
}

#else

static void guard_register_io_probes(void)
{
}

static void guard_unregister_io_probes(void)
{
}

#endif /* (__aarch64__ || __x86_64__) */

void __init ksu_selinux_hide_guard_init(void)
{
    int ret;

    guard_install_map_hooks();
    guard_register_io_probes();

    ret = ksu_lsm_hook(&guard_getprocattr_hook);
    if (ret)
        pr_warn("selinux_hide_guard: getprocattr hook failed: %d\n", ret);
    ret = ksu_lsm_hook(&guard_ptrace_access_hook);
    if (ret)
        pr_warn("selinux_hide_guard: ptrace_access_check hook failed: %d\n", ret);
}

void __exit ksu_selinux_hide_guard_exit(void)
{
    ksu_lsm_unhook(&guard_ptrace_access_hook);
    ksu_lsm_unhook(&guard_getprocattr_hook);
    guard_unregister_io_probes();
    guard_restore_map_hooks();
    synchronize_rcu();
}
