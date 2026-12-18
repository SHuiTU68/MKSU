// SPDX-License-Identifier: GPL-2.0-only
/*
 * Dynamic manager: a manager package/certificate that can be registered at
 * runtime (normally by ksud) in addition to the static manager compiled into
 * the kernel.  Based on the design of BakaSU/FinaSU dynamic managers.
 */
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/mutex.h>
#include <linux/string.h>
#include <linux/types.h>

#include "feature/dynamic_manager.h"
#include "klog.h" // IWYU pragma: keep
#include "manager/throne_tracker.h"

#define KSU_DYNAMIC_MANAGER_CERT_MIN 0x100
#define KSU_DYNAMIC_MANAGER_CERT_MAX 0x1000
#define KSU_DYNAMIC_MANAGER_HASH_LEN 64
#define KSU_DYNAMIC_MANAGER_PACKAGE_LEN 128

static DEFINE_MUTEX(ksu_dynamic_manager_lock);
static bool ksu_dm_configured;
static unsigned int ksu_dm_size;
static char ksu_dm_hash[KSU_DYNAMIC_MANAGER_HASH_LEN + 1];
static char ksu_dm_package[KSU_DYNAMIC_MANAGER_PACKAGE_LEN];

bool ksu_dynamic_manager_is_configured(void)
{
    return READ_ONCE(ksu_dm_configured);
}

bool ksu_dynamic_manager_match_size(unsigned int size)
{
    return READ_ONCE(ksu_dm_configured) && ksu_dm_size == size;
}

bool ksu_dynamic_manager_match_hash(const char *hash)
{
    return READ_ONCE(ksu_dm_configured) && hash && strcmp(ksu_dm_hash, hash) == 0;
}

bool ksu_dynamic_manager_package_matches(const char *package)
{
    return READ_ONCE(ksu_dm_configured) && package && strcmp(ksu_dm_package, package) == 0;
}

static bool ksu_dm_hash_valid(const __u8 *hash)
{
    int i;

    for (i = 0; i < KSU_DYNAMIC_MANAGER_HASH_LEN; i++) {
        char c = (char)hash[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            return false;
    }
    return true;
}

int ksu_handle_dynamic_manager(struct ksu_dynamic_manager_cmd *cmd)
{
    int ret = 0;

    if (!cmd)
        return -EINVAL;

    mutex_lock(&ksu_dynamic_manager_lock);

    switch (cmd->operation) {
    case DYNAMIC_MANAGER_OP_SET:
        if (cmd->size < KSU_DYNAMIC_MANAGER_CERT_MIN || cmd->size > KSU_DYNAMIC_MANAGER_CERT_MAX) {
            pr_err("dynamic_manager: invalid certificate size %u\n", cmd->size);
            ret = -EINVAL;
            break;
        }
        if (!ksu_dm_hash_valid(cmd->hash)) {
            pr_err("dynamic_manager: invalid hash\n");
            ret = -EINVAL;
            break;
        }
        cmd->package[KSU_DYNAMIC_MANAGER_PACKAGE_LEN - 1] = '\0';
        if (cmd->package[0] == '\0') {
            pr_err("dynamic_manager: empty package\n");
            ret = -EINVAL;
            break;
        }
        memcpy(ksu_dm_hash, cmd->hash, KSU_DYNAMIC_MANAGER_HASH_LEN);
        ksu_dm_hash[KSU_DYNAMIC_MANAGER_HASH_LEN] = '\0';
        strscpy(ksu_dm_package, (const char *)cmd->package, sizeof(ksu_dm_package));
        ksu_dm_size = cmd->size;
        WRITE_ONCE(ksu_dm_configured, true);
        pr_info("dynamic_manager: registered package %s, size %u\n", ksu_dm_package, ksu_dm_size);
        break;
    case DYNAMIC_MANAGER_OP_GET:
        if (!ksu_dm_configured) {
            ret = -ENODATA;
            break;
        }
        cmd->size = ksu_dm_size;
        memset(cmd->hash, 0, KSU_DYNAMIC_MANAGER_HASH_LEN);
        memcpy(cmd->hash, ksu_dm_hash, KSU_DYNAMIC_MANAGER_HASH_LEN);
        memset(cmd->package, 0, KSU_DYNAMIC_MANAGER_PACKAGE_LEN);
        strscpy((char *)cmd->package, ksu_dm_package, KSU_DYNAMIC_MANAGER_PACKAGE_LEN);
        break;
    case DYNAMIC_MANAGER_OP_WIPE:
        memset(ksu_dm_hash, 0, sizeof(ksu_dm_hash));
        memset(ksu_dm_package, 0, sizeof(ksu_dm_package));
        ksu_dm_size = 0;
        WRITE_ONCE(ksu_dm_configured, false);
        break;
    default:
        ret = -EINVAL;
        break;
    }

    mutex_unlock(&ksu_dynamic_manager_lock);

    if (ret == 0 && (cmd->operation == DYNAMIC_MANAGER_OP_SET || cmd->operation == DYNAMIC_MANAGER_OP_WIPE)) {
        // Rescan /data/app so the newly registered (or removed) manager is crowned.
        track_throne(false);
    }

    return ret;
}
