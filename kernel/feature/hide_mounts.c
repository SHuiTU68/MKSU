// SPDX-License-Identifier: GPL-2.0-only
/*
 * Hidden mount records: when an app process reads /proc/self/mounts,
 * /proc/self/mountinfo or /proc/self/mountstats, drop the entries that belong
 * to the root solution (module mounts under /data/adb, magisk/zygisk dirs),
 * so module mounts do not leak to app processes.
 *
 * Implemented with kretprobes on the show helpers: the entry handler decides
 * whether the mount must be hidden and remembers the seq_file position, the
 * return handler rewinds the seq_file to that position, discarding whatever
 * the helper printed.
 */
#include <linux/cred.h>
#include <linux/dcache.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/kprobes.h>
#include <linux/limits.h>
#include <linux/mount.h>
#include <linux/namei.h>
#include <linux/path.h>
#include <linux/ptrace.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/version.h>
#include <asm/ptrace.h>

#include "arch.h"
#include "klog.h" // IWYU pragma: keep
#include "policy/allowlist.h"
#include "policy/feature.h"

#include "hide_mounts.h"

static bool hide_mounts_enabled = false;

#if defined(__aarch64__) && IS_ENABLED(CONFIG_KPROBES)
struct hide_mount_ctx {
    struct seq_file *m;
    size_t count;
    bool hide;
};

static char lower_ascii(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return c + ('a' - 'A');
    }
    return c;
}

static bool text_has_marker(const char *text, size_t len, const char *marker)
{
    size_t marker_len = strlen(marker);
    size_t i, j;

    if (!marker_len || marker_len > len) {
        return false;
    }
    for (i = 0; i + marker_len <= len; i++) {
        for (j = 0; j < marker_len; j++) {
            if (lower_ascii(text[i + j]) != lower_ascii(marker[j])) {
                break;
            }
        }
        if (j == marker_len) {
            return true;
        }
    }
    return false;
}

static bool path_is_sensitive(const char *path)
{
    static const char *const markers[] = {
        "/data/adb", "/adb/", "magisk", "zygisk", "kernelsu", "debug_ramdisk",
    };
    size_t len = strlen(path);
    int i;

    for (i = 0; i < (int)ARRAY_SIZE(markers); i++) {
        if (text_has_marker(path, len, markers[i])) {
            return true;
        }
    }
    return false;
}

static bool mount_should_hide(struct vfsmount *mnt)
{
    struct path path;
    char *buf;
    char *p;
    bool hide = false;

    if (!mnt || !mnt->mnt_root || IS_ROOT(mnt->mnt_root)) {
        return false;
    }

    path.mnt = mnt;
    path.dentry = mnt->mnt_root;

    buf = __getname();
    if (!buf) {
        return false;
    }

    p = d_path(&path, buf, PATH_MAX);
    if (!IS_ERR(p) && p[0] == '/') {
        hide = path_is_sensitive(p);
    }

    __putname(buf);
    return hide;
}

static bool hide_mounts_should_filter(void)
{
    uid_t uid = current_uid().val;
    bool isolated = is_isolated_process(uid);

    /* Only apps that would have their modules unmounted get the filtered
     * view; isolated processes and normal app processes are both covered. */
    return (is_appuid(uid) || isolated) && (isolated || ksu_uid_should_umount(uid));
}

static int hide_mounts_entry(struct kretprobe_instance *ri, struct pt_regs *regs)
{
    struct seq_file *m = (struct seq_file *)regs->regs[0];
    struct hide_mount_ctx *ctx = (struct hide_mount_ctx *)ri->data;

    if (!hide_mounts_enabled) {
        return 0;
    }
    if (!hide_mounts_should_filter()) {
        return 0;
    }
    if (!m || !mount_should_hide((struct vfsmount *)regs->regs[1])) {
        return 0;
    }

    ctx->m = m;
    ctx->count = m->count;
    ctx->hide = true;
    return 1;
}

static int hide_mounts_ret(struct kretprobe_instance *ri, struct pt_regs *regs)
{
    struct hide_mount_ctx *ctx = (struct hide_mount_ctx *)ri->data;

    if (ctx->hide && ctx->m) {
        ctx->m->count = ctx->count;
    }
    return 0;
}

#define HIDE_MOUNT_MAXACTIVE 32
#define HIDE_MOUNT_KRS 3

static struct kretprobe hide_mount_krs[HIDE_MOUNT_KRS] = {
    {
        .kp = { .symbol_name = "show_mountinfo" },
        .entry_handler = hide_mounts_entry,
        .handler = hide_mounts_ret,
        .data_size = sizeof(struct hide_mount_ctx),
        .maxactive = HIDE_MOUNT_MAXACTIVE,
    },
    {
        .kp = { .symbol_name = "show_vfsmnt" },
        .entry_handler = hide_mounts_entry,
        .handler = hide_mounts_ret,
        .data_size = sizeof(struct hide_mount_ctx),
        .maxactive = HIDE_MOUNT_MAXACTIVE,
    },
    {
        .kp = { .symbol_name = "show_vfsstat" },
        .entry_handler = hide_mounts_entry,
        .handler = hide_mounts_ret,
        .data_size = sizeof(struct hide_mount_ctx),
        .maxactive = HIDE_MOUNT_MAXACTIVE,
    },
};

static bool hide_mount_kr_registered[HIDE_MOUNT_KRS];

static void hide_mounts_register_probes(void)
{
    int i;

    for (i = 0; i < HIDE_MOUNT_KRS; i++) {
        struct kretprobe *kr = &hide_mount_krs[i];

        if (register_kretprobe(kr)) {
            pr_warn("hide_mounts: kretprobe %s failed\n", kr->kp.symbol_name);
            continue;
        }
        hide_mount_kr_registered[i] = true;
    }
}

static void hide_mounts_unregister_probes(void)
{
    int i;

    for (i = 0; i < HIDE_MOUNT_KRS; i++) {
        if (!hide_mount_kr_registered[i]) {
            continue;
        }
        unregister_kretprobe(&hide_mount_krs[i]);
        hide_mount_kr_registered[i] = false;
    }
}
#else
static void hide_mounts_register_probes(void)
{
}

static void hide_mounts_unregister_probes(void)
{
}
#endif

static int hide_mounts_feature_get(u64 *value)
{
    *value = hide_mounts_enabled ? 1 : 0;
    return 0;
}

static int hide_mounts_feature_set(u64 value)
{
    hide_mounts_enabled = value != 0;
    pr_info("hide_mounts: set to %d\n", hide_mounts_enabled);
    return 0;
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
    hide_mounts_register_probes();
}

void __exit ksu_hide_mounts_exit(void)
{
    hide_mounts_unregister_probes();
    ksu_unregister_feature_handler(KSU_FEATURE_HIDE_MOUNTS);
}
