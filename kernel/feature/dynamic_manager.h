/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __KSU_H_DYNAMIC_MANAGER
#define __KSU_H_DYNAMIC_MANAGER

#include <linux/types.h>
#include "uapi/supercall.h"

int ksu_handle_dynamic_manager(struct ksu_dynamic_manager_cmd *cmd);

bool ksu_dynamic_manager_is_configured(void);
bool ksu_dynamic_manager_match_size(unsigned int size);
bool ksu_dynamic_manager_match_hash(const char *hash);
bool ksu_dynamic_manager_package_matches(const char *package);

#endif /* __KSU_H_DYNAMIC_MANAGER */
