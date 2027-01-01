// The launcher's state: the game folder, the player's servers, the game's config and starting the game. It behaves
// as the Windows and Linux launcher (launcher/desktop/src/main.rs) does; LauncherCore is the logic they share.
import AppKit
import LauncherCore
import SwiftUI

/// An entry of the resolution menu: a size (r_mode -1 with r_customwidth and r_customheight)
struct ResolutionEntry: Hashable, Identifiable {
    var mode: Int
    var width = 0
    var height = 0
    var id: Self { self }

    var label: String {
        "\(width) × \(height) (\(aspectRatio(width, height)))"
    }
}

@MainActor
final class LauncherModel: ObservableObject {
    nonisolated static let cvarDefaults: [(String, String)] = [
        ("name", ""),
        ("cl_discordPresence", "0"),
        ("r_mode", "-2"),
        ("r_customwidth", "1600"),
        ("r_customheight", "1024"),
        ("r_fullscreen", "1"),
        ("r_noborder", "0"),
        ("r_borderlessWindow", "0"),
        ("r_fullscreenStretch", "0"),
    ]

    /// The launcher's settings, in the game folder
    nonisolated static let settingsFile = "mohlauncher.json"
    /// Where the Metal port kept its configs when the game folder couldn't be written: only read, to carry them over
    nonisolated static let supportFolder = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
        .appendingPathComponent("openmohaa", isDirectory: true)
    /// The folder the launcher is in: the game folder, if the game's data is beside it
    nonisolated static let ownFolder = Bundle.main.bundleURL.deletingLastPathComponent()
    nonisolated static let githubURL = URL(string: "https://github.com/fortemoh/MoH-Reloaded")!
    nonisolated static let discordURL = URL(string: "https://dsc.gg/fortemoh")!

    @Published private(set) var settings = LauncherSettings()
    @Published private(set) var game = Game.alliedAssault
    @Published var address = ""
    @Published var password = ""
    @Published var rcon = ""
    @Published var edits = CvarEdits(defaults: LauncherModel.cvarDefaults)
    /// The game folder (see findGame) and the game, as last found
    @Published private(set) var folder: URL?
    @Published private(set) var gameAppURL: URL?
    @Published private(set) var gameApp: NSRunningApplication?
    @Published private(set) var starting = false
    /// The last save failed: the game folder can't be written
    @Published private(set) var unwritable = false
    @Published var askForFolder = false
    @Published var alertMessage: String?
    @Published var renaming: Int?
    @Published var renameText = ""
    @Published var removing: Int?
    /// The update's dialog and its state (Updating.swift)
    @Published var updateDialog = UpdateDialog.none
    @Published var updateText = ""
    @Published var updateProgress = 0.0
    @Published var updateCanCancel = true
    /// An update runs, or an earlier one is still being put right: the game can't start
    @Published var updateBusy = true {
        didSet { if !updateBusy { openPendingLink() } }
    }
    var updaterOff = false
    var updating = false
    var recovering = false
    var recoveryPending = false
    /// What's in the folder isn't what an interrupted update left, or it can't be put right (yet)
    @Published var updateStuck = false
    var stuckShown = false
    var nextRecovery: Date?
    /// What the release said last, for the status line: nothing before its first answer
    @Published var updateCheck: UpdateCheck?
    /// When it's asked (checkForUpdate)
    var nextUpdateCheck = Date()
    var updateDeclined = false
    var quitAfterUpdate = false
    var updateOffer: UpdateOffer?
    var updateFlags: UpdateFlags?
    var updateLock: UpdateLock?
    /// For the app delegate: one model per process
    static weak var current: LauncherModel?
    /// A join link that has to wait: macOS may hand one over before there's a model, and the launcher looks at its
    /// folder first, as at every start (openLink)
    static var pendingLink: String?
    /// Opened for a link, and quitting now that its game runs: nothing is saved on the way out
    private var linkQuit = false

