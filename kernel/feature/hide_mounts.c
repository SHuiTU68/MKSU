// SPDX-License-Identifier: GPL-2.0-only
/*
 * Hidden mount records: when an app process reads /proc/self/mounts,
 * /proc/self/mountinfo or /proc/self/mountstats, drop the entries that belong
 * to the root solution (module mounts under /data/adb, magisk/zygisk dirs),
 * so module mounts do not leak to app processes.
 *
 * Implemented by patching the proc mount files: the `open` handler of the
 * three proc_mount* file_operations is replaced with a wrapper that swaps the
 * seq_file show callback for a filtering one.  The filtering show callback
 * remembers the seq_file position before calling the original helper and
 * rewinds it when the just-printed record must be hidden.  Unlike the old
 * kretprobe based implementation this does not depend on kprobes or on the
 * architecture's pt_regs layout.
 */
#include <linux/cred.h>
#include <linux/dcache.h>
#include <linux/err.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/limits.h>
#include <linux/mount.h>
#include <linux/mutex.h>
#include <linux/path.h>
#include <linux/printk.h>
#include <linux/rwsem.h>
#include <linux/sched.h>
#include <linux/seq_file.h>
#include <linux/string.h>

#include "klog.h" // IWYU pragma: keep
#include "feature/kernel_umount.h"
#include "feature/selinux_hide.h"
#include "hook/patch_memory.h"
#include "infra/symbol_resolver.h"
#include "policy/allowlist.h"
#include "policy/feature.h"

#include "hide_mounts.h"

typedef int (*hide_mounts_open_fn)(struct inode *, struct file *);
typedef int (*hide_mounts_show_fn)(struct seq_file *, struct vfsmount *);

struct hide_mounts_proc_mounts {
    struct mnt_namespace *ns;
    struct path root;
    hide_mounts_show_fn show;
};

enum hide_mounts_format {
    HIDE_MOUNTS_FORMAT_MOUNTS,
    HIDE_MOUNTS_FORMAT_MOUNTINFO,
    HIDE_MOUNTS_FORMAT_MOUNTSTATS,
};

struct hide_mounts_hook {
    const char *name;
    struct file_operations *ops;
    hide_mounts_show_fn original_show;
    hide_mounts_show_fn filtered_show;
    hide_mounts_open_fn *open_slot;
    hide_mounts_open_fn original_open;
    bool patched;
};

static DEFINE_MUTEX(hide_mounts_mutex);
static bool hide_mounts_enabled;
static struct hide_mounts_hook hide_mounts_hooks[3];

static int __nocfi hide_mounts_call_show(hide_mounts_show_fn show, struct seq_file *m, struct vfsmount *mnt)
{
    return show(m, mnt);
}

static int __nocfi hide_mounts_call_open(hide_mounts_open_fn open, struct inode *inode, struct file *file)
{
    return open(inode, file);
}

static bool hide_mounts_char_equal(char a, char b)
{
    if (a >= 'A' && a <= 'Z')
        a += 'a' - 'A';
    if (b >= 'A' && b <= 'Z')
        b += 'a' - 'A';
    return a == b;
}

static bool hide_mounts_has_marker(const char *text, size_t len)
{
    static const char *const markers[] = {
        "/adb/", "/data/adb", "kernelsu", "magisk", "zygisk", "/debug_ramdisk", "MagicMount", "FolkMount",
    };
    unsigned int i;

    for (i = 0; i < ARRAY_SIZE(markers); i++) {
        size_t marker_len = strlen(markers[i]);
        size_t pos;

        if (!marker_len || marker_len > len)
            continue;
        for (pos = 0; pos + marker_len <= len; pos++) {
            size_t j;

            for (j = 0; j < marker_len; j++) {
                if (!hide_mounts_char_equal(text[pos + j], markers[i][j]))
                    break;
            }
            if (j == marker_len)
                return true;
        }
    }
    return false;
}

static bool hide_mounts_has_root_marker(struct vfsmount *mnt)
{
    char path[512];
    char *root;

    if (!mnt || !mnt->mnt_root || IS_ROOT(mnt->mnt_root))
        return false;

    root = dentry_path_raw(mnt->mnt_root, path, sizeof(path));
    return !IS_ERR(root) && hide_mounts_has_marker(root, strlen(root));
}

