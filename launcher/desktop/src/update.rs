//! Updates: whether the project's release has a newer build of the game than the one the launcher found, and that
//! build's files put in place of the game's. CI replaces the release's downloads with each change to the `vulkan`
//! branch (.github/workflows/branches-build.yml) and writes their commit into its notes, so a build is told by its
//! commit: the game's own is in its version ("1.0.0-unstable+61.c2f07c2", cmake/version.cmake), and GitHub says
//! whether the release's comes after it.

use crate::platform;
use serde::Deserialize;
use std::fmt::Display;
use std::fs::{self, File};
use std::io::{self, BufReader, Read, Write};
use std::path::{Component, Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::Duration;

/// The repository whose latest release has the downloads
pub const REPO: &str = "fortemoh/MoH-Reloaded";

/// This system's download on the release (its name's start and end, a version between them): there are x86-64
/// builds only
const ASSET: Option<(&str, &str)> = if cfg!(not(target_arch = "x86_64")) {
    None
} else if cfg!(windows) {
    Some(("mohreloaded-", "-windows.zip"))
} else if cfg!(target_os = "linux") {
    Some(("mohreloaded-", "-linux.tar.gz"))
} else {
    None
};

/// The game's download, `prefix`, a version ("1.0.0") and `suffix`: not the dedicated server's
/// (mohreloaded-server-1.0.0-linux.tar.gz), which starts and ends the same
fn is_game_download(name: &str, prefix: &str, suffix: &str) -> bool {
    name.strip_prefix(prefix).and_then(|rest| rest.strip_suffix(suffix)).is_some_and(|version| {
        let parts: Vec<&str> = version.split('.').collect();
        parts.len() == 3 && parts.iter().all(|p| !p.is_empty() && p.bytes().all(|b| b.is_ascii_digit()))
    })
}

// Keep the lock file in place. Closing the handle releases the lock, even on a crash.
// Older launchers remove all of .mohlauncher-update, including any saved originals there.
// Leave that tree alone and keep recovery separate from disposable downloads.
const LOCK: &str = ".mohlauncher-update.lock";
const WORK_DIR: &str = ".mohlauncher-stage";
const RECOVERY: &str = "mohlauncher-recovery";

/// The error of an update stopped by Cancel
pub const CANCELLED: &str = "cancelled";

/// A newer build than the game's
#[derive(Clone, Debug)]
pub struct Update {
    /// The installed build against which this offer was checked
    pub installed: String,
    /// The release's commit, in full
    pub commit: String,
    /// The download: its name, address, size and SHA-256 (lowercase hex)
    pub asset: String,
    pub url: String,
    pub size: u64,
    pub sha256: String,
}

/// How far an update has got
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Stage {
    /// with the bytes downloaded so far
    Download,
    Unpack,
    /// the files are moving into place: it can't be stopped any more
    Install,
}

/// What the window and an update's thread tell each other
#[derive(Debug, Default)]
pub struct Flags {
    cancel: AtomicBool,
    installing: AtomicBool,
}

impl Flags {
    /// Stops the update (Cancel, or the window closed), unless its files are moving already: then false, and the
    /// window waits for them. The update looks at it before it moves the first file (begin_install).
    pub fn stop(&self) -> bool {
        self.cancel.store(true, Ordering::SeqCst);
        !self.installing.load(Ordering::SeqCst)
    }

    /// Cancel was chosen, or the window closed
    pub fn stopped(&self) -> bool {
        self.cancel.load(Ordering::SeqCst)
    }

    /// The files may move now, unless the update was stopped. With stop's order of the two (each one's own flag
    /// first, then the other's), one of them always sees the other's.
    fn begin_install(&self) -> bool {
        self.installing.store(true, Ordering::SeqCst);
        if self.stopped() {
            self.installing.store(false, Ordering::SeqCst);
            return false;
        }
        true
    }
}

/// The commit in a build's version, as the game's program holds it: "1.0.0-unstable+61.c2f07c2" is major, minor and
/// patch, the stage, then the CI run and the commit abbreviated (q_version.h's PRODUCT_VERSION_FULL); a release
/// build has no stage ("1.0.0+61.c2f07c2"). A build made without git's information has none.
pub fn build_commit(binary: &[u8]) -> Option<String> {
    let hex = |c: &u8| c.is_ascii_digit() || (b'a'..=b'f').contains(c);
    for plus in (0..binary.len()).filter(|&i| binary[i] == b'+') {
        if !ends_with_version(&binary[..plus]) {
            continue;
        }
        let rest = &binary[plus + 1..];
        let run = rest.iter().take_while(|c| c.is_ascii_digit()).count();
        if run == 0 || rest.get(run) != Some(&b'.') {
            continue;
        }
        let rest = &rest[run + 1..];
        let digits = rest.iter().take_while(|c| hex(c)).count();
        if (7..=40).contains(&digits) && rest.get(digits).is_none_or(|c| !c.is_ascii_alphanumeric()) {
            return Some(String::from_utf8_lossy(&rest[..digits]).into_owned());
        }
    }
    None
}

/// "1.0.0" or "1.0.0-unstable" at the end
fn ends_with_version(text: &[u8]) -> bool {
    let mut end = text.len();
    let stage = text.iter().rev().take_while(|c| c.is_ascii_alphabetic()).count();
    if stage > 0 {
        if end <= stage || text[end - stage - 1] != b'-' {
            return false;
        }
        end -= stage + 1;
    }
    for part in 0..3 {
        let digits = text[..end].iter().rev().take_while(|c| c.is_ascii_digit()).count();
        if digits == 0 {
            return false;
        }
        end -= digits;
        if part < 2 {
            if end == 0 || text[end - 1] != b'.' {
                return false;
            }
            end -= 1;
        }
    }
    true
}

/// The commit the release's notes say the Vulkan downloads were built from: CI writes it, linked in full, into the
/// sentence "Built by this repository's CI from commit [`c2f07c2b`](https://github.com/.../commit/c2f07c2b...) of the
/// `vulkan` branch" with each upload
pub fn notes_commit(notes: &str) -> Option<String> {
    const SENTENCE: &str = "Built by this repository's CI from commit ";
    let line = notes.lines().find(|l| l.contains(SENTENCE) && l.contains("of the `vulkan` branch"))?;
    let line = &line[line.find(SENTENCE)?..];
    let at = line.find("/commit/")? + "/commit/".len();
    let hex: String = line[at..].chars().take_while(char::is_ascii_hexdigit).collect();
    (hex.len() == 40).then(|| hex.to_ascii_lowercase())
}

/// A download's SHA-256 in the notes' table ("| `name` | `<64 hex digits>` |"), for when GitHub doesn't give it
pub fn notes_sha256(notes: &str, name: &str) -> Option<String> {
    let cell = format!("| `{name}` | `");
    notes.lines().find_map(|line| {
        let rest = &line[line.find(&cell)? + cell.len()..];
        valid_sha256(rest.split_once('`')?.0)
    })
}

fn valid_sha256(hex: &str) -> Option<String> {
    (hex.len() == 64 && hex.bytes().all(|b| b.is_ascii_hexdigit())).then(|| hex.to_ascii_lowercase())
}

/// CI uploads the assets before replacing the notes. Wait if they disagree.
fn release_sha256(asset: &Asset, notes: &str) -> Option<String> {
    let listed = notes_sha256(notes, &asset.name);
    let Some(digest) = asset.digest.as_deref().and_then(|d| d.strip_prefix("sha256:")) else {
        return listed;
    };
    let digest = valid_sha256(digest)?;
    listed.is_none_or(|other| other == digest).then_some(digest)
}

/// A path in the download below its top folder `top` ("mohreloaded-1.0.0-linux", the download's name
/// without .tar.gz or .zip): None for the top folder itself, and for a path outside it, with "..", or from the root
fn inner_path(path: &Path, top: &str) -> Option<PathBuf> {
    let mut parts = path.components().filter(|c| *c != Component::CurDir);
    if parts.next()? != Component::Normal(top.as_ref()) {
        return None;
    }
    let mut inner = PathBuf::new();
    for part in parts {
        match part {
            Component::Normal(name) => {
                let part = name.to_string_lossy();
                if part.ends_with(['.', ' ']) || part.contains(':') {
                    return None; // Windows may resolve a different name
                }
                if inner.as_os_str().is_empty() {
                    let root = part.to_ascii_lowercase();
                    if [LOCK, WORK_DIR, RECOVERY, ".mohlauncher-update"].contains(&root.as_str())
                        || root.starts_with("mohlauncher-old-files-")
                    {
                        return None;
                    }
                }
                inner.push(name);
            }
            _ => return None,
        }
    }
    (!inner.as_os_str().is_empty()).then_some(inner)
}

#[derive(Deserialize)]
struct Release {
    body: Option<String>,
    #[serde(default)]
    assets: Vec<Asset>,
}

#[derive(Deserialize)]
struct Asset {
    name: String,
    size: u64,
    digest: Option<String>,
    browser_download_url: String,
}

#[derive(Deserialize)]
struct Comparison {
    status: String,
}

fn agent(total: Option<Duration>, per_read: Option<Duration>) -> ureq::Agent {
    ureq::Agent::config_builder()
        .timeout_global(total)
        .timeout_connect(Some(Duration::from_secs(15)))
        .timeout_per_read(per_read)
        .user_agent(concat!("mohlauncher/", env!("CARGO_PKG_VERSION")))
        .build()
        .into()
}

fn get_json<T: serde::de::DeserializeOwned>(agent: &ureq::Agent, url: &str) -> Result<T, String> {
    let request =
        agent.get(url).header("Accept", "application/vnd.github+json").header("X-GitHub-Api-Version", "2022-11-28");
    // the tests on CI: GitHub limits a shared runner's calls without a token
    #[cfg(test)]
    let request = match std::env::var("MOHLAUNCHER_TEST_GITHUB_TOKEN") {
        Ok(token) if !token.is_empty() => request.header("Authorization", format!("Bearer {token}")),
        _ => request,
    };
    let text = request
        .call()
        .and_then(|mut response| response.body_mut().read_to_string())
        .map_err(|e| format!("{url}: {e}"))?;
    serde_json::from_str(&text).map_err(|e| format!("{url}: {e}"))
}

fn installed_commit(exe: &Path) -> Result<Option<String>, String> {
    let binary = fs::read(exe).map_err(|e| format!("{}: {e}", exe.display()))?;
    Ok(build_commit(&binary))
}

/// A newer build than the game `exe` is, if the release has one. None too for a game whose version has no commit
/// (built without git), one GitHub doesn't know (built locally) and one that isn't older than the release's (a branch
/// with changes of its own); an error when the question couldn't be asked (no network, no answer).
pub fn check(exe: &Path) -> Result<Option<Update>, String> {
    let Some((prefix, suffix)) = ASSET else { return Ok(None) };
    let Some(installed) = installed_commit(exe)? else { return Ok(None) };

    let agent = agent(Some(Duration::from_secs(20)), None);
    let release: Release = get_json(&agent, &format!("https://api.github.com/repos/{REPO}/releases/latest"))?;
    let notes = release.body.unwrap_or_default();
    let Some(asset) = release.assets.into_iter().find(|a| is_game_download(&a.name, prefix, suffix))
    else {
        return Ok(None);
    };
    let Some(commit) = notes_commit(&notes) else { return Ok(None) };
    if commit.starts_with(&installed) {
        return Ok(None);
    }
    // Only "ahead" is newer: the release has all of the game's commits and more. "behind" and "diverged" are builds
    // of a branch with changes of its own. The second page of one commit each leaves the commits and the changed files
    // out: the answer is a few kB.
    let url = format!("https://api.github.com/repos/{REPO}/compare/{installed}...{commit}?per_page=1&page=2");
    let comparison: Comparison = get_json(&agent, &url)?;
    if comparison.status != "ahead" {
        return Ok(None);
    }
    let Some(sha256) = release_sha256(&asset, &notes) else { return Ok(None) };
    Ok(Some(Update {
        installed,
        commit,
        url: asset.browser_download_url,
        size: asset.size,
        sha256,
        asset: asset.name,
    }))
}

fn recovery_message(path: &Path) -> String {
    format!(
        "The last update did not finish. Copy this folder to a safe place before repairing the game.\n\n{}",
        path.display()
    )
}

/// Keep the handle through staging, install and cleanup, or until the game has started.
pub fn lock_and_clean(folder: &Path) -> Result<File, String> {
    let path = folder.join(LOCK);
    let file = File::options().write(true).create(true).truncate(false).open(&path)
        .or_else(|_| File::open(&path))
        .map_err(|e| format!("Can't write to {}: {e}", folder.display()))?;
    file.try_lock().map_err(|e| format!("Another launcher may be updating {}. {e}", folder.display()))?;
    clean_locked(folder)?;
    Ok(file)
}

/// A read-only installation without a lock file can still be played.
pub fn before_launch(folder: &Path) -> Result<Option<File>, String> {
    match lock_and_clean(folder) {
        Err(_) if missing(&folder.join(LOCK)) && !needs_cleanup(folder) => Ok(None),
        result => result.map(Some),
    }
}

fn missing(path: &Path) -> bool {
    path.symlink_metadata().is_err_and(|e| e.kind() == io::ErrorKind::NotFound)
}

pub fn needs_cleanup(folder: &Path) -> bool {
    !missing(&folder.join(RECOVERY)) || !missing(&folder.join(WORK_DIR))
}

/// Under the installation lock, remove only staging and committed backups. A
/// running Windows launcher can keep its old executable open. Keep the receipt
/// until the last old file goes, so a later startup can finish the cleanup.
fn clean_locked(folder: &Path) -> Result<(), String> {
    let work = folder.join(WORK_DIR);
    if work.symlink_metadata().is_ok_and(|m| m.is_dir()) {
        let _ = fs::remove_dir_all(work);
    }
    let recovery = folder.join(RECOVERY);
    if missing(&recovery) {
        return Ok(());
    }
    let complete = recovery.join("complete");
    if !recovery.symlink_metadata().is_ok_and(|m| m.is_dir()) {
        return Err(recovery_message(&recovery));
    }
    if !complete.symlink_metadata().is_ok_and(|m| m.is_file()) {
        // A crash or failed rmdir can leave the directory empty after removing
        // the receipt. Even an empty old/ still counts as an unfinished update.
        if fs::read_dir(&recovery).is_ok_and(|mut entries| entries.next().is_none()) {
            let _ = fs::remove_dir(&recovery);
            return Ok(());
        }
        return Err(recovery_message(&recovery));
    }
    let old = recovery.join("old");
    if missing(&old) || fs::remove_dir_all(&old).is_ok() {
        let _ = fs::remove_file(complete);
        let _ = fs::remove_dir(recovery);
    }
    Ok(())
}

/// The update: `update`'s download into the folder of the game `exe`, unpacked and checked there, then its files in
/// place of the game's (install). `report` hears how far it has got; `flags` can stop it until the files move. The
/// files replaced or added, by their paths in the folder; on an error, the reason, and the game's files are as they
/// were (or the error says where the old ones are).
pub fn run(
    update: &Update,
    exe: &Path,
    flags: &Flags,
    report: &mut dyn FnMut(Stage, u64),
) -> Result<Vec<PathBuf>, String> {
    let folder = exe.parent().ok_or_else(|| format!("{} has no folder", exe.display()))?;
    let _lock = lock_and_clean(folder)?;
    if !missing(&folder.join(RECOVERY)) {
        return Err("Close other launchers and try again. Files from the last update are still in use.".into());
    }
    // A second launcher may have finished an update while this offer was open.
    if installed_commit(exe)?.as_ref() != Some(&update.installed) {
        return Err("The installed game has changed. Restart the launcher to check for updates again.".into());
    }
    let work = folder.join(WORK_DIR);
    fs::create_dir(&work).map_err(|e| format!("Can't write to {}: {e}", work.display()))?;

    let prepared = (|| -> Result<(PathBuf, Vec<PathBuf>), String> {
        let archive = work.join(&update.asset);
        download(update, &archive, flags, &mut |done| report(Stage::Download, done))?;
        report(Stage::Unpack, 0);
        let new = work.join("new");
        let files = unpack(&archive, &new)?;
        if !new.join(platform::GAME_EXE).is_file() {
            return Err(format!("{} doesn't hold {}.", update.asset, platform::GAME_EXE));
        }
        if flags.stopped() {
            return Err(CANCELLED.to_string());
        }
        if platform::is_running(exe) {
            return Err(format!("{} is running: close the game, then update.", platform::GAME_EXE));
        }
        Ok((new, files))
    })();
    let result = match prepared {
        Err(e) if e == CANCELLED => Err(e),
        Err(e) => Err(format!("{e}\n\nThe game's files are as they were.")),
        Ok(_) if !flags.begin_install() => Err(CANCELLED.to_string()),
        Ok((new, files)) => {
            report(Stage::Install, 0);
            install(&new, &files, folder)
        }
    };
    let _ = clean_locked(folder);
    result
}

fn download(update: &Update, to: &Path, flags: &Flags, report: &mut dyn FnMut(u64)) -> Result<(), String> {
    let failed = |e: &dyn Display| format!("Couldn't download {}: {e}.", update.asset);
    let unwritable = |e: io::Error| format!("Can't write {}: {e}.", to.display());
    // no time limit for the whole download, a slow line takes its time; a minute without data ends it
    let agent = agent(None, Some(Duration::from_secs(60)));
    let mut response = agent.get(&update.url).call().map_err(|e| failed(&e))?;
    let mut body = response.body_mut().as_reader();
    let mut file = File::create(to).map_err(unwritable)?;
    let mut sha256 = ring::digest::Context::new(&ring::digest::SHA256);
    let mut buffer = vec![0; 1 << 16];
    let mut done = 0u64;
    loop {
        if flags.stopped() {
            return Err(CANCELLED.to_string());
        }
        let n = match body.read(&mut buffer) {
            Ok(0) => break,
            Ok(n) => n,
            Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
            Err(e) => return Err(failed(&e)),
        };
        file.write_all(&buffer[..n]).map_err(unwritable)?;
        sha256.update(&buffer[..n]);
        done += n as u64;
        if done > update.size {
            return Err(failed(&"it's bigger than the release says"));
        }
        report(done);
    }
    if done != update.size {
        return Err(failed(&format!("it ended after {done} of {} bytes", update.size)));
    }
    let got: String = sha256.finish().as_ref().iter().map(|b| format!("{b:02x}")).collect();
    if got != update.sha256 {
        return Err(format!("{} doesn't match the release's SHA-256. Try again later.", update.asset));
    }
    Ok(())
}

/// The download's files under `to`, without its top folder: their paths below it, programs executable on Linux. A
/// path that leaves the top folder makes it an error; links and other special entries are left out (the downloads
/// have none).
fn unpack(archive: &Path, to: &Path) -> Result<Vec<PathBuf>, String> {
    let name = archive.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
    let failed = |e: &dyn Display| format!("Couldn't unpack {name}: {e}.");
    let file = BufReader::new(File::open(archive).map_err(|e| failed(&e))?);
    let mut files = Vec::new();
    if let Some(top) = name.strip_suffix(".zip") {
        let mut zip = zip::ZipArchive::new(file).map_err(|e| failed(&e))?;
        for i in 0..zip.len() {
            let mut entry = zip.by_index(i).map_err(|e| failed(&e))?;
            if entry.is_dir() || !entry.is_file() {
                continue; // a file's folders are made for it
            }
            let path = entry.enclosed_name().unwrap_or_else(|| PathBuf::from(".."));
            let inner = inner_path(&path, top).ok_or_else(|| failed(&format!("{} is outside {top}", path.display())))?;
            let executable = entry.unix_mode().is_some_and(|mode| mode & 0o111 != 0);
            write_file(to, &inner, &mut entry, executable).map_err(|e| failed(&e))?;
            files.push(inner);
        }
    } else if let Some(top) = name.strip_suffix(".tar.gz") {
        let mut tar = tar::Archive::new(flate2::read::GzDecoder::new(file));
        for entry in tar.entries().map_err(|e| failed(&e))? {
            let mut entry = entry.map_err(|e| failed(&e))?;
            if !entry.header().entry_type().is_file() {
                continue;
            }
            let path = entry.path().map_err(|e| failed(&e))?.into_owned();
            let inner = inner_path(&path, top).ok_or_else(|| failed(&format!("{} is outside {top}", path.display())))?;
            let executable = entry.header().mode().is_ok_and(|mode| mode & 0o111 != 0);
            write_file(to, &inner, &mut entry, executable).map_err(|e| failed(&e))?;
            files.push(inner);
        }
    } else {
        return Err(failed(&"it isn't a .zip or a .tar.gz"));
    }
    Ok(files)
}

fn write_file(root: &Path, inner: &Path, data: &mut dyn Read, executable: bool) -> io::Result<()> {
    let path = root.join(inner);
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent)?;
    }
    io::copy(data, &mut File::create_new(&path)?)?;
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        fs::set_permissions(&path, fs::Permissions::from_mode(if executable { 0o755 } else { 0o644 }))?;
    }
    #[cfg(not(unix))]
    let _ = executable;
    Ok(())
}

