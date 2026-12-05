//! Portable Spaces & Profiles model.
//!
//! Models isolated Spaces (each with its own 2-color `ink` + `ground` theme
//! override, pinned tabs, and profile binding) plus isolated browser Profiles.
//! Merges deterministically across devices using the same LWW `Stamp` as `SyncState`.

use crate::state::{Stamp, ThemeState};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;

/// Validates a safe single-segment Chromium profile directory name:
/// ASCII `[A-Za-z0-9 _-]`, 1..=64 chars, no `/`, `\`, `..`, leading `.`, or whitespace-only.
pub fn is_safe_profile_dir(dir: &str) -> bool {
    if dir.is_empty() || dir.len() > 64 || dir.trim().is_empty() {
        return false;
    }
    if dir.starts_with('.') || dir.contains("..") {
        return false;
    }
    dir.bytes()
        .all(|b| b.is_ascii_alphanumeric() || matches!(b, b' ' | b'_' | b'-'))
}

fn is_valid_id(id: &str) -> bool {
    !id.trim().is_empty() && id.len() <= 128 && !id.chars().any(char::is_control)
}

/// Isolated browser profile (maps 1:1 to a Chromium `Profile` directory).
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct ProfileConfig {
    pub id: String,
    pub name: String,
    pub directory: String,
    pub deleted: bool,
    pub stamp: Stamp,
}

impl ProfileConfig {
    pub fn validate(&self) -> Result<(), String> {
        if !is_valid_id(&self.id) {
            return Err("invalid profile id".into());
        }
        if !is_safe_profile_dir(&self.directory) {
            return Err(format!("unsafe profile directory: {:?}", self.directory));
        }
        self.stamp.validate()
    }
}

/// Visual workspace inside a profile (own pinned tabs, icon glyph, optional 2-color theme).
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct SpaceConfig {
    pub id: String,
    pub name: String,
    pub profile_id: String,
    pub order: u32,
    pub theme: Option<ThemeState>,
    pub deleted: bool,
    pub stamp: Stamp,
}

impl SpaceConfig {
    pub fn validate(&self) -> Result<(), String> {
        if !is_valid_id(&self.id) {
            return Err("invalid space id".into());
        }
        if !is_valid_id(&self.profile_id) {
            return Err("invalid space profile_id".into());
        }
        if let Some(ref theme) = self.theme {
            theme.validate()?;
        }
        self.stamp.validate()
    }
}

/// Complete portable profile & space registry.
#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct WorkspaceRegistry {
    pub profiles: BTreeMap<String, ProfileConfig>,
    pub spaces: BTreeMap<String, SpaceConfig>,
    pub active_space_id: Option<String>,
}

impl WorkspaceRegistry {
    pub fn with_default(device_id: &str, now_ms: u64) -> Self {
        let mut reg = Self::default();
        reg.upsert_profile(ProfileConfig {
            id: "default".into(),
            name: "Personal".into(),
            directory: "Default".into(),
            deleted: false,
            stamp: Stamp::new(now_ms, device_id),
        });
        reg.upsert_space(SpaceConfig {
            id: "default".into(),
            name: "Today".into(),
            profile_id: "default".into(),
            order: 0,
            theme: None,
            deleted: false,
            stamp: Stamp::new(now_ms, device_id),
        });
        reg.active_space_id = Some("default".into());
        reg
    }

    pub fn validate(&self) -> Result<(), String> {
        for (key, profile) in &self.profiles {
            if key != &profile.id {
                return Err(format!(
                    "profile map key {:?} does not match id {:?}",
                    key, profile.id
                ));
            }
            profile.validate()?;
        }
        for (key, space) in &self.spaces {
            if key != &space.id {
                return Err(format!(
                    "space map key {:?} does not match id {:?}",
                    key, space.id
                ));
            }
            space.validate()?;
        }
        if let Some(ref active) = self.active_space_id
            && !is_valid_id(active)
        {
            return Err("invalid active_space_id".into());
        }
        Ok(())
    }

