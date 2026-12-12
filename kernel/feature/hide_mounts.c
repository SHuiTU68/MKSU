// SPDX-License-Identifier: GPL-2.0-only
/*
 * Hidden mount records: skip the "show" helpers of /proc/self/mounts and
 * /proc/self/mountinfo when the mount root lives under /data/adb, so
 * module mounts do not leak to app processes.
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
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/version.h>
#include <asm/ptrace.h>

#include "arch.h"
#include "klog.h" // IWYU pragma: keep
#include "policy/feature.h"

#include "hide_mounts.h"

static bool hide_mounts_enabled = true;

#if defined(__aarch64__) && IS_ENABLED(CONFIG_KPROBES)
static bool mount_should_hide(struct vfsmount *mnt)
{
    struct path path;
    char *buf;
    char *p;
    bool hide = false;

    if (!mnt || !mnt->mnt_root) {
        return false;
    }

    path.mnt = mnt;
    path.dentry = mnt->mnt_root;

    buf = __getname();
    if (!buf) {
        return false;
    }

    p = d_path(&path, buf, PATH_MAX);
    if (!IS_ERR(p)) {
        hide = strncmp(p, "/data/adb/", 10) == 0;
    }

    __putname(buf);
    return hide;
}

static int hide_mounts_pre_handler(struct kprobe *p, struct pt_regs *regs)
{
    if (!hide_mounts_enabled) {
        return 0;
    }
    /* su and system processes keep the real view */
    if (current_uid().val == 0) {
        return 0;
    }
    if (!mount_should_hide((struct vfsmount *)regs->regs[1])) {
        return 0;
    }

    /* Pretend the show helper returned 0 without printing anything. */
    regs->pc = regs->regs[30];
    regs->regs[0] = 0;
    return 1;
}

static struct kprobe hide_mount_probes[3] = {
    { .symbol_name = "show_mountinfo" },
    { .symbol_name = "show_vfsmnt" },
    { .symbol_name = "show_vfsstat" },
};

static bool hide_mount_probe_registered[3];

static void hide_mounts_register_probes(void)
{
    int i;

    for (i = 0; i < ARRAY_SIZE(hide_mount_probes); i++) {
        struct kprobe *kp = &hide_mount_probes[i];

        kp->pre_handler = hide_mounts_pre_handler;
        if (register_kprobe(kp)) {
            pr_warn("hide_mounts: failed to register kprobe on %s\n",
                    kp->symbol_name);
            continue;
        }
        hide_mount_probe_registered[i] = true;
    }
}

static void hide_mounts_unregister_probes(void)
{
    int i;

    for (i = 0; i < ARRAY_SIZE(hide_mount_probes); i++) {
        if (!hide_mount_probe_registered[i]) {
            continue;
        }
        unregister_kprobe(&hide_mount_probes[i]);
        hide_mount_probe_registered[i] = false;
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