/// Two files with the same contents
fn same_contents(a: &Path, b: &Path) -> bool {
    let (Ok(meta_a), Ok(meta_b)) = (fs::metadata(a), fs::metadata(b)) else { return false };
    if !meta_b.is_file() || meta_a.len() != meta_b.len() {
        return false;
    }
    let (Ok(file_a), Ok(file_b)) = (File::open(a), File::open(b)) else { return false };
    let (mut file_a, mut file_b) = (BufReader::new(file_a), BufReader::new(file_b));
    let (mut buf_a, mut buf_b) = (vec![0u8; 1 << 16], vec![0u8; 1 << 16]);
    loop {
        let n = match file_a.read(&mut buf_a) {
            Ok(0) => return true,
            Ok(n) => n,
            Err(_) => return false,
        };
        if file_b.read_exact(&mut buf_b[..n]).is_err() || buf_a[..n] != buf_b[..n] {
            return false;
        }
    }
}

/// `inner` with each folder in the case the game's folder has it: retail copies have MAIN as well as main
fn game_case(folder: &Path, inner: &Path) -> Result<PathBuf, String> {
    let parts: Vec<_> = inner.components().map(|c| c.as_os_str().to_os_string()).collect();
    let mut at = folder.to_path_buf();
    let mut out = PathBuf::new();
    for (i, part) in parts.iter().enumerate() {
        let mut name = part.clone();
        if i + 1 < parts.len() && !at.join(&name).is_dir() {
            let wanted = name.to_string_lossy().into_owned();
            let same =
                |e: &fs::DirEntry| e.file_name().to_string_lossy().eq_ignore_ascii_case(&wanted) && e.path().is_dir();
            let found = fs::read_dir(&at).ok().and_then(|entries| entries.flatten().find(same));
            if let Some(found) = found {
                name = found.file_name();
            }
        }
        at.push(&name);
        if i + 1 < parts.len() && at.symlink_metadata().is_ok_and(|m| m.is_symlink()) {
            return Err(format!("Can't update through the link {}.", at.display()));
        }
        out.push(&name);
    }
    Ok(out)
}