static const char *hide_mounts_token(const char *p, const char *end, unsigned int index, size_t *len)
{
    unsigned int field = 0;

    while (p < end) {
        const char *start;

        while (p < end && (*p == ' ' || *p == '\t' || *p == '\n'))
            p++;
        if (p == end)
            break;
        start = p;
        while (p < end && *p != ' ' && *p != '\t' && *p != '\n')
            p++;
        if (field++ == index) {
            *len = p - start;
            return start;
        }
    }
    return NULL;
}

static const char *hide_mounts_find(const char *text, size_t len, const char *needle)
{
    size_t needle_len = strlen(needle);
    size_t i;

    if (needle_len > len)
        return NULL;
    for (i = 0; i + needle_len <= len; i++) {
        if (!memcmp(text + i, needle, needle_len))
            return text + i;
    }
    return NULL;
}

static const char *hide_mounts_mountpoint(const char *text, size_t len, enum hide_mounts_format format,
                                          size_t *field_len)
{
    const char *end = text + len;

    switch (format) {
    case HIDE_MOUNTS_FORMAT_MOUNTS:
        return hide_mounts_token(text, end, 1, field_len);
    case HIDE_MOUNTS_FORMAT_MOUNTINFO:
        return hide_mounts_token(text, end, 4, field_len);
    case HIDE_MOUNTS_FORMAT_MOUNTSTATS: {
        const char *mounted_on = hide_mounts_find(text, len, " mounted on ");

        if (!mounted_on)
            return NULL;
        return hide_mounts_token(mounted_on + strlen(" mounted on "), end, 0, field_len);
    }
    }
    return NULL;
}

static int hide_mounts_octal(char c)
{
    if (c >= '0' && c <= '7')
        return c - '0';
    return -1;
}

static bool hide_mounts_path_equal(const char *field, size_t field_len, const char *path)
{
    size_t i = 0, j = 0;

    while (i < field_len) {
        char c = field[i++];

        if (c == '\\' && i + 2 < field_len) {
            int a = hide_mounts_octal(field[i]);
            int b = hide_mounts_octal(field[i + 1]);
            int d = hide_mounts_octal(field[i + 2]);

            if (a >= 0 && b >= 0 && d >= 0) {
                c = (char)((a << 6) | (b << 3) | d);
                i += 3;
            }
        }
        if (path[j++] != c)
            return false;
    }
    return path[j] == '\0';
}

static bool hide_mounts_in_umount_list(const char *mountpoint, size_t len)
{
    struct mount_entry *entry;
    bool found = false;

    // The show callback runs under namespace_sem(R); the umount path takes
    // mount_list_lock(R) then namespace_sem(W). Blocking here would complete
    // that cycle once a mount_list writer queues, so skip on contention.
    if (!down_read_trylock(&mount_list_lock))
        return false;

    list_for_each_entry (entry, &mount_list, list) {
        if (entry->umountable && hide_mounts_path_equal(mountpoint, len, entry->umountable)) {
            found = true;
            break;
        }
    }
    up_read(&mount_list_lock);
    return found;
}

extern bool ksu_magic_hide_decoy_line(const char *text, size_t len);

static bool hide_mounts_record_hidden(struct seq_file *m, size_t start, enum hide_mounts_format format,
                                      struct vfsmount *mnt)
{
    const char *text = m->buf + start;
    const char *mountpoint;
    size_t len = m->count - start;
    size_t mountpoint_len;

    /* magic_hide already replaced this row with a gap-free decoy line. */
    if (ksu_magic_hide_decoy_line(text, len))
        return false;
    if (hide_mounts_has_marker(text, len))
        return true;

    mountpoint = hide_mounts_mountpoint(text, len, format, &mountpoint_len);
    if (mountpoint && hide_mounts_in_umount_list(mountpoint, mountpoint_len))
        return true;

    return hide_mounts_has_root_marker(mnt);
}

static int hide_mounts_show(struct seq_file *m, struct vfsmount *mnt, enum hide_mounts_format format,
                            hide_mounts_show_fn original)
{
    size_t start = m->count;
    int ret = hide_mounts_call_show(original, m, mnt);

    if (ret || seq_has_overflowed(m))
        return ret;
    if (m->count >= start && hide_mounts_record_hidden(m, start, format, mnt))
        m->count = start;
    return 0;
}

static int hide_mounts_show_mounts(struct seq_file *m, struct vfsmount *mnt)
{
    return hide_mounts_show(m, mnt, HIDE_MOUNTS_FORMAT_MOUNTS, hide_mounts_hooks[0].original_show);
}

