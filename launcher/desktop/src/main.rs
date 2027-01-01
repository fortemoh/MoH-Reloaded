//! MoHAA Launcher for Windows and Linux. It starts the game beside it (mohreloaded.exe, mohreloaded) for the game
//! picked at the top left, with the player's name, the server and the display set here (the crosshair is the game's:
//! Options' HUD tab, or crosshair_import with a CS2 code). When the project's release has another build than that
//! game, it offers to update the game's files (update.rs). Started with `--uri` and a join link
//! (`mohreloaded://server/game`), it starts that game on that server and shows no window.

#![windows_subsystem = "windows"]

mod logic;
mod platform;
mod update;

use crate::logic::*;
use slint::{ComponentHandle, ModelRc, SharedString, VecModel};
use std::cell::RefCell;
use std::ffi::OsStr;
use std::path::{Path, PathBuf};
use std::rc::Rc;
use std::sync::mpsc::{Receiver, Sender};
use std::sync::Arc;
use std::time::{Duration, Instant, SystemTime};

slint::include_modules!();

const CVAR_DEFAULTS: [(&str, &str); 7] = [
    ("name", ""),
    // off unless the player turns it on (the game's own default is on): always passed, so the game agrees
    ("cl_discordPresence", "0"),
    ("r_mode", "-2"),
    ("r_customwidth", "1600"),
    ("r_customheight", "1024"),
    ("r_fullscreen", "1"),
    ("r_noborder", "0"),
];

/// The launcher's settings, in the game folder
const SETTINGS_FILE: &str = "mohlauncher.json";

/// Set for the launcher an update started in place of the old one: the commit it updated the game to
const UPDATED_ENV: &str = "MOHLAUNCHER_UPDATED";

/// What the dialog over the window is for
#[derive(Clone, Copy, PartialEq)]
enum Dialog {
    None,
    Message,
    ChooseFolder,
    Rename(usize),
    Remove(usize),
    /// The release has another build: update?
    Update,
    /// The update's progress, with Cancel until the files move
    Updating,
}

/// News of an update, from the thread that checks for one or runs it
enum UpdateEvent {
    /// What the release said of this game, or why there's no telling
    Checked(PathBuf, Result<update::Check, String>),
    Progress(update::Stage, u64),
    /// The files replaced or added, or what went wrong
    Done(Result<Vec<PathBuf>, String>),
}

struct State {
    /// The launcher's settings: mohlauncher.json in the game folder
    settings: Settings,
    /// The normalized settings this launcher last loaded or saved.
    saved_json: Option<String>,
    /// The launcher's own file (an update may replace it) and its folder
    own_exe: Option<PathBuf>,
    own_folder: PathBuf,
    /// The game folder chosen with the folder dialog, for this session: it's kept nowhere outside the game folder
    chosen: Option<PathBuf>,
    /// The game folder (see find_game) and the game, as last found
    folder: Option<PathBuf>,
    exe: Option<PathBuf>,
    /// The last save failed: the game folder can't be written
    unwritable: bool,
    game: usize,
    edits: CvarEdits,
    sizes: Vec<Resolution>,
    desktop: Option<Resolution>,
    resolution_entries: Vec<ResolutionEntry>,
    running: bool,
    /// The config last read, and when it was written: read again when it changes
    config_seen: (Option<PathBuf>, Option<SystemTime>),
    dialog: Dialog,
    /// The game last compared with the release: once per start and game
    update_checked: Option<PathBuf>,
    /// What it said, for the status line, and when it's asked again if there was no answer
    update_status: Option<String>,
    update_retry: Option<Instant>,
    /// The release's build, another than the game's, offered once nothing stands in the way
    update: Option<update::Update>,
    /// The update downloading or installing, and what stops it
    updating: Option<(update::Update, Arc<update::Flags>)>,
    /// The window was closed while the update's files were moving: it closes once they're in place
    quit_after_update: bool,
    /// The update threads' news (update-event says there is some)
    events: Receiver<UpdateEvent>,
    events_sender: Sender<UpdateEvent>,
}

fn modified(path: Option<&Path>) -> Option<SystemTime> {
    path.and_then(|p| std::fs::metadata(p).ok()).and_then(|m| m.modified().ok())
}

impl State {
    fn new() -> State {
        let (modes, desktop) = platform::display_sizes();
        let (events_sender, events) = std::sync::mpsc::channel();
        let mut state = State {
            game: 0,
            settings: Settings::from_json("{}"),
            saved_json: None,
            own_exe: platform::own_exe(),
            own_folder: platform::own_folder(),
            chosen: None,
            folder: None,
            exe: None,
            unwritable: false,
            edits: CvarEdits::new(&CVAR_DEFAULTS),
            sizes: resolution_list(&modes, desktop),
            desktop,
            resolution_entries: Vec::new(),
            running: false,
            config_seen: (None, None),
            dialog: Dialog::None,
            update_checked: None,
            update_status: None,
            update_retry: None,
            update: None,
            updating: None,
            quit_after_update: false,
            events,
            events_sender,
        };
        state.find_game();
        state.load_settings();
        state
    }