/// The unpacked files (`files`, below `new`) in place of the game's in `folder`. A file that is the same already
/// stays; one that differs moves to `old` first (Windows lets a running program's file, or a loaded library's, be
/// moved but not overwritten). If a file can't be put in place, the ones put so far go back. The files replaced or
/// added, by their paths in `folder`.
fn install(new: &Path, files: &[PathBuf], folder: &Path) -> Result<Vec<PathBuf>, String> {
    // Create the recovery directory exclusively before the first move.
    let recovery = folder.join(RECOVERY);
    let old = recovery.join("old");
    fs::create_dir(&recovery).and_then(|_| fs::create_dir(&old))
        .map_err(|e| format!("Can't prepare {}: {e}", recovery.display()))?;
    // each file's path in the folder, whether the game had one (now in old), and whether the new one is in place
    let mut moved = Vec::new();
    match replace_files(new, files, folder, &old, &mut moved) {
        Ok(()) => Ok(moved.into_iter().map(|(inner, ..)| inner).collect()),
        Err(failure) => Err(rollback(folder, &moved, &failure)),
    }
}

fn replace_files(
    new: &Path,
    files: &[PathBuf],
    folder: &Path,
    old: &Path,
    moved: &mut Vec<(PathBuf, bool, bool)>,
) -> Result<(), String> {
    let mut seen = std::collections::HashSet::new();
    for file in files {
        let source = new.join(file);
        let inner = game_case(folder, file)?;
        let target = folder.join(&inner);
        // Retail MAIN and the download's main can resolve to the same directory.
        if !seen.insert(inner.as_os_str().to_ascii_lowercase()) {
            return Err(format!("Duplicate file in update: {}", inner.display()));
        }
        if same_contents(&source, &target) {
            continue;
        }
        let had = match target.symlink_metadata() {
            // a folder of the game's is never moved: the download has files only
            Ok(meta) if meta.is_dir() => {
                return Err(format!("{} is a folder in the game's folder, not a file.", target.display()));
            }
            Ok(_) => true,
            Err(e) if e.kind() == io::ErrorKind::NotFound => false,
            Err(e) => return Err(format!("Could not inspect {}: {e}", target.display())),
        };
        let step = (|| -> io::Result<()> {
            if let Some(parent) = target.parent() {
                fs::create_dir_all(parent)?;
            }
            if had {
                let kept = old.join(&inner);
                if let Some(parent) = kept.parent() {
                    fs::create_dir_all(parent)?;
                }
                if !missing(&kept) {
                    return Err(io::Error::other("backup destination is not free"));
                }
                fs::rename(&target, &kept)?;
            }
            let placed = fs::rename(&source, &target);
            moved.push((inner, had, placed.is_ok()));
            placed
        })();
        step.map_err(|e| format!("Couldn't put {} in place: {e}.", target.display()))?;
    }
    // Commit without renaming a directory containing a running program.
    File::create_new(folder.join(RECOVERY).join("complete")).map_err(|e| format!("Could not finish the update: {e}"))?;
    Ok(())
}