    /// The game folder chosen with the folder dialog, for this session: it's kept nowhere outside the game folder
    private var chosen: URL?
    /// The config last read, and when it was written: read again when it changes
    private var configSeen: (URL?, Date?) = (nil, nil)
    private var ticker: Timer?
    /// The resolution menu's sizes (resolutionList)
    let listedSizes: [Resolution]
    /// The main display's size, (0, 0) if unknown: what r_mode -2 shows
    let desktop: Resolution
    /// The same in its own pixels (twice the points on a Retina display): what exclusive fullscreen counts in
    let desktopPixels: Resolution
    /// The sizes for exclusive fullscreen, in pixels
    let listedPixelSizes: [Resolution]

    init() {
        let mode = CGDisplayCopyDisplayMode(CGMainDisplayID())
        desktop = mode.map { Resolution($0.width, $0.height) } ?? Resolution(0, 0)
        desktopPixels = mode.map { Resolution($0.pixelWidth, $0.pixelHeight) } ?? Resolution(0, 0)
        listedSizes = resolutionList(desktop: desktop)
        listedPixelSizes = resolutionList(desktop: desktopPixels)
        if !findGame() { loadSettings() }
        // a temporary copy (Open Anyway) restarts from the real folder first: the question would be for nothing
        if case .no = translocation(of: Bundle.main.bundleURL) { askForFolder = folder == nil }
        LauncherModel.current = self
        startUpdater()
        // the game folder or its contents changed, or its config (the game saved it): show it
        ticker = Timer.scheduledTimer(withTimeInterval: 1.5, repeats: true) { [weak self] _ in
            Task { @MainActor in self?.tick() }
        }
    }

    // MARK: The game folder

    /// Looks for the game folder again: the first with the game's data (main/Pak0.pk3) of the one chosen in this
    /// session and the launcher's own; everything the launcher and the game write goes there. The game is beside
    /// the launcher (the download's folder), else in the game folder. True if the folder changed.
    @discardableResult
    func findGame() -> Bool {
        let found = [chosen, LauncherModel.ownFolder].compactMap { $0 }.first(where: hasGameData)
        gameAppURL = [LauncherModel.ownFolder, found].compactMap { $0 }
            .map { $0.appendingPathComponent(UpdateNames.game, isDirectory: true) }
            .first { FileManager.default.fileExists(atPath: $0.path) }
        let changed = found?.standardizedFileURL != folder?.standardizedFileURL
        folder = found
        if changed { loadSettings() }
        return changed
    }

    /// The game folder's mohlauncher.json (none yet: the defaults), and its config
    func loadSettings() {
        unwritable = false
        renaming = nil
        removing = nil
        settings = folder.map { LauncherSettings.load(from: $0.appendingPathComponent(LauncherModel.settingsFile)) }
            ?? LauncherSettings()
        game = available(settings.game) ? settings.game : .alliedAssault
        loadFields()
        reloadConfig()
    }

    /// An expansion without its data can't start
    func available(_ g: Game) -> Bool {
        g == .alliedAssault || folder.map { dataFolder($0, g.dataDir) != nil } ?? true
    }

    var running: Bool { gameApp.map { !$0.isTerminated } ?? false }
    var canStart: Bool { folder != nil && gameAppURL != nil && !running && !starting && (!updateBusy || updaterOff) }
    var canConnect: Bool { canStart && !trimmed(address).isEmpty }
    /// Something stands in the way: no game, or a game folder that can't be written
    var problem: Bool { folder == nil || gameAppURL == nil || unwritable || settings.loadState == .recovery || updateStuck }

    /// The problem first: the line may be cut off at the end
    var status: String {
        guard let folder else { return "No game found: choose your MOHAA folder." }
        let path = (folder.path as NSString).abbreviatingWithTildeInPath
        if gameAppURL == nil { return "No \(UpdateNames.game) beside the launcher or in \(path)" }
        if settings.loadState == .recovery { return "Changes won’t be saved. Check mohlauncher.json and reselect the folder." }
        if unwritable { return "Can't write to the game folder: \(path)" }
        if updateStuck { return "An update didn't finish: download the game again from the release page." }
        if running { return "\(game.title) is running." }
        switch updateCheck {
        case .update: return "Update available · \(path)"
        case .upToDate(let build): return "Up to date (\(build)) · \(path)"
        case .noAnswer: return "Couldn't check for updates · \(path)"
        case nil: return path
        }
    }

