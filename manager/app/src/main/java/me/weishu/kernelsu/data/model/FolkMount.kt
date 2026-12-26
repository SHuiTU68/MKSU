package me.weishu.kernelsu.data.model

import androidx.compose.runtime.Immutable
import org.json.JSONObject

/**
 * User-selected mount mode, mirroring the tokens accepted by
 * `ksud mount set-mode`.
 */
enum class FolkMountMode(val token: String) {
    AUTO("auto"),
    BUILTIN("builtin"),
    METAMODULE("metamodule"),
    OFF("off");

    companion object {
        fun fromToken(token: String?): FolkMountMode? =
            entries.firstOrNull { it.token == token }
    }
}

/**
 * Provider that actually performs module mounting, mirroring the `builtin` /
 * `metamodule` tokens emitted by `ksud mount status`.
 */
enum class FolkMountProvider(val token: String) {
    BUILTIN("builtin"),
    METAMODULE("metamodule"),
    NONE("none");

    companion object {
        fun fromToken(token: String?): FolkMountProvider? =
            entries.firstOrNull { it.token == token }
    }
}

/** Decoded `ksud mount status --json` payload. */
@Immutable
data class FolkMountStatus(
    val configuredMode: FolkMountMode,
    val nextProvider: FolkMountProvider?,
    val metamoduleId: String?,
    val metamoduleEnabled: Boolean,
    val bootId: String?,
    val bootProvider: FolkMountProvider?,
    val bootResult: String,
    val targetCount: Int?,
    val bootWarning: String?,
    val bootWarningCode: String? = null,
    val error: String?,
) {
    val isBuiltinSelected: Boolean
        get() = configuredMode == FolkMountMode.BUILTIN ||
            (configuredMode == FolkMountMode.AUTO && nextProvider != FolkMountProvider.METAMODULE)

    companion object {
        const val SCHEMA_VERSION = 2
        private const val OLDEST_SCHEMA_VERSION = 1

        fun fromJson(json: JSONObject): FolkMountStatus {
            val schema = json.optInt("schema_version", -1)
            check(schema in OLDEST_SCHEMA_VERSION..SCHEMA_VERSION) {
                "unsupported folk mount schema_version $schema"
            }
            val configuredMode = FolkMountMode.fromToken(json.optStringOrNull("configured_mode"))
                ?: error("folk mount status has no valid configured_mode")
            return FolkMountStatus(
                configuredMode = configuredMode,
                nextProvider = FolkMountProvider.fromToken(json.optStringOrNull("next_provider")),
                metamoduleId = json.optStringOrNull("metamodule_id"),
                metamoduleEnabled = json.optBoolean("metamodule_enabled", false),
                bootId = json.optStringOrNull("boot_id"),
                bootProvider = FolkMountProvider.fromToken(json.optStringOrNull("boot_provider")),
                bootResult = json.optString("boot_result", "unknown"),
                targetCount = json.optIntOrNull("target_count"),
                bootWarning = json.optStringOrNull("boot_warning"),
                bootWarningCode = json.optStringOrNull("boot_warning_code"),
                error = json.optStringOrNull("error"),
            )
        }
    }
}

private fun JSONObject.optStringOrNull(key: String): String? =
    if (isNull(key)) null else optString(key, "").takeIf { it.isNotEmpty() }

private fun JSONObject.optIntOrNull(key: String): Int? =
    if (isNull(key)) null else optInt(key, 0)