fn rollback(folder: &Path, moved: &[(PathBuf, bool, bool)], failure: &str) -> String {
    let recovery = folder.join(RECOVERY);
    let old = recovery.join("old");
    let mut stuck = None;
    for (inner, had, placed) in moved.iter().rev() {
        let target = folder.join(inner);
        if *placed {
            if let Err(e) = fs::remove_file(&target) {
                if e.kind() != io::ErrorKind::NotFound {
                    stuck.get_or_insert_with(|| format!("remove {} ({e})", inner.display()));
                    continue;
                }
            }
        }
        if *had {
            if let Err(e) = fs::rename(old.join(inner), &target) {
                stuck.get_or_insert_with(|| format!("restore {} ({e})", inner.display()));
            }
        }
    }
    if let Some(problem) = stuck {
        return format!("Could not {problem}.\n\n{}", recovery_message(&recovery));
    }
    if let Err(e) = fs::remove_dir_all(&recovery) {
        return format!("Files restored. Couldn't remove {}: {e}", recovery.display());
    }
    format!("{failure}\n\nThe game's files are as they were.")
}

#[cfg(test)]
mod tests {
    use super::*;

    fn temp_dir(name: &str) -> PathBuf {
        let dir = std::env::temp_dir().join(format!("mohl-update-{name}-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(&dir).unwrap();
        dir
    }

    fn write(path: &Path, text: &str) {
        fs::create_dir_all(path.parent().unwrap()).unwrap();
        fs::write(path, text).unwrap();
    }

    #[test]
    fn reads_the_build_commit() {
        let binary = b"\x7fELF\0x+1.abcdef0\0OpenMoHAA 0.83.0-unstable+61.c2f07c2 linux-x86_64 Nov 02 2026 UTC\0";
        assert_eq!(build_commit(binary).as_deref(), Some("c2f07c2"));
        assert_eq!(build_commit(b"\x000.83.0-unstable+0.783b7414\0").as_deref(), Some("783b7414"));
        // a release build, and the "1.12+1.0.0" (the original game's version, then this one's) servers send
        let release = b"\x001.12+1.0.0\0MoHAA Reloaded 1.0.0+61.c2f07c2 linux-x86_64 Nov 22 2026 UTC\0";
        assert_eq!(build_commit(release).as_deref(), Some("c2f07c2"));
        assert_eq!(build_commit(b"\x001.2.3+5.0123456789abcdef0123456789abcdef01234567\0").as_deref(),
            Some("0123456789abcdef0123456789abcdef01234567"));
        // without git's information, too short, run on, no version before it
        assert_eq!(build_commit(b"\x000.83.0-unstable+0\0"), None);
        assert_eq!(build_commit(b"\x000.83.0-unstable+61.c2f07c\0"), None);
        assert_eq!(build_commit(b"\x000.83.0-unstable+61.c2f07c2x\0"), None);
        assert_eq!(build_commit(b"\0unstable+61.c2f07c2\0"), None);
        assert_eq!(build_commit(b"\x0083.0-unstable+61.c2f07c2\0"), None);
        assert_eq!(build_commit(b"+61.c2f07c2"), None);
    }

    #[test]
    fn takes_the_games_download_only() {
        let (p, s) = ("mohreloaded-", "-linux.tar.gz");
        assert!(is_game_download("mohreloaded-1.0.0-linux.tar.gz", p, s));
        assert!(is_game_download("mohreloaded-12.3.45-linux.tar.gz", p, s));
        // the dedicated server's, another system's, upstream's and the names before 2026-11-22's split
        assert!(!is_game_download("mohreloaded-server-1.0.0-linux.tar.gz", p, s));
        assert!(!is_game_download("mohreloaded-1.0.0-windows.zip", p, s));
        assert!(!is_game_download("mohreloaded-1.0.0-linux-amd64.tar.gz", p, s));
        assert!(!is_game_download("openmohaa-vulkan-1.0.0-linux-amd64.tar.gz", p, s));
        assert!(!is_game_download("mohreloaded-1.0-linux.tar.gz", p, s));
        assert!(!is_game_download("mohreloaded--linux.tar.gz", p, s));
        assert!(!is_game_download("mohreloaded-1.0.0-unstable-linux.tar.gz", p, s));
    }

    #[test]
    fn reads_the_notes() {
        let commit = "c2f07c2b122a9b0f9836f9af9c61723d04e69a40";
        let notes = format!(
            "Built from the `metal` branch at the tagged commit.\n\
             Built by this repository's CI from commit [`aaaaaaaa`](https://github.com/x/y/commit/{}) of the `metal` branch\n\
             | `mohreloaded-1.0.0-linux.tar.gz` | 64-bit Linux |\n\
             Built by this repository's CI from commit [`c2f07c2b`](https://github.com/fortemoh/MoH-Reloaded/commit/{commit}) \
             of the `vulkan` branch, with OpenMoHAA 0.83.0 (upstream `a2f34019`) as its base.\n\
             | File | SHA-256 |\n\
             | `mohreloaded-1.0.0-linux.tar.gz` | `EA8E48375fd9d4b1545e4a3f359c754213fa48ea60b8f87bae657a2478671876` |\n\
             | `mohreloaded-1.0.0-windows.zip` | `34251e03` |\n",
            "a".repeat(40)
        );
        assert_eq!(notes_commit(&notes).as_deref(), Some(commit));
        assert_eq!(notes_commit("Built by this repository's CI from commit [`c2f07c2b`] of the `vulkan` branch"), None);
        assert_eq!(
            notes_sha256(&notes, "mohreloaded-1.0.0-linux.tar.gz").as_deref(),
            Some("ea8e48375fd9d4b1545e4a3f359c754213fa48ea60b8f87bae657a2478671876")
        );
        assert_eq!(notes_sha256(&notes, "mohreloaded-1.0.0-windows.zip"), None);
        assert_eq!(notes_sha256(&notes, "other.zip"), None);
    }

    #[test]
    fn requires_a_release_checksum_and_waits_for_matching_notes() {
        let mut asset = Asset { name: "game.zip".into(), size: 1, digest: None, browser_download_url: String::new() };
        let digest = "a".repeat(64);
        let notes = format!("| `game.zip` | `{digest}` |");
        assert_eq!(release_sha256(&asset, ""), None);
        assert_eq!(release_sha256(&asset, &notes), Some(digest.clone()));
        asset.digest = Some(format!("sha256:{}", digest.to_uppercase()));
        assert_eq!(release_sha256(&asset, ""), Some(digest.clone()));
        assert_eq!(release_sha256(&asset, &notes), Some(digest.clone()));
        asset.digest = Some(format!("sha256:{}", "b".repeat(64)));
        assert_eq!(release_sha256(&asset, &notes), None);
        asset.digest = Some("sha256:bad".into());
        assert_eq!(release_sha256(&asset, &notes), None);
    }

    #[test]
    fn keeps_paths_inside_the_top_folder() {
        let top = "mohreloaded-1.0.0-linux";
        let inner = |p: &str| inner_path(Path::new(p), top);
        assert_eq!(inner("mohreloaded-1.0.0-linux/mohreloaded"), Some(PathBuf::from("mohreloaded")));
        assert_eq!(
            inner("./mohreloaded-1.0.0-linux/main/sound/x.sofa"),
            Some(PathBuf::from("main/sound/x.sofa"))
        );
        assert_eq!(inner("mohreloaded-1.0.0-linux/"), None);
        assert_eq!(inner("mohreloaded"), None);
        assert_eq!(inner("other/mohreloaded"), None);
        assert_eq!(inner("mohreloaded-1.0.0-linux/../x"), None);
        assert_eq!(inner("/mohreloaded-1.0.0-linux/x"), None);
    }

    /// The same files in a tarball and a zip, as misc/release/package.sh makes them
    #[test]
    fn unpacks_both_downloads() {
        let dir = temp_dir("unpack");
        let files: [(&str, &[u8], u32); 3] = [
            ("mohreloaded", b"game", 0o755),
            ("cgame.so", b"cgame", 0o644),
            ("main/sound/prom/hrtf/README.txt", b"hrtf", 0o644),
        ];

        let top = "mohreloaded-1.0.0-linux";
        let tarball = dir.join(format!("{top}.tar.gz"));
        {
            let gz = flate2::write::GzEncoder::new(File::create(&tarball).unwrap(), flate2::Compression::default());
            let mut tar = tar::Builder::new(gz);
            let mut dir_header = tar::Header::new_gnu();
            dir_header.set_entry_type(tar::EntryType::Directory);
            dir_header.set_mode(0o755);
            dir_header.set_size(0);
            tar.append_data(&mut dir_header, format!("{top}/"), io::empty()).unwrap();
            for (name, data, mode) in files {
                let mut header = tar::Header::new_gnu();
                header.set_mode(mode);
                header.set_size(data.len() as u64);
                tar.append_data(&mut header, format!("{top}/{name}"), data).unwrap();
            }
            let mut link = tar::Header::new_gnu();
            link.set_entry_type(tar::EntryType::Symlink);
            link.set_size(0);
            tar.append_link(&mut link, format!("{top}/link"), "/etc/passwd").unwrap();
            tar.into_inner().unwrap().finish().unwrap();
        }
        let out = dir.join("tar");
        let got = unpack(&tarball, &out).unwrap();
        assert_eq!(got, files.iter().map(|f| PathBuf::from(f.0)).collect::<Vec<_>>());
        assert_eq!(fs::read(out.join("main/sound/prom/hrtf/README.txt")).unwrap(), b"hrtf");
        assert!(!out.join("link").exists());
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            let mode = |p: &str| fs::metadata(out.join(p)).unwrap().permissions().mode() & 0o777;
            assert_eq!((mode("mohreloaded"), mode("cgame.so")), (0o755, 0o644));
        }

        let top = "mohreloaded-1.0.0-windows";
        let zipped = dir.join(format!("{top}.zip"));
        {
            let mut zip = zip::ZipWriter::new(File::create(&zipped).unwrap());
            let options = zip::write::SimpleFileOptions::default().compression_method(zip::CompressionMethod::Deflated);
            zip.add_directory(format!("{top}/"), options).unwrap();
            for (name, data, mode) in files {
                zip.start_file(format!("{top}/{name}"), options.unix_permissions(mode)).unwrap();
                zip.write_all(data).unwrap();
            }
            zip.finish().unwrap();
        }
        let out = dir.join("zip");
        assert_eq!(unpack(&zipped, &out).unwrap().len(), 3);
        assert_eq!(fs::read(out.join("mohreloaded")).unwrap(), b"game");

        // a file outside the top folder: nothing of it is used
        let bad = dir.join(format!("{top}-bad.zip"));
        {
            let mut zip = zip::ZipWriter::new(File::create(&bad).unwrap());
            zip.start_file("elsewhere/mohreloaded", zip::write::SimpleFileOptions::default()).unwrap();
            zip.write_all(b"x").unwrap();
            zip.finish().unwrap();
        }
        assert!(unpack(&bad, &dir.join("bad")).unwrap_err().contains("outside"));
        fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn installs_and_puts_back() {
        let dir = temp_dir("install");
        let (new, game) = (dir.join("new"), dir.join("game"));
        let old = game.join(RECOVERY).join("old");
        for (name, text) in [("same", "same"), ("changed", "new"), ("added", "added"), ("main/sound/x", "new x")] {
            write(&new.join(name), text);
        }
        write(&game.join("same"), "same");
        write(&game.join("changed"), "old");
        write(&game.join("MAIN/pak0.pk3"), "pak");
        // Windows' folders (and macOS's) have no case
        let caseless = game.join("main").is_dir();
        write(&game.join("mohlauncher.json"), "{}");
        let files: Vec<PathBuf> = ["same", "changed", "added", "main/sound/x"].iter().map(PathBuf::from).collect();

        let done = install(&new, &files, &game).unwrap();
        // the game's MAIN, in its case
        let main = if caseless { "main/sound/x" } else { "MAIN/sound/x" };
        assert_eq!(done, ["changed", "added", main].iter().map(PathBuf::from).collect::<Vec<_>>());
        let read = |p: &str| fs::read_to_string(game.join(p)).unwrap();
        let contents = [read("same"), read("changed"), read("added"), read("MAIN/sound/x")];
        assert_eq!(contents, ["same", "new", "added", "new x"]);
        assert_eq!(read("mohlauncher.json"), "{}");
        assert_eq!(fs::read_to_string(old.join("changed")).unwrap(), "old");
        assert!(!game.join("main").exists() || caseless);

        lock_and_clean(&game).unwrap();
        assert!(!game.join(RECOVERY).exists());

        // a folder where the download has a file: it stays, and nothing changes
        write(&game.join("added2/inside"), "keep");
        write(&new.join("added2"), "file");
        let error = install(&new, &[PathBuf::from("added2")], &game).unwrap_err();
        assert!(error.contains("is a folder") && error.contains("as they were"), "{error}");
        assert_eq!(read("added2/inside"), "keep");

        // The second source disappeared after extraction. Both originals must go back.
        let (new, game) = (dir.join("new2"), dir.join("game2"));
        write(&new.join("a"), "new a");
        write(&new.join("sub/b"), "new b");
        write(&game.join("a"), "old a");
        write(&game.join("sub/b"), "old b");
        fs::remove_file(new.join("sub/b")).unwrap();
        let files: Vec<PathBuf> = ["a", "sub/b"].iter().map(PathBuf::from).collect();
        let error = install(&new, &files, &game).unwrap_err();
        assert!(error.contains("as they were"), "{error}");
        assert_eq!(fs::read_to_string(game.join("a")).unwrap(), "old a");
        assert_eq!(fs::read_to_string(game.join("sub/b")).unwrap(), "old b");
        fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn rejects_duplicate_and_reserved_destinations() {
        for reserved in [LOCK, WORK_DIR, RECOVERY, ".mohlauncher-update", "mohlauncher-old-files-1", "mohlauncher-recovery.", "c:x"] {
            let name = format!("game/{}/file", reserved.to_uppercase());
            assert!(inner_path(Path::new(&name), "game").is_none());
        }
        let game = temp_dir("duplicates");
        let new = game.join(WORK_DIR);
        write(&game.join("MAIN/a"), "original");
        write_file(&new, Path::new("main/a"), &mut &b"first"[..], false).unwrap();
        assert!(write_file(&new, Path::new("main/a"), &mut &b"second"[..], false).is_err());
        assert_eq!(fs::read(new.join("main/a")).unwrap(), b"first");
        let error = install(&new, &["main/a".into(), "MAIN/a".into()], &game).unwrap_err();
        assert!(error.contains("Duplicate"), "{error}");
        assert_eq!(fs::read(game.join("MAIN/a")).unwrap(), b"original");
        assert!(!game.join(RECOVERY).exists());
        fs::remove_dir_all(game).unwrap();
    }

    #[test]
    fn failed_restore_or_removal_keeps_recovery_and_continues_rollback() {
        for placed in [false, true] {
            let game = temp_dir("rollback");
            let old = game.join(RECOVERY).join("old");
            write(&old.join("a"), "first");
            write(&old.join("b"), "second");
            write(&game.join("a"), "new");
            write(&game.join("b/blocked"), "keep");
            let moves = [("a".into(), true, true), ("b".into(), true, placed)];
            let error = rollback(&game, &moves, "test failure");
            assert!(error.contains(if placed { "remove b" } else { "restore b" }), "{error}");
            assert!(error.contains(RECOVERY) && !error.contains("as they were"), "{error}");
            assert_eq!(fs::read(game.join("a")).unwrap(), b"first");
            assert!(lock_and_clean(&game).is_err());
            assert!(before_launch(&game).is_err());
            assert_eq!(fs::read(old.join("b")).unwrap(), b"second");
            fs::remove_dir_all(game).unwrap();
        }
    }

    #[test]
    fn interruption_and_legacy_backups_survive_startup() {
        let game = temp_dir("interrupted");
        let legacy = game.join(".mohlauncher-update/1234/old/game");
        let saved = game.join("mohlauncher-old-files-1234/game");
        let staging = game.join(WORK_DIR).join("new/game");
        let old = game.join(RECOVERY).join("old").join(platform::GAME_EXE);
        write(&legacy, "legacy");
        write(&saved, "saved");
        let lock = lock_and_clean(&game).unwrap();
        write(&staging, "new");
        assert!(lock_and_clean(&game).is_err());
        assert!(before_launch(&game).is_err());
        assert!(staging.exists());
        write(&old, "original");
        drop(lock);
        assert!(needs_cleanup(&game));
        for _ in 0..2 {
            let error = lock_and_clean(&game).unwrap_err();
            assert!(error.contains(&game.join(RECOVERY).display().to_string()), "{error}");
        }
        assert!(!staging.exists());
        assert_eq!(fs::read(old).unwrap(), b"original");
        assert_eq!(fs::read(legacy).unwrap(), b"legacy");
        assert_eq!(fs::read(saved).unwrap(), b"saved");
        fs::remove_dir_all(game).unwrap();
    }

    #[test]
    fn resumes_cleanup_after_deleting_committed_backups() {
        let game = temp_dir("completed");
        let recovery = game.join(RECOVERY);
        write(&recovery.join("complete"), "");
        lock_and_clean(&game).unwrap();
        assert!(!needs_cleanup(&game));

        // Interrupted after unlinking the receipt. An old/ entry, even
        // empty, can still represent an update that needs manual repair.
        fs::create_dir(&recovery).unwrap();
        before_launch(&game).unwrap();
        assert!(!needs_cleanup(&game));
        fs::create_dir_all(recovery.join("old")).unwrap();
        assert!(before_launch(&game).is_err());
        fs::remove_dir_all(game).unwrap();
    }

    #[test]
    #[cfg(unix)]
    fn links_do_not_redirect_install_or_cleanup() {
        use std::os::unix::fs::symlink;
        let dir = temp_dir("links");
        let (game, new) = (dir.join("game"), dir.join("new"));
        fs::create_dir(&game).unwrap();
        write(&dir.join("outside/a"), "keep");
        write(&new.join("main/a"), "update");
        for link in ["main", WORK_DIR] {
            symlink(dir.join("outside"), game.join(link)).unwrap();
        }
        assert!(install(&new, &["main/a".into()], &game).is_err());
        lock_and_clean(&game).unwrap();
        assert_eq!(fs::read(dir.join("outside/a")).unwrap(), b"keep");
        fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    #[cfg(windows)]
    fn locked_file_rolls_back_and_locked_backup_waits_for_cleanup() {
        use std::os::windows::fs::OpenOptionsExt;
        let game = temp_dir("locked");
        let new = game.join("new");
        for name in ["a", "b"] {
            write(&game.join(name), "original");
            write(&new.join(name), "update");
        }
        let hold = |p| File::options().read(true).share_mode(0).open(p).unwrap();
        let locked = hold(game.join("b"));
        let files = ["a".into(), "b".into()];
        assert!(install(&new, &files, &game).unwrap_err().contains("as they were"));
        drop(locked);
        assert_eq!(fs::read(game.join("a")).unwrap(), b"original");
        assert_eq!(fs::read(game.join("b")).unwrap(), b"original");
        write(&new.join("a"), "update");
        install(&new, &files, &game).unwrap();
        let locked = hold(game.join(RECOVERY).join("old/a"));
        lock_and_clean(&game).unwrap();
        assert!(game.join(RECOVERY).join("complete").is_file());
        drop(locked);
        lock_and_clean(&game).unwrap();
        assert!(!needs_cleanup(&game));
        fs::remove_dir_all(game).unwrap();
    }

    #[test]
    fn stops_before_the_files_move_only() {
        let flags = Flags::default();
        assert!(flags.begin_install());
        assert!(!flags.stop()); // moving: the window waits
        let flags = Flags::default();
        assert!(flags.stop());
        assert!(!flags.begin_install());
    }

    #[test]
    fn refuses_an_offer_for_a_replaced_build_before_downloading() {
        let game = temp_dir("replaced");
        let exe = game.join(platform::GAME_EXE);
        let update = Update {
            installed: "abcdef0".into(),
            commit: "c".repeat(40),
            asset: "test.zip".into(),
            url: String::new(),
            size: 1,
            sha256: "0".repeat(64),
        };
        write(&exe, "1.0.0+20.1234567");
        let err = run(&update, &exe, &Flags::default(), &mut |_, _| panic!("started")).unwrap_err();
        assert!(err.contains("installed game has changed"), "{err}");
        assert!(!needs_cleanup(&game));
        fs::remove_dir_all(game).unwrap();
    }

    /// A game folder that can't be written (Linux; Windows' Program Files without admin rights is the same): the
    /// update says so before it downloads anything
    #[test]
    #[cfg(unix)]
    fn says_when_the_folder_cant_be_written() {
        use std::os::unix::fs::PermissionsExt;
        let dir = temp_dir("readonly");
        let exe = dir.join(platform::GAME_EXE);
        fs::write(&exe, "game").unwrap();
        fs::set_permissions(&dir, fs::Permissions::from_mode(0o555)).unwrap();
        let root = File::create(dir.join("probe")).is_ok(); // writes anyway
        let update = Update {
            installed: "abcdef0".into(),
            commit: "c".repeat(40),
            asset: "mohreloaded-1.0.0-linux.tar.gz".into(),
            url: "http://127.0.0.1:9/".into(),
            size: 1,
            sha256: "0".repeat(64),
        };
        if !root {
            assert!(before_launch(&dir).unwrap().is_none());
        }
        let result = run(&update, &exe, &Flags::default(), &mut |_, _| panic!("it went on"));
        fs::set_permissions(&dir, fs::Permissions::from_mode(0o755)).unwrap();
        if !root {
            let error = result.unwrap_err();
            assert!(error.starts_with("Can't write to "), "{error}");
            assert!(!dir.join(WORK_DIR).exists());
        }
        fs::remove_dir_all(&dir).unwrap();
    }

    /// Set for the copy of this test program that stands in for a running game
    const WAIT_ENV: &str = "MOHLAUNCHER_TEST_WAIT";

    /// The stand-in game: waits until its parent closes the pipe, else passes at once
    #[test]
    fn waits_when_asked() {
        if std::env::var_os(WAIT_ENV).is_some() {
            let _ = io::stdin().read(&mut [0]);
        }
    }

    /// A program running from the game's file: is_running sees it, and install still puts the new file in its place.
    /// On Windows the running one can only be moved aside, as the launcher's own is when an update replaces it.
    #[test]
    #[cfg(any(windows, target_os = "linux"))]
    fn replaces_a_running_program() {
        use std::process::{Command, Stdio};
        let dir = temp_dir("running");
        let (new, game) = (dir.join("new"), dir.join("game"));
        let old = game.join(RECOVERY).join("old");
        let exe = game.join(platform::GAME_EXE);
        fs::create_dir_all(&game).unwrap();
        // A copy of this test program works even when /bin/sleep dispatches
        // by executable name and cannot run under the game's filename.
        fs::copy(std::env::current_exe().unwrap(), &exe).unwrap();
        assert!(!platform::is_running(&exe));
        let mut child = Command::new(&exe)
            .args(["--exact", "update::tests::waits_when_asked"])
            .env(WAIT_ENV, "1")
            .stdin(Stdio::piped())
            .stdout(Stdio::null())
            .spawn()
            .unwrap();
        let started = std::time::Instant::now();
        while !platform::is_running(&exe) {
            assert!(started.elapsed() < Duration::from_secs(10), "is_running doesn't see {}", exe.display());
            std::thread::sleep(Duration::from_millis(50));
        }

        write(&new.join(platform::GAME_EXE), "the new game");
        let done = install(&new, &[PathBuf::from(platform::GAME_EXE)], &game);
        let still_running = child.try_wait().unwrap().is_none();
        assert!(child.wait().unwrap().success()); // closes stdin
        assert_eq!(done.unwrap(), [PathBuf::from(platform::GAME_EXE)]);
        assert!(still_running, "the program stopped while its file moved");
        assert_eq!(fs::read_to_string(&exe).unwrap(), "the new game");
        assert!(old.join(platform::GAME_EXE).is_file());
        assert!(!platform::is_running(&exe));
        lock_and_clean(&game).unwrap();
        assert!(!needs_cleanup(&game));
        fs::remove_dir_all(&dir).unwrap();
    }

    /// The whole update against the real release, into a folder whose game is an older build (its version names a
    /// commit the release's comes after): `cargo test -- --ignored` (downloads this system's build)
    #[test]
    #[ignore]
    fn updates_from_the_release() {
        let dir = temp_dir("release");
        let exe = dir.join(platform::GAME_EXE);
        fs::write(&exe, b"\0OpenMoHAA 0.83.0-unstable+55.6f4c673 linux-x86_64\0").unwrap();
        write(&dir.join("main/Pak0.pk3"), "");
        write(&dir.join("mohlauncher.json"), "{\"game\": 1}");

        if ASSET.is_none() {
            return; // no download for this system
        }
        let update = check(&exe).unwrap().expect("the release is newer than 6f4c673");
        assert_eq!(update.commit.len(), 40);
        assert!(update.size > 1_000_000 && update.sha256.len() == 64, "{update:?}");

        let mut last = (Stage::Download, 0);
        let changed = run(&update, &exe, &Flags::default(), &mut |stage, done| last = (stage, done)).unwrap();
        assert_eq!(last.0, Stage::Install);
        assert!(changed.contains(&PathBuf::from(platform::GAME_EXE)), "{changed:?}");
        let commit = build_commit(&fs::read(&exe).unwrap()).unwrap();
        assert!(update.commit.starts_with(&commit));
        assert!(!dir.join(WORK_DIR).exists());
        assert_eq!(fs::read_to_string(dir.join("mohlauncher.json")).unwrap(), "{\"game\": 1}");
        assert!(check(&exe).unwrap().is_none(), "up to date now");
        fs::remove_dir_all(&dir).unwrap();
    }
}
