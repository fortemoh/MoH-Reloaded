//! What differs between Windows and Linux: where the game and the launcher keep their files, the display's sizes,
//! and how a join link reaches the launcher.

use crate::logic::{plain_path, Resolution};
use std::path::{Path, PathBuf};

#[cfg(windows)]
pub const GAME_EXE: &str = "mohreloaded.exe";
#[cfg(not(windows))]
pub const GAME_EXE: &str = "mohreloaded";

fn env_path(name: &str) -> Option<PathBuf> {
    std::env::var_os(name).filter(|v| !v.is_empty()).map(PathBuf::from)
}

/// Where the game keeps its configs when it isn't told otherwise (its Sys_DefaultHomeConfigPath): only read, to
/// carry the settings of earlier starts over into the game folder
pub fn engine_homes() -> Vec<PathBuf> {
    let mut homes = Vec::new();
    #[cfg(windows)]
    if let Some(app_data) = env_path("APPDATA") {
        homes.push(app_data.join("openmohaa"));
    }
    #[cfg(not(windows))]
    {
        let home = env_path("HOME");
        if let Some(xdg) = env_path("XDG_CONFIG_HOME") {
            homes.push(xdg.join("openmohaa"));
        } else if let Some(home) = &home {
            homes.push(home.join(".config").join("openmohaa"));
        }
        if let Some(home) = &home {
            homes.push(home.join(".openmohaa")); // upstream's layout before XDG
        }
    }
    homes
}

/// The launcher's own file (links resolved, as a plain path), as it was when it started
pub fn own_exe() -> Option<PathBuf> {
    std::env::current_exe().ok().map(|exe| exe.canonicalize().ok().map(|exe| plain_path(&exe)).unwrap_or(exe))
}

/// The folder the launcher is in: the game folder, if the game is beside it
pub fn own_folder() -> PathBuf {
    own_exe().and_then(|exe| exe.parent().map(Path::to_path_buf)).unwrap_or_else(|| PathBuf::from("."))
}

/// A program running from this file (the game, whose files an update would replace): a process of the player's whose
/// program it is
#[cfg(not(windows))]
pub fn is_running(exe: &Path) -> bool {
    let Ok(exe) = exe.canonicalize() else { return false };
    let Ok(processes) = std::fs::read_dir("/proc") else { return false };
    processes.flatten().any(|p| std::fs::read_link(p.path().join("exe")).is_ok_and(|program| program == exe))
}

/// A program running from this file (the game, whose files an update would replace): Windows doesn't let a running
/// program's file be opened for writing (nothing is written)
#[cfg(windows)]
pub fn is_running(exe: &Path) -> bool {
    const ERROR_SHARING_VIOLATION: i32 = 32;
    let opened = std::fs::OpenOptions::new().write(true).open(exe);
    matches!(opened, Err(e) if e.raw_os_error() == Some(ERROR_SHARING_VIOLATION))
}

/// A data folder (main, mainta, maintt), in any case: retail folders sometimes come as MAIN or MainTA
pub fn has_subdir(folder: &Path, name: &str) -> bool {
    if folder.join(name).is_dir() {
        return true;
    }
    std::fs::read_dir(folder).is_ok_and(|entries| {
        entries.flatten().any(|e| e.file_name().to_string_lossy().eq_ignore_ascii_case(name) && e.path().is_dir())
    })
}

/// A web page in the default browser
pub fn open_url(url: &str) {
    #[cfg(windows)]
    {
        use windows_sys::Win32::UI::Shell::ShellExecuteW;
        use windows_sys::Win32::UI::WindowsAndMessaging::SW_SHOWNORMAL;
        let wide = |s: &str| s.encode_utf16().chain(Some(0)).collect::<Vec<u16>>();
        let (verb, file) = (wide("open"), wide(url));
        // SAFETY: both strings are NUL-terminated and outlive the call
        unsafe {
            ShellExecuteW(
                std::ptr::null_mut(),
                verb.as_ptr(),
                file.as_ptr(),
                std::ptr::null(),
                std::ptr::null(),
                SW_SHOWNORMAL,
            );
        }
    }
    #[cfg(not(windows))]
    if let Ok(mut child) = std::process::Command::new("xdg-open").arg(url).spawn() {
        // reaped when it's done
        std::thread::spawn(move || child.wait());
    }
}