static int hide_mounts_show_mountinfo(struct seq_file *m, struct vfsmount *mnt)
{
    return hide_mounts_show(m, mnt, HIDE_MOUNTS_FORMAT_MOUNTINFO, hide_mounts_hooks[1].original_show);
}

static int hide_mounts_show_mountstats(struct seq_file *m, struct vfsmount *mnt)
{
    return hide_mounts_show(m, mnt, HIDE_MOUNTS_FORMAT_MOUNTSTATS, hide_mounts_hooks[2].original_show);
}

static bool hide_mounts_should_filter(void)
{
    uid_t uid = current_uid().val;
    bool isolated = is_isolated_process(uid);

    /* Only apps that would have their modules unmounted get the filtered
     * view; isolated processes and normal app processes are both covered,
     * and enabling SELinux hiding also enables the filtered view. */
    return (is_appuid(uid) || isolated) && (isolated || ksu_selinux_hide_effective() || ksu_uid_should_umount(uid));
}

static int hide_mounts_open(struct inode *inode, struct file *file, unsigned int index)
{
    struct hide_mounts_hook *hook = &hide_mounts_hooks[index];
    struct hide_mounts_proc_mounts *mounts;
    struct seq_file *m;
    int ret;

    ret = hide_mounts_call_open(hook->original_open, inode, file);
    if (ret)
        return ret;
    if (!(smp_load_acquire(&hide_mounts_enabled) || ksu_selinux_hide_effective()) || !file->private_data)
        return 0;

    m = file->private_data;
    mounts = m->private;
    if (!mounts || READ_ONCE(mounts->show) != hook->original_show) {
        pr_warn_once("hide_mounts: proc_mounts layout changed for %s\n", hook->name);
        return 0;
    }
    if (hide_mounts_should_filter())
        WRITE_ONCE(mounts->show, hook->filtered_show);
    return 0;
}

static int hide_mounts_open_mounts(struct inode *inode, struct file *file)
{
    return hide_mounts_open(inode, file, 0);
}

static int hide_mounts_open_mountinfo(struct inode *inode, struct file *file)
{
    return hide_mounts_open(inode, file, 1);
}

static int hide_mounts_open_mountstats(struct inode *inode, struct file *file)
{
    return hide_mounts_open(inode, file, 2);
}

static hide_mounts_open_fn hide_mounts_open_wrapper(unsigned int index)
{
    static const hide_mounts_open_fn wrappers[] = {
        hide_mounts_open_mounts,
        hide_mounts_open_mountinfo,
        hide_mounts_open_mountstats,
    };

    return wrappers[index];
}

static int hide_mounts_install_hooks(void)
{
    unsigned int i;

    for (i = 0; i < ARRAY_SIZE(hide_mounts_hooks); i++) {
        struct hide_mounts_hook *hook = &hide_mounts_hooks[i];
        hide_mounts_open_fn wrapper = hide_mounts_open_wrapper(i);
        int ret;

        if (hook->patched)
            continue;
        hook->original_open = READ_ONCE(*hook->open_slot);
        if (!hook->original_open) {
            pr_err("hide_mounts: %s has no open handler\n", hook->name);
            return -ENOSYS;
        }
        ret = ksu_patch_text(hook->open_slot, &wrapper, sizeof(wrapper), KSU_PATCH_TEXT_FLUSH_DCACHE);
        if (ret) {
            pr_err("hide_mounts: failed to patch %s: %d\n", hook->name, ret);
            return ret;
        }
        hook->patched = true;
    }
    return 0;
}

static int hide_mounts_restore_hooks(void)
{
    int error = 0;
    unsigned int i;

    for (i = 0; i < ARRAY_SIZE(hide_mounts_hooks); i++) {
        struct hide_mounts_hook *hook = &hide_mounts_hooks[i];
        int ret;

        if (!hook->patched)
            continue;
        if (READ_ONCE(*hook->open_slot) != hide_mounts_open_wrapper(i)) {
            pr_warn("hide_mounts: %s open slot was replaced externally\n", hook->name);
            hook->patched = false;
            continue;
        }
        ret = ksu_patch_text(hook->open_slot, &hook->original_open, sizeof(hook->original_open),
                             KSU_PATCH_TEXT_FLUSH_DCACHE);
        if (ret) {
            pr_err("hide_mounts: failed to restore %s: %d\n", hook->name, ret);
            error = error ?: ret;
            continue;
        }
        hook->patched = false;
    }
    return error;
}