    /// Looks for the game folder again: the first with the game's data (main/Pak0.pk3) of the one chosen in this
    /// session, the launcher's own and the current folder; everything the launcher and the game write goes there.
    /// The game is beside the launcher (the download's folder), else in the game folder. True if the folder changed.
    fn find_game(&mut self) -> bool {
        let current = std::env::current_dir().ok();
        let folder = [self.chosen.clone(), Some(self.own_folder.clone()), current]
            .into_iter()
            .flatten()
            .find(|f| platform::has_game_data(f));
        self.exe = [Some(self.own_folder.clone()), folder.clone()]
            .into_iter()
            .flatten()
            .map(|f| f.join(platform::GAME_EXE))
            .find(|exe| exe.is_file());
        let changed = folder != self.folder;
        self.folder = folder;
        changed
    }

    /// The game folder's mohlauncher.json (none yet: the defaults), and its config
    fn load_settings(&mut self) {
        self.unwritable = false;
        self.settings = self
            .folder
            .as_ref()
            .and_then(|folder| std::fs::read_to_string(folder.join(SETTINGS_FILE)).ok())
            .map_or_else(|| Settings::from_json("{}"), |text| Settings::from_json(&text));
        self.saved_json = serde_json::to_string_pretty(&self.settings).ok();
        self.game = self.settings.game;
        // an expansion picked last time whose data has gone
        if !self.available(self.game) {
            self.game = 0;
        }
        self.reload_config();
    }

    fn can_start(&self) -> bool {
        !self.running && self.folder.is_some() && self.exe.is_some()
    }

    /// An expansion without its data can't start
    fn available(&self, game: usize) -> bool {
        game == 0 || self.folder.as_ref().is_none_or(|folder| platform::has_subdir(folder, GAME_DIRS[game]))
    }

    /// The game's config: the game folder's (the game is started with its home there), else the one an earlier
    /// start without the launcher left where the game keeps it by default, which the next start copies over
    fn config_path(&self) -> Option<PathBuf> {
        let mut homes: Vec<PathBuf> = self.folder.iter().cloned().collect();
        homes.extend(platform::engine_homes());
        find_config(&homes, self.game)
    }

    /// The configs the game kept outside the game folder before, copied into it once (for the data folders it has),
    /// so that the settings carry over; nothing is written outside the game folder
    fn import_configs(&self, folder: &Path) {
        for dir in GAME_DIRS {
            let target = folder.join(dir).join("configs").join("omconfig.cfg");
            if target.exists() || !platform::has_subdir(folder, dir) {
                continue;
            }
            let old = platform::engine_homes().into_iter().map(|h| h.join(dir).join("configs").join("omconfig.cfg"));
            if let Some(old) = old.into_iter().find(|p| p.is_file()) {
                if let Some(parent) = target.parent() {
                    let _ = std::fs::create_dir_all(parent);
                }
                let _ = std::fs::copy(&old, &target);
            }
        }
    }

    /// Starts the game, on a server if `address` isn't empty, under the install lock, which is held until the game
    /// has started. `alone`: not beside a game that is running already (a link's start; under the lock, so that two
    /// clicks start one game). An error is a dialog's title and text.
    fn launch(
        &mut self,
        folder: &Path,
        exe: &Path,
        (address, password, rcon): (&str, &str, &str),
        alone: bool,
    ) -> Result<std::process::Child, (&'static str, String)> {
        // Do not start halfway through another launcher's install. Hold the lock through spawn.
        let _guard = update::before_launch(exe.parent().unwrap_or(folder)).map_err(|e| ("Check the update", e))?;
        if alone && platform::is_running(exe) {
            return Err((LINK_TITLE, "MoH Reloaded is already running. Quit it, then open the link again.".into()));
        }
        // the settings an earlier start kept outside the game folder, carried over once; then what the config holds
        // now, so that only the changes made here are passed
        self.import_configs(folder);
        self.reload_config();
        // everything the game writes (configs, saves, screenshots, demos, logs) goes into the game folder
        let mut launch = Launch {
            game: self.game,
            homepath: folder.display().to_string(),
            address: address.into(),
            password: password.into(),
            rcon: rcon.into(),
            ..Default::default()
        };
        // the game finds its data beside itself; elsewhere it's told where
        if exe.parent().and_then(|p| p.canonicalize().ok()) != folder.canonicalize().ok() {
            launch.basepath = folder.display().to_string();
        }
        let changes = self.edits.changes();
        if !changes.iter().any(|(name, _)| name == "cl_discordPresence") {
            launch.cvars.push(("cl_discordPresence".into(), self.edits.get("cl_discordPresence").into()));
        }
        for (name, value) in changes {
            if name == "name" {
                let name_value = value.trim();
                if !name_value.is_empty() {
                    launch.cvars.push((name, name_value.to_string()));
                }
            } else {
                launch.cvars.push((name, value));
            }
        }
        std::process::Command::new(exe)
            .args(build_args(&launch))
            .current_dir(folder)
            .env_remove(UPDATED_ENV)
            .spawn()
            .map_err(|error| ("The game didn't start", format!("{}: {error}", exe.display())))
    }

    fn reload_config(&mut self) {
        let path = self.config_path();
        let cvars = path.as_deref().and_then(read_config).unwrap_or_default();
        self.edits.load(&cvars);
        raise_small_resolution(&mut self.edits);
        self.config_seen = (path.clone(), modified(path.as_deref()));
    }

    fn config_changed(&self) -> bool {
        let path = self.config_path();
        let stamp = modified(path.as_deref());
        (path, stamp) != self.config_seen
    }