/// Join links (`mohreloaded://`) open this launcher from now on, for this user: the link type's three values in the
/// registry. Written only when the command isn't this one already, and the command last, so that a start after a
/// write that stopped halfway repairs it.
#[cfg(windows)]
pub fn register_links(own_exe: &Path) {
    use windows_sys::Win32::System::Registry::{
        RegGetValueW, RegSetKeyValueW, HKEY_CURRENT_USER, REG_SZ, RRF_RT_REG_SZ,
    };
    let Some(exe) = own_exe.to_str() else { return };
    let wide = |s: &str| s.encode_utf16().chain(Some(0)).collect::<Vec<u16>>();
    let key = wide(r"Software\Classes\mohreloaded");
    let command_key = wide(r"Software\Classes\mohreloaded\shell\open\command");
    // (a Windows path has no quote of its own)
    let command = wide(&format!("\"{exe}\" --uri \"%1\""));
    let mut found = vec![0u16; command.len()];
    let mut size = (found.len() * 2) as u32;
    // SAFETY: the strings are NUL-terminated and outlive the calls; each size is its buffer's, in bytes
    unsafe {
        let read = RegGetValueW(
            HKEY_CURRENT_USER,
            command_key.as_ptr(),
            std::ptr::null(),
            RRF_RT_REG_SZ,
            std::ptr::null_mut(),
            found.as_mut_ptr().cast(),
            &mut size,
        );
        if read == 0 && found == command {
            return;
        }
        // (a key that isn't there yet is made; no name is the key's default value)
        let set = |key: &[u16], name: *const u16, data: &[u16]| {
            let size = (data.len() * 2) as u32;
            RegSetKeyValueW(HKEY_CURRENT_USER, key.as_ptr(), name, REG_SZ, data.as_ptr().cast(), size) == 0
        };
        let (unnamed, protocol) = (std::ptr::null(), wide("URL Protocol"));
        let _ = set(&key, unnamed, &wide("URL:MoH Reloaded link"))
            && set(&key, protocol.as_ptr(), &wide(""))
            && set(&command_key, unnamed, &command);
    }
}

/// Join links (`mohreloaded://`) open this launcher from now on, for this user: a desktop entry for the link type,
/// and that entry as the type's application in mimeapps.list. Each is written only when it isn't so already.
#[cfg(not(windows))]
pub fn register_links(own_exe: &Path) {
    let home = env_path("HOME");
    let base = |name: &str, default: &str| {
        env_path(name).filter(|path| path.is_absolute()).or_else(|| home.as_ref().map(|home| home.join(default)))
    };
    let (Some(entry), Some(data), Some(config)) =
        (desktop_entry(own_exe), base("XDG_DATA_HOME", ".local/share"), base("XDG_CONFIG_HOME", ".config"))
    else {
        return;
    };
    let applications = data.join("applications");
    let path = applications.join(LINKS_ENTRY);
    if std::fs::read_to_string(&path).ok().as_ref() != Some(&entry)
        && std::fs::create_dir_all(&applications).and_then(|()| std::fs::write(&path, entry)).is_err()
    {
        return;
    }

    // mimeapps.list, or the file a link in its place leads to (a dotfile manager's): the link stays
    let list = config.join("mimeapps.list");
    let list = match list.canonicalize() {
        Ok(target) => target,
        Err(_) if list.is_symlink() => return,
        Err(_) => list,
    };
    // left alone when it can't be both read and written, or isn't text
    let mut old = String::new();
    match std::fs::File::options().read(true).write(true).open(&list) {
        Ok(mut file) => {
            if std::io::Read::read_to_string(&mut file, &mut old).is_err() {
                return;
            }
        }
        Err(error) if error.kind() == std::io::ErrorKind::NotFound => {}
        Err(_) => return,
    }
    let new = with_default(&old);
    if new == old {
        return;
    }
    // a new file in place of the old one, with its mode
    let tmp = list.with_extension("list.mohlauncher.tmp");
    let _ = std::fs::create_dir_all(&config);
    let written = std::fs::write(&tmp, new).is_ok()
        && std::fs::metadata(&list).map_or(true, |old| std::fs::set_permissions(&tmp, old.permissions()).is_ok())
        && std::fs::rename(&tmp, &list).is_ok();
    if !written {
        let _ = std::fs::remove_file(&tmp);
    }
}

#[cfg(not(windows))]
const LINKS_ENTRY: &str = "mohreloaded-links.desktop";

