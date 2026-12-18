//! Dynamic manager: register an extra manager (package + certificate size/hash)
//! at runtime.  The kernel accepts this signature in addition to the static
//! manager compiled into the kernel.

use anyhow::{Result, anyhow};
use log::warn;

use crate::{apk_sign, defs, ksucalls};

#[derive(Clone, Debug, Default)]
pub struct Config {
    pub size: u32,
    pub hash: String,
    pub package: String,
}

fn config_path() -> String {
    format!("{}dynamic_manager.conf", defs::WORKING_DIR)
}

/// Plain-text config, one `key=value` per line:
/// `size=262`, `hash=<64 hex>`, `package=<pkg>`.
fn render(cfg: &Config) -> String {
    format!(
        "size={}\nhash={}\npackage={}\n",
        cfg.size, cfg.hash, cfg.package
    )
}

fn parse(text: &str) -> Option<Config> {
    let mut cfg = Config::default();
    for line in text.lines() {
        let line = line.trim();
        if let Some(v) = line.strip_prefix("size=") {
            cfg.size = v.trim().parse().ok()?;
        } else if let Some(v) = line.strip_prefix("hash=") {
            cfg.hash = v.trim().to_string();
        } else if let Some(v) = line.strip_prefix("package=") {
            cfg.package = v.trim().to_string();
        }
    }
    if cfg.size == 0 || cfg.hash.is_empty() || cfg.package.is_empty() {
        None
    } else {
        Some(cfg)
    }
}

pub fn get() -> Result<Option<Config>> {
    let (size, hash, package) = ksucalls::dynamic_manager_get()?;
    if size == 0 {
        return Ok(None);
    }
    Ok(Some(Config {
        size,
        hash,
        package,
    }))
}

fn apply(size: u32, hash: &str, package: &str) -> Result<()> {
    ksucalls::dynamic_manager_set(size, hash, package)
}

fn persist(cfg: &Config) -> Result<()> {
    let path = config_path();
    if let Some(dir) = std::path::Path::new(&path).parent() {
        std::fs::create_dir_all(dir)?;
    }
    std::fs::write(&path, render(cfg))?;
    Ok(())
}

pub fn set(size: u32, hash: &str, package: &str) -> Result<()> {
    apply(size, hash, package)?;
    let cfg = Config {
        size,
        hash: hash.to_string(),
        package: package.to_string(),
    };
    if let Err(e) = persist(&cfg) {
        // Do not leave a half-configured state behind
        let _ = ksucalls::dynamic_manager_clear();
        return Err(anyhow!("dynamic manager: failed to save config: {e}"));
    }
    Ok(())
}

fn package_from_apk_path(apk: &str) -> Result<String> {
    let parts: Vec<&str> = apk.split('/').filter(|s| !s.is_empty()).collect();
    let idx = parts
        .iter()
        .position(|p| *p == "base.apk")
        .ok_or_else(|| anyhow!("cannot find base.apk in path: {apk}"))?;
    let dir = parts
        .get(
            idx.checked_sub(1)
                .ok_or_else(|| anyhow!("invalid apk path"))?,
        )
        .ok_or_else(|| anyhow!("invalid apk path"))?;
    let pkg = dir.rsplit_once('-').map_or(*dir, |(p, _)| p);
    if pkg.is_empty() {
        return Err(anyhow!("cannot parse package name from path: {apk}"));
    }
    Ok(pkg.to_string())
}

pub fn set_apk(apk: &str) -> Result<()> {
    let (size, hash) = apk_sign::get_apk_signature(apk)?;
    let package = package_from_apk_path(apk)?;
    set(size, &hash, &package)
}

pub fn clear() -> Result<()> {
    ksucalls::dynamic_manager_clear()?;
    let path = config_path();
    if std::path::Path::new(&path).exists() {
        let _ = std::fs::remove_file(&path);
    }
    Ok(())
}

/// Restore a previously saved dynamic manager signature at boot.
pub fn booted_load() {
    let path = config_path();
    let Ok(s) = std::fs::read_to_string(&path) else {
        return;
    };
    match parse(&s) {
        Some(cfg) => {
            if let Err(e) = apply(cfg.size, &cfg.hash, &cfg.package) {
                warn!("dynamic manager: failed to apply saved config: {e:#}");
            }
        }
        None => warn!("dynamic manager: invalid saved config"),
    }
}

pub fn get_cli() {
    match get() {
        Ok(Some(cfg)) => {
            println!("size: {}", cfg.size);
            println!("hash: {}", cfg.hash);
            println!("package: {}", cfg.package);
        }
        Ok(None) => println!("dynamic manager: not set"),
        Err(e) => eprintln!("dynamic manager: failed to query: {e:#}"),
    }
}