    fn slot(&self) -> &GameSlot {
        &self.settings.slots[self.game]
    }

    fn slot_mut(&mut self) -> &mut GameSlot {
        &mut self.settings.slots[self.game]
    }

    fn status(&self) -> String {
        let Some(folder) = &self.folder else {
            return "No game found: choose your MOHAA folder.".into();
        };
        let folder = folder.display().to_string();
        // the home folder as ~ on Linux
        #[cfg(not(windows))]
        let folder = match std::env::var("HOME") {
            Ok(home) if !home.is_empty() && folder.starts_with(&home) => format!("~{}", &folder[home.len()..]),
            _ => folder,
        };
        // the problem first: the path may be cut off at the end
        if self.exe.is_none() {
            format!("No {} beside the launcher or in {folder}", platform::GAME_EXE)
        } else if self.unwritable {
            format!("Can't write to the game folder: {folder}")
        } else if self.running {
            format!("{} is running.", GAME_TITLES[self.game])
        } else if let Some(update) = &self.update_status {
            format!("{update} \u{b7} {folder}")
        } else {
            folder
        }
    }

    /// mohlauncher.json in the game folder, and nowhere else (with no game folder, nowhere)
    fn save(&mut self) {
        self.settings.game = self.game;
        let Some(folder) = &self.folder else { return };
        let Ok(json) = serde_json::to_string_pretty(&self.settings) else { return };
        // a new file in place of the old one, readable by the player only from its first byte: it holds
        // passwords (a temporary file left by a launcher stopped mid-save goes first: it keeps its own mode)
        let path = folder.join(SETTINGS_FILE);
        // An idle window can close after another launcher has saved newer settings.
        if self.saved_json.as_ref() == Some(&json) && path.is_file() {
            return;
        }
        let tmp = folder.join(format!("{SETTINGS_FILE}.tmp"));
        let _ = std::fs::remove_file(&tmp);
        let mut options = std::fs::OpenOptions::new();
        options.write(true).create_new(true);
        #[cfg(unix)]
        std::os::unix::fs::OpenOptionsExt::mode(&mut options, 0o600);
        let written = options.open(&tmp).and_then(|mut file| std::io::Write::write_all(&mut file, json.as_bytes())).is_ok()
            && std::fs::rename(&tmp, &path).is_ok();
        if written {
            self.saved_json = Some(json);
        } else {
            let _ = std::fs::remove_file(&tmp);
        }
        self.unwritable = !written;
    }

    /// Something stands in the way: no game, or a game folder that can't be written
    fn problem(&self) -> bool {
        self.folder.is_none() || self.exe.is_none() || self.unwritable
    }
}

type Shared = Rc<RefCell<State>>;

fn int(value: &str) -> i32 {
    value.trim().parse::<f64>().map_or(0, |v| v.round() as i32)
}

fn strings(list: impl IntoIterator<Item = String>) -> ModelRc<SharedString> {
    ModelRc::new(VecModel::from(list.into_iter().map(SharedString::from).collect::<Vec<_>>()))
}

fn show_status(ui: &LauncherWindow, st: &State) {
    ui.set_game(st.game as i32);
    ui.set_sh_available(st.available(1));
    ui.set_bt_available(st.available(2));
    ui.set_status(st.status().into());
    ui.set_status_warning(st.problem());
    let can_start = st.can_start();
    ui.set_can_start(can_start);
    ui.set_running(st.running);
    ui.set_close_on_start(st.settings.close_on_start);
    ui.set_can_connect(can_start && !st.slot().address.trim().is_empty());
}

fn show_fields(ui: &LauncherWindow, st: &State) {
    let slot = st.slot();
    ui.set_address(slot.address.as_str().into());
    ui.set_password(slot.password.as_str().into());
    ui.set_rcon(slot.rcon.as_str().into());
}

fn show_servers(ui: &LauncherWindow, st: &State) {
    let address = st.slot().address.trim();
    let listed = listed_servers(&st.settings, st.game);
    ui.set_list_rows(LIST_ROWS as i32);
    ui.set_list_full(st.settings.rows(st.game) >= LIST_ROWS);
    ui.set_can_bookmark(!address.is_empty() && st.settings.can_bookmark(st.game, address));
    ui.set_bookmarked(!address.is_empty() && listed.iter().any(|l| same_address(&l.server.address, address)));
    let items: Vec<ServerItem> = listed
        .iter()
        .map(|l| ServerItem {
            name: l.server.label.as_str().into(),
            address: l.server.address.as_str().into(),
            selected: !address.is_empty() && same_address(&l.server.address, address),
            builtin: l.builtin,
        })
        .collect();
    ui.set_servers(ModelRc::new(VecModel::from(items)));
}

fn show_display(ui: &LauncherWindow, st: &mut State) {
    let (entries, index) = resolution_entries(&st.sizes, st.desktop, &st.edits);
    ui.set_resolutions(strings(entries.iter().map(ResolutionEntry::label)));
    ui.set_resolution_index(index as i32);
    st.resolution_entries = entries;
    ui.set_mode_index(mode_from_cvars(st.edits.get("r_fullscreen"), st.edits.get("r_noborder")) as i32);
}