    func chooseGameFolder() {
        let panel = NSOpenPanel()
        panel.canChooseDirectories = true
        panel.canChooseFiles = false
        panel.allowsMultipleSelection = false
        panel.directoryURL = folder ?? LauncherModel.ownFolder
        panel.message = "Choose your MOHAA folder: the one with main/ (Pak0.pk3 to Pak6.pk3)."
        panel.prompt = "Choose"
        guard panel.runModal() == .OK, let url = panel.url else { return }
        guard hasGameData(url) else {
            alertMessage = "\(url.path) has no main/ with Pak0.pk3."
            return
        }
        chosen = url.standardizedFileURL == LauncherModel.ownFolder.standardizedFileURL ? nil : url
        if !findGame() { loadSettings() }
    }

    func icon(for game: Game) -> NSImage {
        NSImage(named: ["game-aa", "game-sh", "game-bt"][game.rawValue]) ?? NSImage()
    }

    /// The GitHub and Discord logos, drawn in the text's color
    func logo(_ name: String) -> NSImage {
        let image = Bundle.main.url(forResource: name, withExtension: "svg").flatMap { NSImage(contentsOf: $0) } ?? NSImage()
        image.isTemplate = true
        return image
    }

    // MARK: Games and servers

    var listed: [Listed] { listedServers(settings, game) }

    var bookmarked: Bool {
        !trimmed(address).isEmpty && listed.contains { sameAddress($0.server.address, address) }
    }

    /// Bookmark can keep the server in the fields: it's in the list, or the list has room (listRows)
    var canBookmark: Bool {
        !trimmed(address).isEmpty && settings.canBookmark(game, address: trimmed(address))
    }

    func isSelected(_ item: Listed) -> Bool {
        !trimmed(address).isEmpty && sameAddress(item.server.address, address)
    }

    func select(_ newGame: Game) {
        guard newGame != game, available(newGame) else { return }
        renaming = nil
        removing = nil
        storeFields()
        game = newGame
        loadFields()
        reloadConfig()
        save()
    }

    private func storeFields() {
        settings.slots[game.rawValue].address = trimmed(address)
        settings.slots[game.rawValue].password = password
        settings.slots[game.rawValue].rcon = rcon
        settings.game = game
    }

    private func loadFields() {
        let slot = settings.slots[game.rawValue]
        address = slot.address
        password = slot.password
        rcon = slot.rcon
    }

    func fill(_ item: Listed) {
        address = item.server.address
        password = item.server.password
        rcon = item.server.rcon
    }

    func connect(_ item: Listed) {
        fill(item)
        start(connect: true)
    }

    var closeOnStart: Bool {
        get { settings.closeOnStart }
        set {
            settings.closeOnStart = newValue
            save()
        }
    }

    /// The server in the fields kept in the list (or its passwords updated): only Bookmark keeps one, and a new one
    /// only while the list has room
    func bookmark() {
        let a = trimmed(address)
        guard !a.isEmpty, settings.remember(game, address: a, password: password, rcon: rcon) else { return }
        save()
    }

    // a built-in server has neither
    func beginRename(_ item: Listed) {
        guard !item.builtin, let k = item.saved else { return }
        renameText = item.server.label
        renaming = k
    }

    func commitRename() {
        defer { renaming = nil }
        guard let k = renaming, settings.slots[game.rawValue].servers.indices.contains(k) else { return }
        let label = trimmed(renameText)
        let server = settings.slots[game.rawValue].servers[k]
        settings.slots[game.rawValue].servers[k].label = label.isEmpty ? server.address : label
        save()
    }

    func beginRemove(_ item: Listed) {
        guard !item.builtin, let k = item.saved else { return }
        removing = k
    }

    var removingLabel: String {
        guard let k = removing, settings.slots[game.rawValue].servers.indices.contains(k) else { return "" }
        return settings.slots[game.rawValue].servers[k].label
    }

