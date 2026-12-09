//! Where the bundled firmware and the preview renderer are.
//!
//! A shipped app has `firmware/` and `renderer/` next to its exe (packaging copies them from the
//! repo's `build/`). A build from source (`cargo dev`, `cargo run`: no `custom-protocol`, so Tauri
//! sets `cfg(dev)`) has neither next to `target/<profile>/Clawd.exe` and falls back to the repo's
//! `build/firmware` and `build/renderer` (`tools/build_clock.sh`). `CLAWD_FIRMWARE_DIR` and
//! `CLAWD_PREVIEW_DIR` still win. A shipped app never looks outside its own resources.

use std::path::PathBuf;

use clawd_contracts::Env;
use clawd_firmware::{firmware, preview};

/// The firmware bundle folder for [`firmware::load_bundle`].
pub fn firmware_dir(env: &Env) -> PathBuf {
    pick(
        env,
        "CLAWD_FIRMWARE_DIR",
        firmware::bundle_dir(env),
        repo_build().map(|b| b.join("firmware")),
        "firmware.json",
    )
}

/// The preview renderer folder for [`preview::load_renderer`].
pub fn renderer_dir(env: &Env) -> PathBuf {
    pick(
        env,
        "CLAWD_PREVIEW_DIR",
        preview::preview_dir(env),
        repo_build().map(|b| b.join("renderer")),
        "preview.json",
    )
}

/// The repo's `build/` in a build from source, `None` in a shipped app.
fn repo_build() -> Option<PathBuf> {
    #[cfg(dev)]
    return Some(
        std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("..")
            .join("build"),
    );
    #[cfg(not(dev))]
    None
}

/// `own` (the env var's folder, else next to the exe) unless the env var is unset, `own` has no
/// `marker` file and there is a `repo` fallback.
fn pick(env: &Env, var: &str, own: PathBuf, repo: Option<PathBuf>, marker: &str) -> PathBuf {
    match repo {
        Some(repo) if env.get(var).is_none() && !own.join(marker).is_file() => repo,
        _ => own,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_build_from_source_falls_back_to_the_repos_build_folder() {
        let t = tempfile::tempdir().unwrap();
        let (own, repo) = (t.path().join("own"), t.path().join("repo"));
        let get = |env: &Env, repo: Option<PathBuf>| {
            pick(env, "CLAWD_PREVIEW_DIR", own.clone(), repo, "preview.json")
        };
        // Nothing next to the exe: the repo's folder.
        assert_eq!(get(&Env::empty(), Some(repo.clone())), repo);
        // A shipped app has no fallback.
        assert_eq!(get(&Env::empty(), None), own);
        // The env var wins even when the folder it names is empty.
        let set = Env::from_fn(|k| (k == "CLAWD_PREVIEW_DIR").then(|| "/x/pv".to_owned()));
        assert_eq!(get(&set, Some(repo.clone())), own);
        // Only its own variable counts.
        let other = Env::from_fn(|k| (k == "CLAWD_FIRMWARE_DIR").then(|| "/x/fw".to_owned()));
        assert_eq!(get(&other, Some(repo.clone())), repo);
        // The app's own folder wins over the repo's.
        std::fs::create_dir_all(&own).unwrap();
        std::fs::write(own.join("preview.json"), "{}").unwrap();
        assert_eq!(get(&Env::empty(), Some(repo)), own);
    }

    #[test]
    fn the_fallback_is_compiled_in_only_without_custom_protocol() {
        let build = std::path::Path::new("build");
        let fw = firmware_dir(&Env::empty());
        let pv = renderer_dir(&Env::empty());
        assert_eq!(
            fw.ends_with(build.join("firmware")),
            cfg!(dev),
            "{}",
            fw.display()
        );
        assert_eq!(
            pv.ends_with(build.join("renderer")),
            cfg!(dev),
            "{}",
            pv.display()
        );
    }
}