fn show_cvars(ui: &LauncherWindow, st: &mut State) {
    if ui.get_name().as_str() != st.edits.get("name") {
        ui.set_name(st.edits.get("name").into());
    }
    ui.set_discord_presence(int(st.edits.get("cl_discordPresence")) != 0);
    show_display(ui, st);
}

fn show_all(ui: &LauncherWindow, st: &mut State) {
    show_status(ui, st);
    show_fields(ui, st);
    show_servers(ui, st);
    show_cvars(ui, st);
}

fn show_dialog(ui: &LauncherWindow, st: &mut State, dialog: Dialog, title: &str, text: &str, ok: &str, cancel: &str) {
    st.dialog = dialog;
    ui.set_dialog_title(title.into());
    ui.set_dialog_text(text.into());
    ui.set_dialog_ok(ok.into());
    ui.set_dialog_cancel(cancel.into());
    ui.set_dialog_input(false);
    ui.set_dialog_progress(-1.0);
    ui.set_dialog_visible(true);
}

fn show_input(ui: &LauncherWindow, st: &mut State, dialog: Dialog, title: &str, text: &str, value: &str, ok: &str) {
    show_dialog(ui, st, dialog, title, text, ok, "Cancel");
    ui.set_dialog_value(value.into());
    ui.set_dialog_input(true);
}

fn close_dialog(ui: &LauncherWindow, st: &mut State) {
    st.dialog = Dialog::None;
    ui.set_dialog_visible(false);
    ui.set_dialog_progress(-1.0);
}

fn select_game(ui: &LauncherWindow, st: &mut State, game: usize) {
    if game == st.game || !st.available(game) {
        return;
    }
    st.game = game;
    st.reload_config();
    st.save();
    show_all(ui, st);
}

const FIND_GAME_TEXT: &str = "Choose the folder Medal of Honor: Allied Assault is installed in: the one with main/ \
     (Pak0.pk3 to Pak6.pk3), and mainta/ and maintt/ for the expansions.";

/// The prompt for the game folder, over the window
fn ask_for_folder(ui: &LauncherWindow, st: &mut State, title: &str, text: &str) {
    show_dialog(ui, st, Dialog::ChooseFolder, title, text, "Choose folder\u{2026}", "Not now");
}

/// The native folder dialog, modal to the window; the state isn't borrowed while it is open
fn choose_folder(ui: &LauncherWindow, state: &Shared) {
    let start_dir = {
        let st = state.borrow();
        st.folder.clone().unwrap_or_else(|| st.own_folder.clone())
    };
    let Some(folder) = rfd::FileDialog::new()
        .set_title("Choose your MOHAA folder: the one with main/")
        .set_directory(start_dir)
        .set_parent(&ui.window().window_handle())
        .pick_folder()
    else {
        return;
    };
    let mut st = state.borrow_mut();
    if !platform::has_game_data(&folder) {
        let text = format!("{} has no main/ with Pak0.pk3.\n\n{FIND_GAME_TEXT}", folder.display());
        ask_for_folder(ui, &mut st, "No game there", &text);
        return;
    }
    let same = folder.canonicalize().ok() == st.own_folder.canonicalize().ok();
    st.chosen = if same { None } else { Some(folder) };
    st.find_game();
    st.load_settings();
    show_all(ui, &mut st);
}

/// The selected folder can disappear or reappear between timer ticks.
fn refresh_folder(ui: &LauncherWindow, st: &mut State) -> bool {
    if !st.find_game() {
        return false;
    }
    st.load_settings();
    show_all(ui, st);
    // Bookmark indices belong to the previous folder.
    if matches!(st.dialog, Dialog::Rename(_) | Dialog::Remove(_))
        || (st.folder.is_some() && st.dialog == Dialog::ChooseFolder)
    {
        close_dialog(ui, st);
    }
    true
}

const NO_GAME_TITLE: &str = "The game isn't here";

fn no_game_text(folder: &Path) -> String {
    format!(
        "{} isn't beside the launcher or in {}: keep MoHAA Launcher with the files of the download it came in.",
        platform::GAME_EXE,
        folder.display()
    )
}

fn start(ui: &LauncherWindow, state: &Shared, connect: bool) {
    let mut st = state.borrow_mut();
    if st.running || st.dialog != Dialog::None {
        return;
    }
    if refresh_folder(ui, &mut st) && st.folder.is_some() {
        let text = "The game folder changed. Check the folder and settings before starting the game.";
        show_dialog(ui, &mut st, Dialog::Message, "Game folder changed", text, "OK", "");
        return;
    }
    let Some(folder) = st.folder.clone() else {
        ask_for_folder(ui, &mut st, "Where is MOHAA?", FIND_GAME_TEXT);
        return;
    };
    let Some(exe) = st.exe.clone() else {
        show_dialog(ui, &mut st, Dialog::Message, NO_GAME_TITLE, &no_game_text(&folder), "OK", "");
        return;
    };
    // (joining a server doesn't keep it: only Bookmark does)
    let slot = if connect { st.slot().clone() } else { GameSlot::default() };
    let address = slot.address.trim();
    if connect && address.is_empty() {
        return;
    }
    st.save();
    match st.launch(&folder, &exe, (address, &slot.password, &slot.rcon), false) {
        Ok(mut child) => {
            st.running = true;
            st.edits.applied();
            let weak = ui.as_weak();
            std::thread::spawn(move || {
                let _ = child.wait();
                let _ = weak.upgrade_in_event_loop(|ui| ui.invoke_game_exited());
            });
            // the settings are saved above; the game keeps running on its own
            if st.settings.close_on_start {
                let _ = slint::quit_event_loop();
            }
        }
        Err((title, text)) => show_dialog(ui, &mut st, Dialog::Message, title, &text, "OK", ""),
    }
    show_status(ui, &st);
    show_servers(ui, &st);
}