    func commitRemove() {
        defer { removing = nil }
        guard let k = removing, settings.slots[game.rawValue].servers.indices.contains(k) else { return }
        settings.slots[game.rawValue].servers.remove(at: k)
        save()
    }

    // MARK: The game's settings

    /// The game's config: the game folder's (the game is started with its home there), else the one the Metal port
    /// kept in Application Support when the game folder couldn't be written, which the next start copies over
    private var configPath: URL? {
        findConfig(homes: (folder.map { [$0] } ?? []) + [LauncherModel.supportFolder], game: game)
    }

    private func modified(_ url: URL?) -> Date? {
        url.flatMap { try? FileManager.default.attributesOfItem(atPath: $0.path)[.modificationDate] as? Date }
    }

    func reloadConfig() {
        let path = configPath
        edits.load(path.flatMap(readConfig) ?? [:])
        raiseSmallResolution(&edits)
        configSeen = (path, modified(path))
    }

    private var configChanged: Bool {
        let path = configPath
        return path != configSeen.0 || modified(path) != configSeen.1
    }

    /// The configs kept outside the game folder before, copied into it once (for the data folders it has), so that
    /// the settings carry over; nothing is written outside the game folder
    private func importConfigs(into folder: URL) {
        let fm = FileManager.default
        for g in Game.allCases {
            guard let dir = dataFolder(folder, g.dataDir) else { continue }
            let target = dir.appendingPathComponent("configs/omconfig.cfg")
            let old = LauncherModel.supportFolder.appendingPathComponent("\(g.dataDir)/configs/omconfig.cfg")
            guard !fm.fileExists(atPath: target.path), fm.fileExists(atPath: old.path) else { continue }
            try? fm.createDirectory(at: target.deletingLastPathComponent(), withIntermediateDirectories: true)
            try? fm.copyItem(at: old, to: target)
        }
    }

    var name: Binding<String> {
        Binding(get: { self.edits.get("name") }, set: { self.edits.set("name", $0) })
    }

    /// cl_discordPresence: what the player plays, on their Discord profile while Discord runs
    var discordPresence: Bool {
        get { (Int(edits.get("cl_discordPresence")) ?? 0) != 0 }
        set { edits.set("cl_discordPresence", newValue ? "1" : "0") }
    }

    var displayMode: Binding<DisplayMode> {
        Binding(get: {
            DisplayMode(fullscreen: self.edits.get("r_fullscreen"), noborder: self.edits.get("r_noborder"),
                        borderlessWindow: self.edits.get("r_borderlessWindow"))
        }, set: { $0.apply(to: &self.edits) })
    }

    var scaling: Binding<FullscreenScaling> {
        Binding(get: {
            FullscreenScaling(cvar: self.edits.get("r_fullscreenStretch"))
        }, set: { $0.apply(to: &self.edits) })
    }

    /// Only exclusive fullscreen scales the game to the screen, and the screen's own size has nothing to scale
    var scalingApplies: Bool {
        let size = currentResolution
        return displayMode.wrappedValue == .exclusive
            && scalingMatters(Resolution(size.width, size.height), desktop: desktopPixels)
    }

    /// Exclusive fullscreen counts sizes in the screen's pixels (the game renders that and the display scales it), a
    /// window in points, as macOS does (twice the pixels on Retina)
    private var inPixels: Bool { displayMode.wrappedValue == .exclusive }

    var resolutionEntries: [ResolutionEntry] {
        var entries = (inPixels ? listedPixelSizes : listedSizes).map {
            ResolutionEntry(mode: -1, width: $0.width, height: $0.height)
        }
        let current = currentResolution
        if !entries.contains(current) {
            // the config's own size, where it belongs in the list
            let k = entries.firstIndex(where: {
                $0.width < current.width || ($0.width == current.width && $0.height < current.height)
            }) ?? entries.endIndex
            entries.insert(current, at: k)
        }
        return entries
    }