static int hide_mounts_resolve_symbols(void)
{
    static const char *const names[] = {
        "show_vfsmnt",
        "show_mountinfo",
        "show_vfsstat",
        "proc_mounts_operations",
        "proc_mountinfo_operations",
        "proc_mountstats_operations",
    };
    unsigned long addrs[ARRAY_SIZE(names)];
    int found = ksu_lookup_kernel_symbols(names, addrs, ARRAY_SIZE(names));
    unsigned int i;

    if (found != ARRAY_SIZE(names)) {
        pr_err("hide_mounts: symbol lookup failed: %d/%zu\n", found, ARRAY_SIZE(names));
        return found < 0 ? found : -ENOSYS;
    }

    for (i = 0; i < ARRAY_SIZE(names); i++) {
        if (!addrs[i]) {
            pr_err("hide_mounts: missing symbol %s\n", names[i]);
            return -ENOSYS;
        }
    }

    hide_mounts_hooks[0].name = names[0];
    hide_mounts_hooks[0].original_show = (hide_mounts_show_fn)addrs[0];
    hide_mounts_hooks[0].filtered_show = hide_mounts_show_mounts;
    hide_mounts_hooks[0].ops = (struct file_operations *)addrs[3];
    hide_mounts_hooks[0].open_slot = &hide_mounts_hooks[0].ops->open;

    hide_mounts_hooks[1].name = names[1];
    hide_mounts_hooks[1].original_show = (hide_mounts_show_fn)addrs[1];
    hide_mounts_hooks[1].filtered_show = hide_mounts_show_mountinfo;
    hide_mounts_hooks[1].ops = (struct file_operations *)addrs[4];
    hide_mounts_hooks[1].open_slot = &hide_mounts_hooks[1].ops->open;

    hide_mounts_hooks[2].name = names[2];
    hide_mounts_hooks[2].original_show = (hide_mounts_show_fn)addrs[2];
    hide_mounts_hooks[2].filtered_show = hide_mounts_show_mountstats;
    hide_mounts_hooks[2].ops = (struct file_operations *)addrs[5];
    hide_mounts_hooks[2].open_slot = &hide_mounts_hooks[2].ops->open;
    return 0;
}

static int hide_mounts_feature_get(u64 *value)
{
    *value = READ_ONCE(hide_mounts_enabled) ? 1 : 0;
    return 0;
}

static int hide_mounts_feature_set(u64 value)
{
    bool enable = value != 0;
    int ret = 0;

    mutex_lock(&hide_mounts_mutex);
    if (enable) {
        if (!smp_load_acquire(&hide_mounts_enabled)) {
            ret = hide_mounts_resolve_symbols();
            if (!ret)
                ret = hide_mounts_install_hooks();
            if (!ret) {
                smp_store_release(&hide_mounts_enabled, true);
            } else {
                hide_mounts_restore_hooks();
                synchronize_rcu();
            }
        }
    } else if (smp_load_acquire(&hide_mounts_enabled)) {
        smp_store_release(&hide_mounts_enabled, false);
        ret = hide_mounts_restore_hooks();
        synchronize_rcu();
    }
    mutex_unlock(&hide_mounts_mutex);
    pr_info("hide_mounts: set to %d (ret %d)\n", enable, ret);
    return ret;
}

static const struct ksu_feature_handler hide_mounts_handler = {
    .feature_id = KSU_FEATURE_HIDE_MOUNTS,
    .name = "hide_mounts",
    .get_handler = hide_mounts_feature_get,
    .set_handler = hide_mounts_feature_set,
};

void __init ksu_hide_mounts_init(void)
{
    if (ksu_register_feature_handler(&hide_mounts_handler)) {
        pr_err("Failed to register hide_mounts feature handler\n");
    }
}

void __exit ksu_hide_mounts_exit(void)
{
    mutex_lock(&hide_mounts_mutex);
    if (smp_load_acquire(&hide_mounts_enabled)) {
        smp_store_release(&hide_mounts_enabled, false);
        hide_mounts_restore_hooks();
        synchronize_rcu();
    }
    mutex_unlock(&hide_mounts_mutex);
    ksu_unregister_feature_handler(KSU_FEATURE_HIDE_MOUNTS);
}