const LINK_TITLE: &str = "Join link";

/// Starts the game on a join link's server, with no window. An error is the title and text of what the window then
/// shows.
fn open_link(arg: &OsStr) -> Result<(), (&'static str, String)> {
    let link = arg.to_str().and_then(parse_link).ok_or((LINK_TITLE, "This link can't be used.".into()))?;
    // a state of its own that is never saved: nothing of a link reaches mohlauncher.json
    let mut st = State::new();
    // (the window asks for the folder itself)
    let folder = st.folder.clone().ok_or(("Where is MOHAA?", FIND_GAME_TEXT.into()))?;
    if !st.available(link.game) {
        let (title, dir) = (GAME_TITLES[link.game], GAME_DIRS[link.game]);
        return Err((LINK_TITLE, format!("{title} isn't in {}: it has no {dir}/ folder.", folder.display())));
    }
    let exe = st.exe.clone().ok_or_else(|| (NO_GAME_TITLE, no_game_text(&folder)))?;
    // the link's game with its own config, as if it had been the one picked
    st.game = link.game;
    st.edits = CvarEdits::new(&CVAR_DEFAULTS);
    // the link's password, else the one kept for the server; an RCON password only ever comes from the list
    let saved = st.slot().servers.iter().find(|s| same_address(&s.address, &link.server)).cloned().unwrap_or_default();
    let password = if link.password.is_empty() { &saved.password } else { &link.password };
    st.launch(&folder, &exe, (&link.server, password, &saved.rcon), true).map(drop)
}

fn dialog_accepted(ui: &LauncherWindow, st: &mut State) {
    let dialog = st.dialog;
    let value = ui.get_dialog_value().to_string();
    close_dialog(ui, st);
    match dialog {
        Dialog::Rename(i) => {
            if let Some(server) = st.slot_mut().servers.get_mut(i) {
                let name = value.trim();
                server.label = if name.is_empty() { server.address.clone() } else { name.to_string() };
            }
            st.save();
            show_servers(ui, st);
            show_status(ui, st);
        }
        Dialog::Remove(i) => {
            if i < st.slot().servers.len() {
                st.slot_mut().servers.remove(i);
            }
            st.save();
            show_servers(ui, st);
            show_status(ui, st);
        }
        Dialog::ChooseFolder | Dialog::Message | Dialog::Update | Dialog::Updating | Dialog::None => {}
    }
}

/// Passes an update's news to the window's thread
fn send(sender: &Sender<UpdateEvent>, weak: &slint::Weak<LauncherWindow>, event: UpdateEvent) {
    if sender.send(event).is_ok() {
        let _ = weak.upgrade_in_event_loop(|ui| ui.invoke_update_event());
    }
}

/// Asks the release, from another thread, whether it has another build than the game found: once per start and game,
/// again every 5 minutes while there's no answer, and not while an update runs.
fn check_for_update(ui: &LauncherWindow, st: &mut State) {
    // The timer can find a different executable while an offer is open.
    if st.dialog == Dialog::Update && st.exe != st.update_checked {
        st.update = None;
        close_dialog(ui, st);
    }
    if st.updating.is_some() || st.dialog != Dialog::None {
        return;
    }
    // An interruption can leave the game executable itself in the recovery folder.
    let exe = st.exe.clone().or_else(|| {
        [Some(&st.own_folder), st.folder.as_ref()].into_iter().flatten()
            .find(|folder| update::needs_cleanup(folder))
            .map(|folder| folder.join(platform::GAME_EXE))
    });
    let Some(exe) = exe else { return };
    if st.update_checked.as_ref() != Some(&exe) {
        st.update_status = None;
    } else if st.update_retry.is_none_or(|at| at > Instant::now()) {
        return;
    }
    st.update_retry = None;
    st.update_checked = Some(exe.clone());
    st.update = None;
    if let Some(folder) = exe.parent().filter(|p| update::needs_cleanup(p)) {
        if let Err(error) = update::lock_and_clean(folder) {
            show_dialog(ui, st, Dialog::Message, "Check the update", &error, "OK", "");
            return;
        }
    }
    if st.exe.is_none() {
        return;
    }
    let (sender, weak) = (st.events_sender.clone(), ui.as_weak());
    std::thread::spawn(move || {
        let result = update::check(&exe);
        send(&sender, &weak, UpdateEvent::Checked(exe, result));
    });
}

fn short(commit: &str) -> &str {
    commit.get(..8).unwrap_or(commit)
}

/// The build found, offered when nothing stands in the way: no other question open, and the game not running
fn offer_update(ui: &LauncherWindow, st: &mut State) {
    if st.dialog != Dialog::None || st.running || st.updating.is_some() {
        return;
    }
    let (Some(_), Some(exe)) = (&st.update, &st.exe) else { return };
    if platform::is_running(exe) {
        return;
    }
    let text = "Your game isn't the latest release of MoHAA Reloaded. Update now?";
    show_dialog(ui, st, Dialog::Update, "Update available", text, "Update", "Not now");
}