    /// The config's: a numbered mode (r_mode 0 to 11) is its size, and the desktop's resolution (r_mode -2, the game's
    /// default, or a number the game doesn't have) the desktop's size; nothing is passed to the game unless the player
    /// picks another entry, so r_mode -2 keeps following the desktop
    private var currentResolution: ResolutionEntry {
        let mode = Int(edits.get("r_mode")) ?? -2
        if mode == -1 {
            return ResolutionEntry(mode: -1, width: Int(edits.get("r_customwidth")) ?? 0,
                                   height: Int(edits.get("r_customheight")) ?? 0)
        }
        if rModeSizes.indices.contains(mode) {
            return ResolutionEntry(mode: -1, width: rModeSizes[mode].width, height: rModeSizes[mode].height)
        }
        let screen = inPixels ? desktopPixels : desktop
        let size = screen.width > 0 && screen.height > 0 ? screen : (inPixels ? listedPixelSizes : listedSizes).first ?? minResolution
        return ResolutionEntry(mode: -1, width: size.width, height: size.height)
    }

    var resolution: Binding<ResolutionEntry> {
        Binding(get: { self.currentResolution }, set: { entry in
            self.edits.set("r_mode", String(entry.mode))
            if entry.mode == -1 {
                self.edits.set("r_customwidth", String(entry.width))
                self.edits.set("r_customheight", String(entry.height))
            }
        })
    }

    // MARK: Starting the game

    func start(connect: Bool) {
        guard !running, !starting, !updateBusy || updaterOff,
              let (folder, appURL) = gameToStart(ifRunning: "The game is already running. Quit it to start it from here with these settings.")
        else { return }
        storeFields()
        let slot = settings.slots[game.rawValue]
        if connect && slot.address.isEmpty { return }

        // the settings kept outside the game folder before, carried over once; then what the config holds now, so
        // that only the changes made here are passed
        importConfigs(into: folder)
        reloadConfig()
        var launch = Launch()
        launch.game = game
        let changes = edits.changes
        for change in changes {
            if change.0 == "name" {
                let name = trimmed(change.1)
                if !name.isEmpty { launch.cvars.append(("name", name)) }
            } else {
                launch.cvars.append(change)
            }
        }
        if connect {
            launch.address = slot.address
            launch.password = slot.password
            launch.rcon = slot.rcon
        }
        save()
        run(launch, at: appURL, in: folder) {
            self.edits.applied()
            // the settings are saved above; the game keeps running on its own
            if self.settings.closeOnStart { NSApp.terminate(nil) }
        }
    }

    /// What every start needs: no other launcher moving the files, the game folder, the game, and no game running
    /// yet (`ifRunning` is what to say about one). Nil without one of them: the window says which.
    private func gameToStart(ifRunning message: String) -> (folder: URL, app: URL)? {
        // a second launcher, while the first one is moving the files
        if let own = updateFolder(launcherBundle: Bundle.main.bundleURL), case .busy = UpdateLock.take(folder: own) {
            alertMessage = UpdateError.busy.message
            return nil
        }
        findGame()
        guard let folder else {
            askForFolder = true
            return nil
        }
        guard let appURL = gameAppURL else {
            alertMessage = "\(UpdateNames.game) isn't beside the launcher or in \(folder.path): keep MoHAA Launcher with the files of the download it came in."
            return nil
        }
        // one game at a time: one started some other way can't take these settings
        let bundleID = Bundle(url: appURL)?.bundleIdentifier ?? "io.github.pstngh.openmohaa-metal"
        if let other = NSRunningApplication.runningApplications(withBundleIdentifier: bundleID).first {
            other.activate()
            alertMessage = message
            return nil
        }
        return (folder, appURL)
    }

    /// Starts `launch`'s game from the game folder; `started` runs once it's running
    private func run(_ launch: Launch, at appURL: URL, in folder: URL, then started: @escaping @MainActor () -> Void) {
        var launch = launch
        // everything the game writes (configs, saves, screenshots, demos, logs) goes into the game folder
        launch.homepath = folder.path
        // the game finds its data beside itself; elsewhere it's told where
        if appURL.deletingLastPathComponent().standardizedFileURL != folder.standardizedFileURL {
            launch.basepath = folder.path
        }
        let configuration = NSWorkspace.OpenConfiguration()
        configuration.arguments = buildArgs(launch)
        configuration.activates = true
        starting = true
        // through Launch Services: the game is its own app, as when it's opened in the Finder
        NSWorkspace.shared.openApplication(at: appURL, configuration: configuration) { app, error in
            let message = error?.localizedDescription
            Task { @MainActor in
                self.starting = false
                if let message {
                    self.alertMessage = "The game didn't start: \(message)"
                } else {
                    self.gameApp = app
                    started()
                }
            }
        }
    }

