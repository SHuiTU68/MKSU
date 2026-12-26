//! Switchable built-in module mounting based on SHuiTU68/magic_mount.
//!
//! The Rust engine builds one merged view of `/data/adb/modules`, mounts it
//! through a root-only tmpfs workspace, publishes the resulting mount records
//! to the in-kernel magic_hide core, and registers covered targets in the
//! KernelSU umount list. A durable per-boot guard and lock keep concurrent or
//! repeated boot runs from stacking mounts.

use std::fs;
use std::io::Write;
use std::path::Path;

use anyhow::{Context, Result, bail};
use log::{info, warn};
use rustix::fs::{FlockOperation, flock};
use serde_json::json;

use crate::defs;
use crate::mount_flow::{MountFailure, MountPaths, ProviderRun, RuntimeRecord};
pub use crate::mount_flow::{MountMode, MountOutcome, Provider};
use crate::mount_guard;

/// Read the configured mount mode from [`defs::FOLK_MOUNT_CONFIG`].
///
/// A missing file selects [`MountMode::Auto`] for a fresh install and an upgrade
/// alike: the built-in engine injects the modules unless an enabled metamodule
/// asks for the mount stage. An unrecognised value falls back to
/// [`MountMode::Auto`] with a warning. Other I/O errors are returned so an
/// unreadable configuration never silently selects a provider.
///
/// # Errors
/// Returns an error when the configuration file exists but cannot be read.
pub fn read_mount_mode() -> Result<MountMode> {
    crate::mount_flow::read_mount_mode_at(Path::new(defs::FOLK_MOUNT_CONFIG))
}

/// Atomically persist `mode` to [`defs::FOLK_MOUNT_CONFIG`].
///
/// This only affects the next boot; it never triggers a mount or unmount.
///
/// # Errors
/// Returns an error when the directory cannot be created or the file cannot be
/// written, synced and renamed.
pub fn write_mount_mode(mode: MountMode) -> Result<()> {
    crate::mount_flow::write_mount_mode_at(Path::new(defs::FOLK_MOUNT_CONFIG), mode)
}

/// Return `(id, enabled)` for the installed metamodule, if any.
///
/// A metamodule marked with `disable` or `remove` is reported but disabled, so
/// `auto` does not select a provider that would be a no-op.
fn metamodule_state() -> (Option<String>, bool) {
    let Some(path) = crate::metamodule::get_metamodule_path() else {
        return (None, false);
    };
    let enabled =
        !path.join(defs::DISABLE_FILE_NAME).exists() && !path.join(defs::REMOVE_FILE_NAME).exists();
    let id = path
        .file_name()
        .and_then(|name| name.to_str())
        .map(ToString::to_string);
    (id, enabled)
}

/// Resolve which provider the next boot should use.
///
/// In `auto` mode an enabled metamodule wins; a disabled or removal-marked
/// metamodule is ignored so the built-in engine can take over. `builtin` and
/// `metamodule` force their provider; `off` disables module mounting.
///
/// # Errors
/// Returns an error when the configuration file exists but cannot be read.
pub fn resolve_provider() -> Result<Provider> {
    let (_, metamodule_enabled) = metamodule_state();
    crate::mount_flow::resolve_provider_at(Path::new(defs::FOLK_MOUNT_CONFIG), metamodule_enabled)
}

// ---------------------------------------------------------------------------
// Runtime record
// ---------------------------------------------------------------------------

fn current_boot_id() -> Option<String> {
    fs::read_to_string("/proc/sys/kernel/random/boot_id")
        .ok()
        .map(|value| value.trim().to_string())
}

fn write_runtime(record: &RuntimeRecord) -> Result<()> {
    crate::mount_flow::write_runtime_at(Path::new(defs::FOLK_MOUNT_RUNTIME), record)
}

fn read_runtime() -> Option<RuntimeRecord> {
    crate::mount_flow::read_runtime_at(Path::new(defs::FOLK_MOUNT_RUNTIME))
}

/// Best-effort record that this boot did not mount modules.
fn record_skipped() {
    let epoch = crate::startup_epoch::current_or_create().unwrap_or_default();
    if read_runtime().is_some_and(|record| crate::mount_flow::may_have_mounts(&record, &epoch)) {
        return;
    }
    let record = RuntimeRecord {
        boot_id: epoch.boot_id,
        generation: epoch.generation,
        provider: None,
        result: "skipped".to_string(),
        target_count: None,
        error: None,
        warning: None,
        warning_code: None,
    };
    if let Err(e) = write_runtime(&record) {
        warn!("folk mount: failed to record skipped state: {e:#}");
    }
}