/// Yes to the update: it downloads and installs on another thread, the dialog shows how far it has got
fn start_update(ui: &LauncherWindow, st: &mut State) {
    let (Some(found), Some(exe)) = (st.update.take(), st.exe.clone()) else { return };
    if platform::is_running(&exe) {
        let text =
            format!("{} is running: once it has quit, MoHAA Launcher offers the update again.", platform::GAME_EXE);
        st.update = Some(found);
        show_dialog(ui, st, Dialog::Message, "Close the game first", &text, "OK", "");
        return;
    }
    let flags = Arc::new(update::Flags::default());
    st.updating = Some((found.clone(), flags.clone()));
    show_dialog(ui, st, Dialog::Updating, "Updating", &format!("Downloading {}\u{2026}", found.asset), "", "Cancel");
    ui.set_dialog_progress(0.0);
    let (sender, weak) = (st.events_sender.clone(), ui.as_weak());
    std::thread::spawn(move || {
        // the bar moves a few times a second
        let mut shown: Option<Instant> = None;
        let mut report = |stage: update::Stage, done: u64| {
            if stage != update::Stage::Download || shown.is_none_or(|t| t.elapsed() >= Duration::from_millis(100)) {
                shown = Some(Instant::now());
                send(&sender, &weak, UpdateEvent::Progress(stage, done));
            }
        };
        let result = update::run(&found, &exe, &flags, &mut report);
        send(&sender, &weak, UpdateEvent::Done(result));
    });
}

fn show_update_progress(ui: &LauncherWindow, st: &State, stage: update::Stage, done: u64) {
    let Some((found, flags)) = &st.updating else { return };
    // after Cancel, only the files moving (it came too late) is news
    if st.dialog != Dialog::Updating || (flags.stopped() && stage != update::Stage::Install) {
        return;
    }
    let mb = |bytes: u64| bytes as f64 / 1e6;
    match stage {
        update::Stage::Download => {
            let text = format!("Downloading {}: {:.1} of {:.1} MB", found.asset, mb(done), mb(found.size));
            ui.set_dialog_text(text.into());
            ui.set_dialog_progress((done as f64 / found.size.max(1) as f64) as f32);
        }
        update::Stage::Unpack => {
            ui.set_dialog_text(format!("Unpacking {}\u{2026}", found.asset).into());
            ui.set_dialog_progress(1.0);
        }
        update::Stage::Install => {
            ui.set_dialog_text("Putting the new files in place\u{2026}".into());
            ui.set_dialog_cancel("".into());
        }
    }
}

/// Cancel: the update stops and the dialog closes when it has, unless its files are moving already
fn cancel_update(ui: &LauncherWindow, st: &State) {
    let Some((_, flags)) = &st.updating else { return };
    let text = if flags.stop() { "Cancelling\u{2026}" } else { "Putting the new files in place\u{2026}" };
    ui.set_dialog_text(text.into());
    ui.set_dialog_cancel("".into());
}

/// The update ended. If it replaced MoHAA Launcher itself, the new one starts in its place and says so; otherwise
/// this one does.
fn finish_update(ui: &LauncherWindow, st: &mut State, result: Result<Vec<PathBuf>, String>) {
    let Some((found, _)) = st.updating.take() else { return };
    close_dialog(ui, st);
    if std::mem::take(&mut st.quit_after_update) {
        let _ = slint::quit_event_loop(); // the window was closed while the files moved
        return;
    }
    match result {
        Ok(changed) => {
            let folder = st.exe.as_ref().and_then(|exe| exe.parent()).map(Path::to_path_buf);
            refresh_folder(ui, st);
            st.update_checked = st.exe.clone(); // the release's build now
            st.update_status = Some(up_to_date(short(&found.commit)));
            let replaced_self = st.own_exe.as_ref().is_some_and(|own| {
                folder.as_ref().and_then(|f| f.canonicalize().ok()) == own.parent().and_then(|p| p.canonicalize().ok())
                    && own.file_name().is_some_and(|name| changed.iter().any(|c| c.as_os_str() == name))
            });
            if let (true, Some(own)) = (replaced_self, &st.own_exe) {
                // (without this one's arguments: a link it was started with isn't opened again)
                let started = std::process::Command::new(own).env(UPDATED_ENV, &found.commit).spawn();
                if started.is_ok() {
                    let _ = slint::quit_event_loop();
                    return;
                }
            }
            show_dialog(ui, st, Dialog::Message, "Updated", &updated_text(&found.commit), "OK", "");
        }
        Err(error) if error == update::CANCELLED => {}
        Err(error) => show_dialog(ui, st, Dialog::Message, "The update didn't finish", &error, "OK", ""),
    }
    show_status(ui, st);
}

fn up_to_date(build: &str) -> String {
    format!("Up to date ({build})")
}

fn updated_text(commit: &str) -> String {
    format!("MoHAA Reloaded is up to date: the game's files are the newest build's, {}.", short(commit))
}