    // MARK: Join links

    /// The launcher's own start isn't over: it hasn't looked at its folder yet (startUpdater)
    private var startingUp: Bool { updateBusy && !updaterOff && !updating && !recoveryPending }

    /// A join link was opened (`mohreloaded://<server>[/<game>[/<password>]]`): its game starts on its server, as
    /// Connect starts the selected one. What the link gives goes to the game and nowhere else: not through the fields
    /// or the settings, which a later save would keep, and nothing is saved. `waited`: the launcher was opened for the
    /// link, and quits once the game runs; one that was open already stays as it is.
    func openLink(_ text: String, waited: Bool = false) {
        guard !startingUp else {
            LauncherModel.pendingLink = text
            return
        }
        guard let link = parseLink(text) else {
            alertMessage = "This link can't be used." // the join page says why
            return
        }
        // a start or an update under way: the window shows it
        guard !starting, !updateBusy || updaterOff else { return }
        let runs = "MoH Reloaded is already running. Quit it, then open the link again."
        guard !running else {
            gameApp?.activate()
            alertMessage = runs
            return
        }
        guard let (folder, appURL) = gameToStart(ifRunning: runs) else { return }
        guard available(link.game) else {
            alertMessage = "\(link.game.title) isn't in \(folder.path): it has no \(link.game.dataDir)/ folder."
            return
        }

        importConfigs(into: folder)
        // what Connect passes unasked, the minimum resolution, from the link's game's own config: the window's
        // settings, and what's changed there but not started with yet, stay as they are
        var config = CvarEdits(defaults: LauncherModel.cvarDefaults)
        let path = findConfig(homes: [folder, LauncherModel.supportFolder], game: link.game)
        config.load(path.flatMap(readConfig) ?? [:])
        raiseSmallResolution(&config)
        var launch = Launch()
        launch.game = link.game
        launch.cvars = config.changes
        launch.address = link.server
        // the passwords used on that server before, if it's in the game's list; the link's own is for this join only
        let saved = settings.slots[link.game.rawValue].servers.first { sameAddress($0.address, link.server) }
        launch.password = link.password.isEmpty ? saved?.password ?? "" : link.password
        launch.rcon = saved?.rcon ?? ""
        run(launch, at: appURL, in: folder) {
            guard waited else { return }
            self.linkQuit = true
            NSApp.terminate(nil)
        }
    }

    /// The link that waited for the launcher's start, once that is over (from updateBusy and the tick)
    private func openPendingLink() {
        guard !starting, !updateBusy || updaterOff, let text = LauncherModel.pendingLink else { return }
        LauncherModel.pendingLink = nil
        openLink(text, waited: true)
    }

    /// An app quit: if it was the game, read the config it saved
    func applicationTerminated(_ app: NSRunningApplication?) {
        guard let app, let gameApp, app.processIdentifier == gameApp.processIdentifier else { return }
        self.gameApp = nil
        reloadConfig()
    }

    /// The game folder found again (its own settings if it changed), or its config read again if it changed
    func tick() {
        openPendingLink()
        updaterTick()
        if running { return }
        gameApp = nil
        if findGame() {
            if folder != nil { askForFolder = false } // the question it asked is answered
        } else if configChanged {
            reloadConfig()
        }
    }

    /// mohlauncher.json in the game folder, and nowhere else (with no game folder, nowhere)
    func save() {
        guard !linkQuit else { return }
        storeFields()
        guard let folder, settings.loadState != .recovery else { return }
        do {
            try settings.save(to: folder.appendingPathComponent(LauncherModel.settingsFile))
            unwritable = false
        } catch {
            unwritable = true
        }
    }
}