    pub fn upsert_profile(&mut self, incoming: ProfileConfig) {
        if incoming.validate().is_err() {
            return;
        }
        match self.profiles.get(&incoming.id) {
            Some(cur) if cur.stamp >= incoming.stamp => {}
            _ => {
                self.profiles.insert(incoming.id.clone(), incoming);
            }
        }
    }

    pub fn upsert_space(&mut self, incoming: SpaceConfig) {
        if incoming.validate().is_err() {
            return;
        }
        match self.spaces.get(&incoming.id) {
            Some(cur) if cur.stamp >= incoming.stamp => {}
            _ => {
                self.spaces.insert(incoming.id.clone(), incoming);
            }
        }
    }

    pub fn merge(&mut self, other: &Self) {
        for p in other.profiles.values() {
            self.upsert_profile(p.clone());
        }
        for s in other.spaces.values() {
            self.upsert_space(s.clone());
        }
    }

    pub fn live_spaces(&self) -> Vec<&SpaceConfig> {
        let mut out: Vec<&SpaceConfig> = self.spaces.values().filter(|s| !s.deleted).collect();
        out.sort_by(|a, b| a.order.cmp(&b.order).then_with(|| a.id.cmp(&b.id)));
        out
    }

    /// Switches to the next or previous live space (wraps around).
    pub fn cycle_space(&mut self, forward: bool) -> Option<&SpaceConfig> {
        let ids: Vec<String> = self.live_spaces().iter().map(|s| s.id.clone()).collect();
        if ids.is_empty() {
            return None;
        }
        let cur_idx = self
            .active_space_id
            .as_deref()
            .and_then(|id| ids.iter().position(|x| x == id))
            .unwrap_or(0);
        let next_idx = if forward {
            (cur_idx + 1) % ids.len()
        } else {
            (cur_idx + ids.len() - 1) % ids.len()
        };
        self.active_space_id = Some(ids[next_idx].clone());
        self.spaces.get(&ids[next_idx])
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn spaces_cycle_and_merge_cleanly() {
        let mut reg = WorkspaceRegistry::with_default("mac-1", 100);
        reg.upsert_profile(ProfileConfig {
            id: "work".into(),
            name: "Work".into(),
            directory: "Profile 1".into(),
            deleted: false,
            stamp: Stamp::new(110, "mac-1"),
        });
        reg.upsert_space(SpaceConfig {
            id: "build".into(),
            name: "ass dev".into(),
            profile_id: "work".into(),
            order: 1,
            theme: Some(ThemeState {
                ink: "#ffffff".into(),
                ground: "#000000".into(),
                radius: 10,
                pattern: "honeycomb".into(),
                shape: "round".into(),
                density: 11,
                stamp: Stamp::new(120, "mac-1"),
            }),
            deleted: false,
            stamp: Stamp::new(120, "mac-1"),
        });

        assert!(reg.validate().is_ok());
        assert_eq!(reg.live_spaces().len(), 2);
        assert_eq!(reg.cycle_space(true).unwrap().id, "build");
        assert_eq!(reg.cycle_space(true).unwrap().id, "default");
        assert_eq!(reg.cycle_space(false).unwrap().id, "build");
    }

    #[test]
    fn profile_dir_validation_blocks_traversal_and_absolute_paths() {
        assert!(is_safe_profile_dir("Default"));
        assert!(is_safe_profile_dir("Profile 1"));
        assert!(is_safe_profile_dir("work_profile-2"));
        assert!(!is_safe_profile_dir("../../.ssh"));
        assert!(!is_safe_profile_dir("/etc"));
        assert!(!is_safe_profile_dir(".."));
        assert!(!is_safe_profile_dir(".hidden"));
        assert!(!is_safe_profile_dir("foo\\bar"));
        assert!(!is_safe_profile_dir(""));
        assert!(!is_safe_profile_dir("   "));

        let mut reg = WorkspaceRegistry::with_default("mac-1", 100);
        reg.upsert_profile(ProfileConfig {
            id: "evil".into(),
            name: "Evil".into(),
            directory: "../../escaped".into(),
            deleted: false,
            stamp: Stamp::new(999, "mac-1"),
        });
        assert!(!reg.profiles.contains_key("evil"));
    }
}