/// The desktop entry that opens a join link with the launcher. None for a path that isn't Unicode, or that an entry
/// can't hold (`=`) or only escaped (desktops don't agree on how to read that): links stay unregistered then.
#[cfg(not(windows))]
fn desktop_entry(exe: &Path) -> Option<String> {
    let exe = exe.to_str().filter(|exe| !exe.contains(|c: char| "\"`$\\%=".contains(c) || c.is_control()))?;
    // in quotes only where an entry asks for them: xdg-open, on a desktop it doesn't know, can't read them
    let quote = if exe.contains(|c: char| " '<>~|&;*?#()".contains(c)) { "\"" } else { "" };
    Some(format!(
        "[Desktop Entry]\nType=Application\nName=MoH Reloaded links\nExec={quote}{exe}{quote} --uri %u\n\
         NoDisplay=true\nMimeType=x-scheme-handler/mohreloaded;\n"
    ))
}

/// A mimeapps.list with the launcher's entry as the application for join links: the default one, and one the desktop
/// knows for them (`[Added Associations]`). A browser in a sandbox (a snap, a Flatpak) opens a link through the
/// desktop's portal, which offers the known applications only: with the default alone it has none to offer. That one
/// line of each section is replaced or added (the section too, if there is none), every other byte kept.
#[cfg(not(windows))]
fn with_default(old: &str) -> String {
    const KEY: &str = "x-scheme-handler/mohreloaded";
    let default = with_line(old, "[Default Applications]", KEY, &format!("{KEY}={LINKS_ENTRY}"));
    with_line(&default, "[Added Associations]", KEY, &format!("{KEY}={LINKS_ENTRY};"))
}

/// A key file with `line` as its section's line for `key`
#[cfg(not(windows))]
fn with_line(old: &str, section: &str, key: &str, line: &str) -> String {
    let mut new = String::new();
    let (mut inside, mut section_end, mut found) = (false, None, false);
    for old_line in old.split_inclusive('\n') {
        let text = old_line.trim();
        if text.starts_with('[') {
            inside = text == section;
        } else if inside && text.split_once('=').is_some_and(|(name, _)| name.trim() == key) {
            found = true;
            new += line;
            new += &old_line[old_line.trim_end_matches(['\r', '\n']).len()..];
            continue;
        }
        new += old_line;
        if inside && section_end.is_none() {
            section_end = Some(new.len());
        }
    }
    if !found {
        // after the section's header, else in a section of its own at the end
        let at = section_end.unwrap_or(new.len());
        let before = if new[..at].ends_with('\n') || at == 0 { "" } else { "\n" };
        let header = if section_end.is_some() { String::new() } else { format!("{section}\n") };
        new.insert_str(at, &format!("{before}{header}{line}\n"));
    }
    new
}

/// The retail game's data: main/Pak0.pk3, in any case
pub fn has_game_data(folder: &Path) -> bool {
    let find = |dir: &Path, name: &str| -> Option<PathBuf> {
        let exact = dir.join(name);
        if exact.exists() {
            return Some(exact);
        }
        std::fs::read_dir(dir)
            .ok()?
            .flatten()
            .find(|e| e.file_name().to_string_lossy().eq_ignore_ascii_case(name))
            .map(|e| e.path())
    };
    find(folder, "main").filter(|m| m.is_dir()).and_then(|main| find(&main, "Pak0.pk3")).is_some_and(|p| p.is_file())
}

/// The display's own sizes and the desktop's
#[cfg(windows)]
pub fn display_sizes() -> (Vec<Resolution>, Option<Resolution>) {
    use windows_sys::Win32::Graphics::Gdi::{EnumDisplaySettingsW, DEVMODEW, ENUM_CURRENT_SETTINGS};
    let mut modes = Vec::new();
    let mut desktop = None;
    // SAFETY: DEVMODEW is plain data; dmSize tells the call its size
    unsafe {
        let mut dm: DEVMODEW = std::mem::zeroed();
        dm.dmSize = std::mem::size_of::<DEVMODEW>() as u16;
        if EnumDisplaySettingsW(std::ptr::null(), ENUM_CURRENT_SETTINGS, &mut dm) != 0 {
            desktop = Some(Resolution { width: dm.dmPelsWidth as i32, height: dm.dmPelsHeight as i32 });
        }
        let mut i = 0;
        while EnumDisplaySettingsW(std::ptr::null(), i, &mut dm) != 0 {
            modes.push(Resolution { width: dm.dmPelsWidth as i32, height: dm.dmPelsHeight as i32 });
            i += 1;
        }
    }
    (modes, desktop)
}