/// Refuse a second run in the same boot and diagnose a `mounting` residue
/// without trying to clean unknown old mounts.
fn guard_reentrancy(boot_id: &str, generation: u64, provider: Provider) -> Result<()> {
    let Some(record) = read_runtime() else {
        return Ok(());
    };
    if boot_id.is_empty() || record.boot_id != boot_id {
        return Ok(());
    }
    if record.generation != generation {
        return Ok(());
    }
    if record.result == "mounting" {
        bail!(
            "Folk Mount left a 'mounting' record for boot {boot_id}; refusing to mount again. \
             Diagnose the residue manually (work dir / umount list) before rebooting"
        );
    }
    bail!(
        "Folk Mount already ran this boot (provider={provider}); refusing to mount again",
        provider = provider.as_str()
    );
}

/// Hold an exclusive lock on [`defs::FOLK_MOUNT_LOCK`] for the duration of one
/// mount attempt, preventing concurrent runs.
struct MountLock {
    _file: fs::File,
}

impl MountLock {
    fn acquire() -> Result<Self> {
        match fs::symlink_metadata(defs::WORKING_DIR) {
            Ok(meta) if meta.file_type().is_symlink() || !meta.is_dir() => {
                bail!("Unsafe KernelSU working directory");
            }
            Ok(_) => {}
            Err(error) if error.kind() == std::io::ErrorKind::NotFound => {
                fs::create_dir_all(defs::WORKING_DIR)
                    .with_context(|| format!("failed to create {}", defs::WORKING_DIR))?;
            }
            Err(error) => {
                return Err(error).with_context(|| format!("inspect {}", defs::WORKING_DIR));
            }
        }
        let file = fs::OpenOptions::new()
            .create(true)
            .truncate(false)
            .read(true)
            .write(true)
            .open(defs::FOLK_MOUNT_LOCK)
            .with_context(|| format!("failed to open {}", defs::FOLK_MOUNT_LOCK))?;
        flock(&file, FlockOperation::NonBlockingLockExclusive)
            .context("another Folk Mount attempt is already running")?;
        Ok(Self { _file: file })
    }
}

/// Ensure the process shares PID 1's mount namespace so mounts are visible to
/// the rest of the system. Failing to compare namespaces only warns; failing to
/// switch aborts the mount.
fn ensure_init_mnt_ns() -> Result<()> {
    let self_ns = fs::read_link("/proc/self/ns/mnt");
    let init_ns = fs::read_link("/proc/1/ns/mnt");
    match (self_ns, init_ns) {
        (Ok(current), Ok(init)) if current == init => Ok(()),
        (Ok(_), Ok(_)) => {
            info!("folk mount: switching to PID 1 mount namespace");
            crate::utils::switch_mnt_ns(1)
        }
        _ => {
            warn!("folk mount: cannot compare mount namespaces, continuing");
            Ok(())
        }
    }
}

/// Run the SHuiTU68 magic mount engine and preserve the outcome on error.
fn run_builtin() -> (MountOutcome, Option<anyhow::Error>) {
    match crate::magic_mount_engine::mount_builtin() {
        Ok(count) => (
            MountOutcome {
                provider: Provider::Builtin,
                target_count: count,
                skipped_count: 0,
                partial: false,
                residue: Vec::new(),
                noop: count == 0,
                warnings: Vec::new(),
            },
            None,
        ),
        Err(error) => (MountOutcome::failed(Provider::Builtin), Some(error)),
    }
}

/// Run the selected metamodule's mount script. A disabled metamodule or a
/// missing script is a no-op; the provider is never switched to builtin.
fn run_metamodule() -> Result<MountOutcome> {
    let mut outcome = MountOutcome::empty(Provider::Metamodule);
    let has_script = crate::metamodule::get_metamodule_path()
        .is_some_and(|path| path.join(defs::METAMODULE_MOUNT_SCRIPT).exists());
    crate::metamodule::exec_mount_script(defs::MODULE_DIR)?;
    outcome.noop = !has_script;
    Ok(outcome)
}

/// Re-publish the active built-in mount identity to the kernel after a stage
/// that may have changed the mount table. No-op for disabled/metamodule modes.
pub fn refresh_active_hide() {
    if !matches!(resolve_provider(), Ok(Provider::Builtin)) {
        return;
    }
    let Ok(epoch) = crate::startup_epoch::current_or_create() else {
        return;
    };
    if read_runtime().is_some_and(|record| crate::mount_flow::may_have_mounts(&record, &epoch)) {
        let _ = crate::mount_hide::refresh();
    }
}

