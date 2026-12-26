#![allow(clippy::all, clippy::pedantic, clippy::nursery)]

//! State directory for the built-in magic mount and its kernel hide channel.

use std::path::PathBuf;

use crate::defs;

pub fn path() -> PathBuf {
    PathBuf::from(defs::MAGIC_MOUNT_DIR)
}