/// The display's own sizes and the desktop's, from the kernel's list of each connected output's modes (under X11
/// and Wayland alike); the first mode is the output's preferred one
#[cfg(not(windows))]
pub fn display_sizes() -> (Vec<Resolution>, Option<Resolution>) {
    let mut modes = Vec::new();
    let mut desktop = None;
    let mut outputs: Vec<PathBuf> = std::fs::read_dir("/sys/class/drm")
        .map(|entries| entries.flatten().map(|e| e.path()).collect())
        .unwrap_or_default();
    outputs.sort();
    for output in outputs {
        let connected = std::fs::read_to_string(output.join("status")).is_ok_and(|s| s.trim() == "connected");
        if !connected {
            continue;
        }
        let Ok(list) = std::fs::read_to_string(output.join("modes")) else { continue };
        for line in list.lines() {
            let line = line.trim_end_matches(|c: char| !c.is_ascii_digit());
            if let Some((w, h)) = line.split_once('x') {
                if let (Ok(width), Ok(height)) = (w.parse(), h.parse()) {
                    let r = Resolution { width, height };
                    desktop.get_or_insert(r);
                    modes.push(r);
                }
            }
        }
    }
    (modes, desktop)
}

#[cfg(all(test, not(windows)))]
mod tests {
    use super::*;

    #[test]
    fn builds_the_link_registration() {
        let entry = |exec: &str| {
            format!(
                "[Desktop Entry]\nType=Application\nName=MoH Reloaded links\nExec={exec} --uri %u\nNoDisplay=true\n\
                 MimeType=x-scheme-handler/mohreloaded;\n"
            )
        };
        let plain = "/home/player/Games/MOHAA-1.12_\u{00FC}/mohlauncher";
        assert_eq!(desktop_entry(Path::new(plain)), Some(entry(plain)));
        for c in " '<>~|&;*?#()".chars() {
            let path = format!("/home/player/My{c}Games/mohlauncher");
            assert_eq!(desktop_entry(Path::new(&path)), Some(entry(&format!("\"{path}\""))));
        }
        for c in ['"', '`', '$', '\\', '%', '=', '\n', '\u{7f}'] {
            assert_eq!(desktop_entry(Path::new(&format!("/games/a{c}b/mohlauncher"))), None, "{c:?}");
        }
        let not_unicode: &std::ffi::OsStr = std::os::unix::ffi::OsStrExt::from_bytes(b"/games/\xff/mohlauncher");
        assert_eq!(desktop_entry(Path::new(not_unicode)), None);

        // the default application, and one the desktop knows for the links
        const LINE: &str = "x-scheme-handler/mohreloaded=mohreloaded-links.desktop\n";
        const KNOWN: &str = "x-scheme-handler/mohreloaded=mohreloaded-links.desktop;\n";
        let default = format!("[Default Applications]\n{LINE}");
        let added = format!("[Added Associations]\n{KNOWN}");
        // an empty file, and files without one section or the other
        assert_eq!(with_default(""), format!("{default}{added}"));
        let other = "text/html=firefox.desktop;";
        let both = format!("{added}{other}\n{default}");
        assert_eq!(with_default(&format!("[Added Associations]\n{other}\n")), both);
        assert_eq!(with_default(&format!("[Added Associations]\n{other}")), both);
        assert_eq!(with_default("[Default Applications]"), format!("{default}{added}"));
        // sections with other lines: right after their headers, and an old line replaced where it is
        let old = "text/html=firefox.desktop\n\n[Added Associations]\nx-scheme-handler/mohreloaded=other.desktop;\n";
        assert_eq!(
            with_default(&format!("# mine\n[Default Applications]\n{old}")),
            format!("# mine\n{default}text/html=firefox.desktop\n\n{added}")
        );
        // ... with its line ending
        assert_eq!(
            with_default("[Default Applications]\r\na/b=c.desktop\r\n x-scheme-handler/mohreloaded = old.desktop;\r\n"),
            format!("[Default Applications]\r\na/b=c.desktop\r\n{}\r\n{added}", LINE.trim_end())
        );
        assert_eq!(
            with_default("[Default Applications]\nx-scheme-handler/mohreloaded=old.desktop"),
            format!("{default}{added}")
        );
        // already right: as it is
        for right in [format!("{default}{added}"), format!("{added}a/b=c.desktop;\n\n{default}a/b=c.desktop\n")] {
            assert_eq!(with_default(&right), right);
        }
    }
}