/// Android built-in executor entry point.
///
/// # Errors
/// Returns an error carrying the partial outcome when any final target bind,
/// move, PRIVATE or unmount registration fails.
pub fn mount_modules() -> Result<MountOutcome> {
    let (outcome, error) = run_builtin();
    match error {
        Some(source) => Err(MountFailure { outcome, source }.into()),
        None => Ok(outcome),
    }
}

fn run_provider(provider: Provider) -> ProviderRun {
    match provider {
        Provider::Metamodule => {
            let _ = crate::mount_hide::disable();
            match run_metamodule() {
                Ok(outcome) => ProviderRun::Ok(outcome),
                Err(error) => ProviderRun::Failed {
                    outcome: MountOutcome::failed(Provider::Metamodule),
                    error,
                },
            }
        }
        Provider::Builtin => match mount_modules() {
            Ok(outcome) => ProviderRun::Ok(outcome),
            Err(error) => {
                let outcome = error.downcast_ref::<MountFailure>().map_or_else(
                    || MountOutcome::failed(Provider::Builtin),
                    |failure| failure.outcome.clone(),
                );
                ProviderRun::Failed { outcome, error }
            }
        },
        // Handled before this point: mounting is disabled for this boot.
        Provider::None => {
            let _ = crate::mount_hide::disable();
            ProviderRun::Ok(MountOutcome::empty(Provider::None))
        }
    }
}

/// Execute the provider selected by [`resolve_provider`].
///
/// Used by both cold boot (`on_post_fs_data`) and late-load. Guards against
/// concurrent runs and a second run in the same boot, validates the UAPI,
/// rejects Magisk/safe mode, and switches to PID 1's mount namespace.
///
/// # Errors
/// Returns an error when the configuration cannot be read, the environment
/// checks fail, or the selected provider fails.
pub fn mount_selected_provider() -> Result<MountOutcome> {
    if crate::utils::has_magisk() {
        warn!("folk mount: Magisk detected, skip module mount");
        record_skipped();
        return Ok(MountOutcome::empty(Provider::Builtin));
    }
    if crate::utils::is_safe_mode() {
        warn!("folk mount: safe mode, skip module mount");
        record_skipped();
        return Ok(MountOutcome::empty(Provider::Builtin));
    }
    if let Err(e) = crate::ksucalls::ensure_uapi_version_matched() {
        warn!("folk mount: {e:#}, skip module mount");
        record_skipped();
        return Ok(MountOutcome::empty(Provider::Builtin));
    }

    let _lock = MountLock::acquire()?;
    let configured = resolve_provider()?;
    let provider = configured;
    let epoch = crate::startup_epoch::current_or_create()?;
    let paths = mount_paths();
    if provider == Provider::None {
        let _ = crate::mount_hide::disable();
    } else {
        ensure_init_mnt_ns()?;
        guard_reentrancy(&epoch.boot_id, epoch.generation, provider)?;
    }

    crate::mount_flow::run_mount_flow(
        paths,
        &epoch,
        configured,
        provider,
        None,
        None,
        |_started_provider| {},
        run_provider,
    )
}

/// Where the in-flight step record lives on a device.
fn inflight_path() -> &'static Path {
    Path::new(defs::MOUNT_INFLIGHT)
}

fn mount_paths() -> MountPaths<'static> {
    MountPaths {
        runtime: Path::new(defs::FOLK_MOUNT_RUNTIME),
        inflight: Path::new(defs::MOUNT_INFLIGHT),
        log: Path::new(defs::MOUNT_LOG),
        log_max_bytes: defs::MOUNT_LOG_MAX_BYTES,
    }
}

// ---------------------------------------------------------------------------
// Status
// ---------------------------------------------------------------------------