fn main() -> Result<(), slint::PlatformError> {
    // an install (the launcher in the game folder, the game beside it) opens join links from now on
    let installed = |exe: &PathBuf| {
        exe.parent().is_some_and(|folder| platform::has_game_data(folder) && folder.join(platform::GAME_EXE).is_file())
    };
    if let Some(exe) = platform::own_exe().filter(installed) {
        platform::register_links(&exe);
    }
    // started by a link: the game starts and no window opens, unless there is something to say
    let link = link_argument(std::env::args_os()).map(|link| open_link(&link));
    if let Some(Ok(())) = link {
        return Ok(());
    }
    let ui = LauncherWindow::new()?;
    ui.set_modes(strings(MODE_TITLES.iter().map(|s| s.to_string())));
    let state: Shared = Rc::new(RefCell::new(State::new()));
    {
        let mut st = state.borrow_mut();
        show_all(&ui, &mut st);
        // no game data beside the launcher or in the current folder: ask where it is
        if st.folder.is_none() {
            ask_for_folder(&ui, &mut st, "Where is MOHAA?", FIND_GAME_TEXT);
        } else if let Some(Err((title, text))) = &link {
            show_dialog(&ui, &mut st, Dialog::Message, title, text, "OK", "");
        } else if let Some(commit) = std::env::var_os(UPDATED_ENV) {
            // started by the update that replaced the launcher before it
            show_dialog(&ui, &mut st, Dialog::Message, "Updated", &updated_text(&commit.to_string_lossy()), "OK", "");
        }
        check_for_update(&ui, &mut st);
    }

    // Wires a callback to a closure that gets the window and the state, borrowed (`st`) or not (`shared`: for
    // what opens a native dialog or starts the game, which borrow it themselves)
    macro_rules! on {
        ($setter:ident, |$ui:ident, $st:ident $(, $arg:ident)*| $body:block) => {{
            let weak = ui.as_weak();
            let state = state.clone();
            ui.$setter(move |$($arg),*| {
                let Some($ui) = weak.upgrade() else { return };
                #[allow(unused_mut)]
                let mut $st = state.borrow_mut();
                $body
            });
        }};
        ($setter:ident, shared |$ui:ident, $state:ident $(, $arg:ident)*| $body:block) => {{
            let weak = ui.as_weak();
            let $state = state.clone();
            ui.$setter(move |$($arg),*| {
                let Some($ui) = weak.upgrade() else { return };
                $body
            });
        }};
    }

    on!(on_select_game, |ui, st, game| { select_game(&ui, &mut st, game as usize) });
    on!(on_name_edited, |_ui, st, text| { st.edits.set("name", &text) });
    on!(on_close_on_start_toggled, |ui, st| {
        st.settings.close_on_start = !st.settings.close_on_start;
        st.save();
        show_status(&ui, &st);
    });
    on!(on_discord_presence_toggled, |ui, st| {
        let on = int(st.edits.get("cl_discordPresence")) != 0;
        st.edits.set("cl_discordPresence", if on { "0" } else { "1" });
        ui.set_discord_presence(!on);
    });
    on!(on_address_edited, |ui, st, text| {
        st.slot_mut().address = text.to_string();
        show_servers(&ui, &st);
        show_status(&ui, &st);
    });
    on!(on_password_edited, |_ui, st, text| { st.slot_mut().password = text.to_string() });
    on!(on_rcon_edited, |_ui, st, text| { st.slot_mut().rcon = text.to_string() });
    on!(on_server_clicked, |ui, st, index| {
        if let Some(server) = listed_servers(&st.settings, st.game).get(index as usize).map(|l| l.server.clone()) {
            let slot = st.slot_mut();
            slot.address = server.address;
            slot.password = server.password;
            slot.rcon = server.rcon;
            show_fields(&ui, &st);
            show_servers(&ui, &st);
            show_status(&ui, &st);
        }
    });
    on!(on_server_connect, shared |ui, state, index| {
        {
            let mut st = state.borrow_mut();
            let listed = listed_servers(&st.settings, st.game);
            let Some(server) = listed.get(index as usize).map(|l| l.server.clone()) else { return };
            let slot = st.slot_mut();
            slot.address = server.address;
            slot.password = server.password;
            slot.rcon = server.rcon;
            show_fields(&ui, &st);
        }
        start(&ui, &state, true);
    });
    // the server in the fields kept in the list (or its passwords updated): only Bookmark keeps one, and a new one only
    // while the list has room (LIST_ROWS)
    on!(on_bookmark, |ui, st| {
        let slot = st.slot().clone();
        let address = slot.address.trim();
        let game = st.game;
        if address.is_empty() || !st.settings.remember_server(game, address, &slot.password, &slot.rcon) {
            return;
        }
        st.save();
        show_servers(&ui, &st);
        show_status(&ui, &st);
    });
    // a built-in server has neither
    on!(on_server_rename, |ui, st, index| {
        let listed = listed_servers(&st.settings, st.game);
        if let Some(Listed { server, saved: Some(i), builtin: false }) = listed.get(index as usize).cloned() {
            let text = format!("A name for {}.", server.address);
            show_input(&ui, &mut st, Dialog::Rename(i), "Rename server", &text, &server.label, "Rename");
        }
    });
    on!(on_server_remove, |ui, st, index| {
        let listed = listed_servers(&st.settings, st.game);
        if let Some(Listed { server, saved: Some(i), builtin: false }) = listed.get(index as usize).cloned() {
            let text = format!("{} and its passwords leave the list.", server.label);
            show_dialog(&ui, &mut st, Dialog::Remove(i), "Remove server?", &text, "Remove", "Cancel");
        }
    });

    on!(on_resolution_selected, |ui, st, index| {
        if let Some(entry) = st.resolution_entries.get(index as usize).copied() {
            st.edits.set("r_mode", &entry.mode.to_string());
            if entry.mode == -1 {
                st.edits.set("r_customwidth", &entry.width.to_string());
                st.edits.set("r_customheight", &entry.height.to_string());
            }
            show_display(&ui, &mut st);
        }
    });
    on!(on_mode_selected, |ui, st, index| {
        mode_to_cvars(index as usize, &mut st.edits);
        show_display(&ui, &mut st);
    });
    ui.on_open_url(|url| platform::open_url(&url));
    on!(on_choose_folder, shared |ui, state| { choose_folder(&ui, &state) });
    on!(on_single_player, shared |ui, state| { start(&ui, &state, false) });
    on!(on_connect, shared |ui, state| { start(&ui, &state, true) });
    on!(on_dialog_cancelled, |ui, st| {
        let dialog = st.dialog;
        if dialog == Dialog::Updating {
            cancel_update(&ui, &st);
            return;
        }
        close_dialog(&ui, &mut st);
        if dialog == Dialog::Update {
            st.update = None; // asked again at the next start
        }
    });
    on!(on_dialog_accepted, shared |ui, state| {
        let dialog = state.borrow().dialog;
        match dialog {
            Dialog::ChooseFolder => {
                close_dialog(&ui, &mut state.borrow_mut());
                choose_folder(&ui, &state);
            }
            Dialog::Update => {
                let mut st = state.borrow_mut();
                close_dialog(&ui, &mut st);
                start_update(&ui, &mut st);
            }
            Dialog::Updating => {} // its only button is Cancel
            _ => dialog_accepted(&ui, &mut state.borrow_mut()),
        }
    });
    on!(on_update_event, |ui, st| {
        while let Ok(event) = st.events.try_recv() {
            match event {
                UpdateEvent::Checked(exe, result) => {
                    if st.exe.as_ref() == Some(&exe) && st.updating.is_none() {
                        st.update_status = Some(match result {
                            Ok(update::Check::Update(found)) => {
                                st.update = Some(found);
                                "Update available".into()
                            }
                            Ok(update::Check::UpToDate(build)) => up_to_date(&build),
                            Err(_) => {
                                st.update_retry = Some(Instant::now() + Duration::from_secs(300));
                                "Couldn't check for updates".into()
                            }
                        });
                        offer_update(&ui, &mut st);
                        show_status(&ui, &st);
                    }
                }
                UpdateEvent::Progress(stage, done) => show_update_progress(&ui, &st, stage, done),
                UpdateEvent::Done(result) => finish_update(&ui, &mut st, result),
            }
        }
    });
    // closing the window stops an update, unless its files are moving: then it closes once they're in place
    {
        let state = state.clone();
        ui.window().on_close_requested(move || {
            let Ok(mut st) = state.try_borrow_mut() else { return slint::CloseRequestResponse::HideWindow };
            if st.updating.as_ref().is_some_and(|(_, flags)| !flags.stop()) {
                st.quit_after_update = true;
                return slint::CloseRequestResponse::KeepWindowShown;
            }
            slint::CloseRequestResponse::HideWindow
        });
    }
    on!(on_game_exited, |ui, st| {
        st.running = false;
        // the game saved its config: show what it holds now
        st.reload_config();
        show_status(&ui, &st);
        show_cvars(&ui, &mut st);
    });

    // the game folder or its contents changed, or its config (the game saved it, or another program): show it
    let timer = slint::Timer::default();
    {
        let weak = ui.as_weak();
        let state = state.clone();
        timer.start(slint::TimerMode::Repeated, Duration::from_millis(1500), move || {
            let Some(ui) = weak.upgrade() else { return };
            let Ok(mut st) = state.try_borrow_mut() else { return };
            // an update's files may be moving
            if st.running || st.updating.is_some() {
                return;
            }
            if !refresh_folder(&ui, &mut st) && st.config_changed() {
                st.reload_config();
                show_cvars(&ui, &mut st);
            }
            // a game found now, and an update the game or a question held back
            check_for_update(&ui, &mut st);
            offer_update(&ui, &mut st);
            show_status(&ui, &st);
        });
    }

    ui.show()?;
    dark_title_bar(&ui);
    let result = slint::run_event_loop();
    let _ = ui.hide();
    state.borrow_mut().save();
    result
}

/// The window's title bar and frame dark too, whatever the system's theme (Windows' title bar, the X11 window
/// manager's and Wayland's decorations), also after the system's theme changes
fn dark_title_bar(ui: &LauncherWindow) {
    use slint::winit_030::{winit, WinitWindowAccessor};
    let dark = || Some(winit::window::Theme::Dark);
    ui.window().with_winit_window(|window| window.set_theme(dark()));
    ui.window().on_winit_window_event(move |window, event| {
        if let winit::event::WindowEvent::ThemeChanged(theme) = event {
            if *theme != winit::window::Theme::Dark {
                window.with_winit_window(|w| w.set_theme(dark()));
            }
        }
        slint::winit_030::EventResult::Propagate
    });
}