/// Print the current Folk Mount status.
///
/// By default this emits stable `key=value` lines; with `json` it emits a single
/// JSON object whose `schema_version` is `2`. Only protocol data is written to
/// stdout; diagnostics go to stderr/log.
///
/// # Errors
/// Returns an error when writing to stdout fails.
pub fn print_status(json: bool) -> Result<()> {
    let (metamodule_id, metamodule_enabled) = metamodule_state();
    let (configured_mode, config_error) = match read_mount_mode() {
        Ok(mode) => (Some(mode), None),
        Err(e) => (None, Some(format!("{e:#}"))),
    };
    let next_provider =
        configured_mode.map(|mode| crate::mount_flow::provider_for(mode, metamodule_enabled));

    let boot_id = current_boot_id();
    let runtime = read_runtime();
    let (
        boot_id,
        boot_provider,
        boot_result,
        target_count,
        runtime_error,
        boot_warning,
        boot_warning_code,
    ) = match (&runtime, &boot_id) {
        (Some(record), Some(current)) if &record.boot_id == current => (
            Some(record.boot_id.clone()),
            record.provider.clone(),
            if record.result.is_empty() {
                "unknown".to_string()
            } else {
                record.result.clone()
            },
            record.target_count,
            record.error.clone(),
            record.warning.clone(),
            record.warning_code.clone(),
        ),
        _ => (None, None, "unknown".to_string(), None, None, None, None),
    };
    let error = config_error.or(runtime_error);

    let stdout = std::io::stdout();
    let mut out = stdout.lock();
    if json {
        writeln!(
            out,
            "{}",
            json!({
                "schema_version": 2,
                "configured_mode": configured_mode.map(MountMode::as_str),
                "next_provider": next_provider.map(Provider::as_str),
                "metamodule_id": metamodule_id,
                "metamodule_enabled": metamodule_enabled,
                "boot_id": boot_id,
                "boot_provider": boot_provider,
                "boot_result": boot_result,
                "target_count": target_count,
                "boot_warning": boot_warning,
                "boot_warning_code": boot_warning_code,
                "error": error,
            })
        )
        .context("failed to write mount status")?;
    } else {
        writeln!(out, "schema_version=2").context("failed to write mount status")?;
        writeln!(
            out,
            "configured_mode={}",
            configured_mode.map_or("", MountMode::as_str)
        )
        .context("failed to write mount status")?;
        writeln!(
            out,
            "next_provider={}",
            next_provider.map_or("", Provider::as_str)
        )
        .context("failed to write mount status")?;
        writeln!(
            out,
            "metamodule_id={}",
            metamodule_id.as_deref().unwrap_or("")
        )
        .context("failed to write mount status")?;
        writeln!(out, "metamodule_enabled={metamodule_enabled}")
            .context("failed to write mount status")?;
        writeln!(out, "boot_id={}", boot_id.as_deref().unwrap_or(""))
            .context("failed to write mount status")?;
        writeln!(
            out,
            "boot_provider={}",
            boot_provider.as_deref().unwrap_or("")
        )
        .context("failed to write mount status")?;
        writeln!(out, "boot_result={boot_result}").context("failed to write mount status")?;
        writeln!(
            out,
            "target_count={}",
            target_count.map_or_else(String::new, |count| count.to_string())
        )
        .context("failed to write mount status")?;
        writeln!(
            out,
            "boot_warning={}",
            boot_warning.as_deref().unwrap_or("")
        )
        .context("failed to write mount status")?;
        writeln!(
            out,
            "boot_warning_code={}",
            boot_warning_code.as_deref().unwrap_or("")
        )
        .context("failed to write mount status")?;
        writeln!(out, "error={}", error.as_deref().unwrap_or(""))
            .context("failed to write mount status")?;
    }
    out.flush().context("failed to flush mount status")?;
    Ok(())
}

/// Persist a new mount mode from a CLI token.
///
/// # Errors
/// Returns an error for an unknown mode token or a failed atomic write.
pub fn set_mode(mode: &str) -> Result<()> {
    let Some(parsed) = MountMode::parse(mode) else {
        bail!("invalid mount mode {mode:?}; expected one of: auto, builtin, metamodule, off");
    };
    // Asking for a mode by hand is also the retry that the guards are waiting
    // for, so a record of a step that stopped an earlier boot must not outlive
    // the request.
    let _lock = MountLock::acquire()?;
    if parsed != MountMode::Off
        && let Some(record) = mount_guard::read(inflight_path())
        && record.stage != mount_guard::Stage::Load
    {
        if record.boot_id != mount_guard::current_boot_id() {
            mount_guard::try_clear(inflight_path())?;
        } else if record.stage == mount_guard::Stage::Failed {
            mount_guard::begin(
                inflight_path(),
                mount_guard::Stage::RetryOnReboot,
                &record.provider,
                &record.detail,
                &record.boot_id,
                record.generation,
            )?;
        }
    }
    write_mount_mode(parsed)
}
