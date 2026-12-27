// The launcher's logic, without UI, as launcher/desktop/src/core.cpp has it for Windows and Linux: the game's
// config file, the settings the launcher edits, the game's command line, the display settings and the servers.
import Foundation

public enum Game: Int, CaseIterable, Identifiable, Codable {
    case alliedAssault = 0, spearhead, breakthrough

    public var id: Int { rawValue }
    public var title: String { ["Allied Assault", "Spearhead", "Breakthrough"][rawValue] }
    /// as the launcher's tabs show it, beside the game's icon
    public var short: String { ["AA", "SH", "BT"][rawValue] }
    /// The game's data folder, which is also its folder for configs
    public var dataDir: String { ["main", "mainta", "maintt"][rawValue] }
}

public typealias Cvars = [String: String] // lowercase name -> value

/// The values a config's `seta`/`set` lines leave, as the game reads them: quotes, `;` and `//` as the game's own
/// command parser handles them. Names are lowercased (cvar names don't depend on case).
public func parseConfig(_ text: String) -> Cvars {
    var out = Cvars()
    var tokens: [String] = []
    let b = Array(text.utf8)
    let n = b.count
    var i = 0
    var starComment = false

    func takeCommand() {
        defer { tokens.removeAll() }
        guard tokens.count >= 3 else { return }
        let cmd = tokens[0].lowercased()
        guard ["set", "seta", "sets", "setu"].contains(cmd) else { return }
        out[tokens[1].lowercased()] = tokens[2...].joined(separator: " ")
    }
    func at(_ k: Int) -> UInt8 { k < n ? b[k] : 0 }
    let quote = UInt8(ascii: "\""), slash = UInt8(ascii: "/"), star = UInt8(ascii: "*")
    let newline = UInt8(ascii: "\n"), cr = UInt8(ascii: "\r"), semicolon = UInt8(ascii: ";"), space = UInt8(ascii: " ")

    while i < n {
        let c = b[i]
        if starComment {
            if c == star && at(i + 1) == slash {
                starComment = false
                i += 2
            } else {
                i += 1
            }
            continue
        }
        if c == newline || c == cr || c == semicolon {
            // the end of a command (the game's command buffer splits there outside quotes)
            takeCommand()
            i += 1
            continue
        }
        if c <= space {
            i += 1
            continue
        }
        if c == slash && at(i + 1) == slash {
            while i < n && b[i] != newline && b[i] != cr { i += 1 }
            continue
        }
        if c == slash && at(i + 1) == star {
            starComment = true
            i += 2
            continue
        }
        var token: [UInt8] = []
        if c == quote {
            // a quoted token runs to the closing quote or the end of the line
            i += 1
            while i < n && b[i] != quote && b[i] != newline && b[i] != cr {
                token.append(b[i])
                i += 1
            }
            if i < n && b[i] == quote { i += 1 }
        } else {
            while i < n && b[i] > space && b[i] != quote && b[i] != semicolon
                && !(b[i] == slash && (at(i + 1) == slash || at(i + 1) == star)) {
                token.append(b[i])
                i += 1
            }
        }
        tokens.append(String(decoding: token, as: UTF8.self))
    }
    takeCommand()
    return out
}

public func readConfig(_ url: URL) -> Cvars? {
    guard let data = try? Data(contentsOf: url) else { return nil }
    return parseConfig(String(decoding: data, as: UTF8.self))
}

/// The first config that exists: for the game's own data folder, then for Allied Assault's (an expansion's first
/// start inherits it), in each home folder in turn, `omconfig.cfg` before the original game's `unnamedsoldier.cfg`.
public func findConfig(homes: [URL], game: Game) -> URL? {
    var dirs = [game.dataDir]
    if game != .alliedAssault { dirs.append(Game.alliedAssault.dataDir) }
    for name in ["omconfig.cfg", "unnamedsoldier.cfg"] {
        for dir in dirs {
            for home in homes {
                guard let base = dataFolder(home, dir) else { continue }
                let url = base.appendingPathComponent("configs").appendingPathComponent(name)
                var isDir: ObjCBool = false
                if FileManager.default.fileExists(atPath: url.path, isDirectory: &isDir) && !isDir.boolValue {
                    return url
                }
            }
        }
    }
    return nil
}

/// The settings the launcher edits. Each holds the value the game's config had when it was last read and the one
/// shown in the launcher. Only player edits survive a reload. The minimum resolution is checked afresh each time.
public struct CvarEdits: Equatable {
    struct Entry: Equatable {
        /// lowercase, to find it (cvar names don't depend on case)
        let key: String
        /// as written, to pass it
        let name: String
        let def: String
        var value: String
        var loaded: String
        var automatic = false
        var edited: Bool { !automatic && value != loaded }
        var resolution: Bool { key == "r_mode" || key == "r_customwidth" || key == "r_customheight" }
        var displayMode: Bool { key == "r_fullscreen" || key == "r_noborder" || key == "r_borderlesswindow" }
    }
    private var entries: [Entry]

    public init(defaults: [(String, String)]) {
        entries = defaults.map { Entry(key: $0.0.lowercased(), name: $0.0, def: $0.1, value: $0.1, loaded: $0.1) }
    }

    public func get(_ name: String) -> String {
        entries.first { $0.key == name.lowercased() }?.value ?? ""
    }

    public mutating func set(_ name: String, _ value: String) {
        set(name, value, automatic: false)
    }

    fileprivate mutating func set(_ name: String, _ value: String, automatic: Bool) {
        if let k = entries.firstIndex(where: { $0.key == name.lowercased() }) {
            entries[k].value = value
            entries[k].automatic = automatic
        }
    }

    public func changed(_ name: String) -> Bool {
        guard let e = entries.first(where: { $0.key == name.lowercased() }) else { return false }
        return e.value != e.loaded
    }

    /// Keep pending player edits and take the rest from the config, falling back to the defaults.
    public mutating func load(_ config: Cvars) {
        // One custom size or display mode is a single menu choice. Some of its cvars can
        // still match the old config, even though the player changed the choice.
        let keepSize = get("r_mode") == "-1" && entries.contains { $0.resolution && $0.edited }
        let keepDisplay = entries.contains { $0.displayMode && $0.edited }
        let keepBorderless = keepDisplay && (Int(get("r_fullscreen")) ?? 0) != 0 && (Int(get("r_noborder")) ?? 0) != 0
        for k in entries.indices {
            let key = entries[k].key
            let edited = entries[k].edited
                || (keepSize && entries[k].resolution)
                || (keepDisplay && (key == "r_fullscreen" || key == "r_noborder"))
                || (keepBorderless && key == "r_borderlesswindow")
            entries[k].loaded = config[key] ?? entries[k].def
            if !edited { entries[k].value = entries[k].loaded }
            entries[k].automatic = false
        }
    }

    /// The changed values, in the order of the defaults, by their names as written
    public var changes: [(String, String)] {
        entries.filter { $0.value != $0.loaded }.map { ($0.name, $0.value) }
    }

    /// The game was started with the changes: they are the config's values now
    public mutating func applied() {
        for k in entries.indices {
            entries[k].loaded = entries[k].value
            entries[k].automatic = false
        }
    }
}

/// One value on the game's command line. The game joins its arguments into one line, quoting the ones with a space,
/// and splits that line into commands at each `+` and `;` outside quotes: a value is cleaned of quotes and control
/// characters, and quoted when it has none of its own (no space) but could be split or cut (`+`, `;`, `//`) or read
/// as an option (a `-` first: the game stops reading at `--uri`, and macOS takes one for an app default's name).
public func engineArg(_ value: String) -> String {
    var v = ""
    for scalar in value.unicodeScalars {
        if scalar == "\t" {
            v.append(" ")
        } else if scalar != "\"" && scalar.value >= 0x20 && scalar.value != 0x7f {
            v.unicodeScalars.append(scalar)
        }
    }
    // Scalar by scalar, as the game reads its line: a search by characters misses a space or a `+` with a combining
    // character after it, and quotes added here around such a space would end inside the game's own.
    let s = v.unicodeScalars
    if s.contains(" ") { return v } // the game puts it in quotes itself
    if s.isEmpty || s.first == "-" || s.contains("+") || s.contains(";")
        || zip(s, s.dropFirst()).contains(where: { $0.0 == "/" && ($0.1 == "/" || $0.1 == "*") }) {
        return "\"" + v + "\""
    }
    return v
}

public struct Launch {
    /// fs_homepath: where the game writes everything (the game folder), if not empty
    public var homepath = ""
    /// fs_basepath: the game folder when the game isn't in it, else empty
    public var basepath = ""
    public var game: Game = .alliedAssault
    public var cvars: [(String, String)] = []
    public var address = ""
    public var password = ""
    public var rcon = ""
    public init() {}
}

/// The game's arguments: +set fs_homepath, +set fs_basepath, +set com_target_game N, the cvars, the passwords,
/// +connect
public func buildArgs(_ launch: Launch) -> [String] {
    var args: [String] = []
    func set(_ name: String, _ value: String) { args += ["+set", name, engineArg(value)] }
    if !launch.homepath.isEmpty { set("fs_homepath", launch.homepath) }
    if !launch.basepath.isEmpty { set("fs_basepath", launch.basepath) }
    set("com_target_game", String(launch.game.rawValue))
    for (name, value) in launch.cvars { set(name, value) }
    if !launch.password.isEmpty { set("password", launch.password) }
    if !launch.rcon.isEmpty { set("rconPassword", launch.rcon) }
    if !launch.address.isEmpty { args += ["+connect", engineArg(launch.address)] }
    return args
}

public func trimmed(_ s: String) -> String {
    s.trimmingCharacters(in: .whitespacesAndNewlines)
}

public func sameAddress(_ a: String, _ b: String) -> Bool {
    func key(_ s: String) -> String {
        let k = trimmed(s).lowercased()
        // the game's default port; an IPv6 address in brackets has colons without one
        return k.contains(":") && !k.hasSuffix("]") ? k : k + ":12203"
    }
    return key(a) == key(b)
}

/// What a join link asks for
public struct Link: Equatable {
    /// as the link has it: a host name or an address, with a port or without
    public var server: String
    public var game: Game
    /// empty: the link has none
    public var password: String
}

/// A join link, `mohreloaded:[//]<server>[/<game>[/<password>]][/]`, by the join page's rules (its `parseLink` is
/// the reference): without a game it's Allied Assault. Nil for anything else, without a reason: the join page gives
/// it. Anyone can post a link, so nothing is repaired, and a link gives a server, a game and a join password, never
/// more. Read byte by byte: a combining character hides a `/` from a search by characters.
public func parseLink(_ text: String) -> Link? {
    let scheme = Array("mohreloaded:".utf8)
    var rest = ArraySlice(text.utf8)
    guard rest.count >= scheme.count, zip(rest, scheme).allSatisfy({ lowercase($0.0) == $0.1 }) else { return nil }
    rest = rest.dropFirst(scheme.count)
    if rest.starts(with: "//".utf8) { rest = rest.dropFirst(2) }
    // in a password they are %3F and %23
    guard !rest.contains(UInt8(ascii: "?")), !rest.contains(UInt8(ascii: "#")) else { return nil }
    var parts = rest.split(separator: UInt8(ascii: "/"), omittingEmptySubsequences: false)
    if parts.count > 1, parts[parts.count - 1].isEmpty { parts.removeLast() } // one `/` at the end
    let name = parts.count > 1 ? parts[1].map(lowercase) : Array("aa".utf8) // no game: Allied Assault
    guard parts.count <= 3, isLinkServer(parts[0]),
          let k = ["aa", "sh", "bt"].firstIndex(where: { $0.utf8.elementsEqual(name) }),
          let game = Game(rawValue: k) else { return nil }
    var password = ""
    if parts.count == 3 {
        guard let decoded = linkPassword(parts[2]) else { return nil }
        password = decoded
    }
    return Link(server: String(decoding: parts[0], as: UTF8.self), game: game, password: password)
}

// ASCII's own, as a link's server, game and `%` codes are written
private func isDigit(_ c: UInt8) -> Bool { c >= UInt8(ascii: "0") && c <= UInt8(ascii: "9") }
private func lowercase(_ c: UInt8) -> UInt8 { c >= UInt8(ascii: "A") && c <= UInt8(ascii: "Z") ? c | 0x20 : c }
private func isLetter(_ c: UInt8) -> Bool { lowercase(c) >= UInt8(ascii: "a") && lowercase(c) <= UInt8(ascii: "z") }
private func hexValue(_ c: UInt8) -> UInt8? {
    if isDigit(c) { return c - UInt8(ascii: "0") }
    let l = lowercase(c)
    return l >= UInt8(ascii: "a") && l <= UInt8(ascii: "f") ? l - UInt8(ascii: "a") + 10 : nil
}

/// A link's server: a host name or an IPv4 address, or an IPv6 address in brackets, then `:` and a port (1 to 65535)
/// or nothing. At most 255 characters, and only what those are written with.
private func isLinkServer(_ server: ArraySlice<UInt8>) -> Bool {
    let colon = UInt8(ascii: ":"), dot = UInt8(ascii: ".")
    guard server.count <= 255 else { return false }
    var host = server
    var port: ArraySlice<UInt8>?
    if server.first == UInt8(ascii: "[") {
        guard let close = server.firstIndex(of: UInt8(ascii: "]")) else { return false }
        host = server[(server.startIndex + 1)..<close]
        let after = server[(close + 1)...]
        guard host.allSatisfy({ hexValue($0) != nil || $0 == colon || $0 == dot }),
              after.isEmpty || after.first == colon else { return false }
        if !after.isEmpty { port = after.dropFirst() }
    } else {
        guard server.allSatisfy({ isDigit($0) || isLetter($0) || $0 == dot || $0 == UInt8(ascii: "-") || $0 == colon })
        else { return false }
        if let k = server.firstIndex(of: colon) {
            host = server[..<k]
            port = server[(k + 1)...]
        }
    }
    guard !host.isEmpty else { return false }
    guard let port else { return true }
    // five digits at most: a second `:` fails here too
    guard (1...5).contains(port.count), port.allSatisfy(isDigit) else { return false }
    return (1...65535).contains(port.reduce(0) { $0 * 10 + Int($1 - UInt8(ascii: "0")) })
}

/// A link's password, its `%` codes decoded once (`+` stays `+`): 1 to 64 bytes of UTF-8, without what the game's
/// command line splits at or `engineArg` would take out (`\`, `;`, `"`, control characters)
private func linkPassword(_ raw: ArraySlice<UInt8>) -> String? {
    var bytes: [UInt8] = []
    var i = raw.startIndex
    while i < raw.endIndex {
        var c = raw[i]
        if c == UInt8(ascii: "%") {
            guard i + 2 < raw.endIndex, let high = hexValue(raw[i + 1]), let low = hexValue(raw[i + 2]) else {
                return nil
            }
            c = high << 4 | low
            i += 2
        }
        bytes.append(c)
        i += 1
    }
    // decoding repairs what isn't UTF-8: the bytes differ then
    let password = String(decoding: bytes, as: UTF8.self)
    guard (1...64).contains(bytes.count), password.utf8.elementsEqual(bytes),
          !bytes.contains(where: { $0 < 0x20 || $0 == 0x7f || "\\;\"".utf8.contains($0) }) else { return nil }
    return password
}

/// The game's window modes on the Metal port, as r_fullscreen, r_noborder and r_borderlessWindow pick them
public enum DisplayMode: Int, CaseIterable, Identifiable {
    case space, exclusive, borderlessFullscreen, window, borderlessWindow

    public var id: Int { rawValue }
    public var title: String {
        ["Fullscreen Space", "Exclusive fullscreen", "Borderless fullscreen", "Window", "Borderless window"][rawValue]
    }
    /// The fullscreen Space and a borderless window over the screen take the desktop's size, whatever r_mode says
    public var usesResolution: Bool { self == .exclusive || self == .window || self == .borderlessWindow }

    public init(fullscreen: String, noborder: String, borderlessWindow: String) {
        let fs = (Int(fullscreen) ?? 0) != 0, nb = (Int(noborder) ?? 0) != 0, bw = (Int(borderlessWindow) ?? 0) != 0
        if fs {
            self = nb ? (bw ? .borderlessFullscreen : .space) : .exclusive
        } else {
            self = nb ? .borderlessWindow : .window
        }
    }

    public func apply(to edits: inout CvarEdits) {
        switch self {
        case .space:
            edits.set("r_fullscreen", "1"); edits.set("r_noborder", "1"); edits.set("r_borderlessWindow", "0")
        case .exclusive:
            edits.set("r_fullscreen", "1"); edits.set("r_noborder", "0")
        case .borderlessFullscreen:
            edits.set("r_fullscreen", "1"); edits.set("r_noborder", "1"); edits.set("r_borderlessWindow", "1")
        case .window:
            edits.set("r_fullscreen", "0"); edits.set("r_noborder", "0")
        case .borderlessWindow:
            edits.set("r_fullscreen", "0"); edits.set("r_noborder", "1")
        }
    }
}

public struct Resolution: Hashable {
    public var width: Int
    public var height: Int
    public init(_ width: Int, _ height: Int) {
        self.width = width
        self.height = height
    }
}

/// The game's numbered modes, r_mode 0 to 11 (the renderers' r_vidModes): a config can hold one
public let rModeSizes: [Resolution] = [
    (320, 240), (400, 300), (512, 384), (640, 480), (800, 600), (960, 720), (1024, 768), (1152, 864), (1280, 1024),
    (1600, 1200), (2048, 1536), (856, 480),
].map { Resolution($0.0, $0.1) }

/// The smallest size the launcher offers or passes
public let minResolution = Resolution(640, 480)

/// For a numbered or custom size below 640 x 480, show and pass the minimum for this config only.
public func raiseSmallResolution(_ edits: inout CvarEdits) {
    let mode = Int(edits.get("r_mode")) ?? -2
    var size: Resolution?
    if mode == -1 {
        size = Resolution(Int(edits.get("r_customwidth")) ?? 0, Int(edits.get("r_customheight")) ?? 0)
    } else if rModeSizes.indices.contains(mode) {
        size = rModeSizes[mode]
    }
    if let size, size.width < minResolution.width || size.height < minResolution.height {
        edits.set("r_mode", "-1", automatic: true)
        edits.set("r_customwidth", String(minResolution.width), automatic: true)
        edits.set("r_customheight", String(minResolution.height), automatic: true)
    }
}

/// A size's aspect ratio, by the common name it's within 3% of (1366 x 768 is 16:9), else as a reduced fraction
public func aspectRatio(_ width: Int, _ height: Int) -> String {
    guard width > 0, height > 0 else { return "" }
    let named = [(4, 3), (5, 4), (3, 2), (16, 10), (16, 9), (21, 9), (32, 9)]
    let ratio = Double(width) / Double(height)
    if let match = named.first(where: { abs(ratio / (Double($0.0) / Double($0.1)) - 1) < 0.03 }) {
        return "\(match.0):\(match.1)"
    }
    var (a, b) = (width, height)
    while b != 0 { (a, b) = (b, a % b) }
    return "\(width / a):\(height / a)"
}

/// The common sizes, largest first: the ultrawides, 4K, QHD and 16:10, 1080p, then the 4:3 and 5:4 ones played
/// stretched
public let commonResolutions: [Resolution] = [
    (5120, 1440), (3840, 2160), (3440, 1440), (2560, 1600), (2560, 1440), (2560, 1080), (1920, 1200), (1920, 1080),
    (1680, 1050), (1600, 1200), (1600, 900), (1440, 1080), (1440, 900), (1366, 768), (1280, 1024), (1280, 960),
    (1280, 720), (1152, 864), (1024, 768), (960, 720), (800, 600), (640, 480),
].map { Resolution($0.0, $0.1) }

/// The sizes to offer: the screen's own and the common ones that fit it, largest first, without duplicates. Exclusive
/// fullscreen scales any size to the screen, so the display's own modes don't matter, and nothing larger than the
/// screen is offered (the game refuses it in fullscreen). A config's own size, if it isn't one of them, is added to
/// the menu by the app.
public func resolutionList(desktop: Resolution) -> [Resolution] {
    var list: [Resolution] = []
    func add(_ r: Resolution) {
        if r.width >= minResolution.width && r.height >= minResolution.height && !list.contains(r) { list.append(r) }
    }
    add(desktop)
    for r in commonResolutions where desktop.width <= 0 || desktop.height <= 0 || (r.width <= desktop.width && r.height <= desktop.height) {
        add(r)
    }
    return list.sorted { $0.width != $1.width ? $0.width > $1.width : $0.height > $1.height }
}

/// r_fullscreenStretch: how exclusive fullscreen shows a size other than the screen's. Fit keeps its shape, as large as
/// it fits, between black bars if the shape differs; Stretch fills the screen; 1:1 doesn't scale it, centered between
/// black bars.
public enum FullscreenScaling: Int, CaseIterable, Identifiable {
    case fit, stretch, oneToOne

    public var id: Int { rawValue }
    public var title: String { ["Fit", "Stretch", "1:1"][rawValue] }

    /// As the game reads it: 2 is 1:1, and any other number but 0 is stretched
    public init(cvar: String) {
        switch Int(cvar) ?? 0 {
        case 0: self = .fit
        case 2: self = .oneToOne
        default: self = .stretch
        }
    }

    public func apply(to edits: inout CvarEdits) {
        edits.set("r_fullscreenStretch", String(rawValue))
    }
}

/// The screen's own size has nothing to scale (an unknown screen: it may matter)
public func scalingMatters(_ size: Resolution, desktop: Resolution) -> Bool {
    desktop.width <= 0 || desktop.height <= 0 || size != desktop
}

/// A data folder (main, mainta, maintt), in any case: retail folders sometimes come as MAIN or MainTA
public func dataFolder(_ folder: URL, _ name: String) -> URL? {
    let fm = FileManager.default
    var isDir: ObjCBool = false
    let exact = folder.appendingPathComponent(name)
    if fm.fileExists(atPath: exact.path, isDirectory: &isDir) && isDir.boolValue { return exact }
    let names = (try? fm.contentsOfDirectory(atPath: folder.path)) ?? []
    guard let match = names.first(where: { $0.caseInsensitiveCompare(name) == .orderedSame }) else { return nil }
    let url = folder.appendingPathComponent(match)
    return fm.fileExists(atPath: url.path, isDirectory: &isDir) && isDir.boolValue ? url : nil
}

/// The retail game's data: main/Pak0.pk3, in any case
public func hasGameData(_ folder: URL) -> Bool {
    guard let main = dataFolder(folder, "main") else { return false }
    let names = (try? FileManager.default.contentsOfDirectory(atPath: main.path)) ?? []
    return names.contains { $0.caseInsensitiveCompare("Pak0.pk3") == .orderedSame }
}

/// A server in the list: what it's called there (its address until it's renamed), its address and the passwords
/// used on it. The player's own name isn't part of it: that's the game's.
public struct Server: Codable, Identifiable, Hashable {
    public var id = UUID()
    public var label: String
    public var address: String
    public var password = ""
    public var rcon = ""

    enum CodingKeys: String, CodingKey { case label, address, password, rcon }

    public init(label: String, address: String, password: String = "", rcon: String = "") {
        self.label = label
        self.address = address
        self.password = password
        self.rcon = rcon
    }

    public init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        address = try c.decodeIfPresent(String.self, forKey: .address) ?? ""
        label = try c.decodeIfPresent(String.self, forKey: .label) ?? ""
        if trimmed(label).isEmpty { label = address }
        password = try c.decodeIfPresent(String.self, forKey: .password) ?? ""
        rcon = try c.decodeIfPresent(String.self, forKey: .rcon) ?? ""
    }
}

// Consume one array element even if it cannot decode. A damaged slot must
// keep its index because that index selects the game.
private struct SettingsRecord<Value: Decodable>: Decodable {
    let value: Value?
    init(from decoder: Decoder) { value = try? Value(from: decoder) }
}

private extension KeyedDecodingContainer {
    // Older files omit fields. Only an invalid (or explicit null) field needs recovery.
    func setting<T: Decodable>(_ key: Key, default fallback: T, damaged: inout Bool) -> T {
        if contains(key), (try? decodeNil(forKey: key)) == true {
            damaged = true
            return fallback
        }
        do {
            return try decodeIfPresent(T.self, forKey: key) ?? fallback
        } catch {
            damaged = true
            return fallback
        }
    }
}

/// Per game: the server fields and the servers played on
public struct GameSlot: Codable {
    public var address = ""
    public var password = ""
    public var rcon = ""
    public var servers: [Server] = []

    fileprivate var damaged = false
    enum CodingKeys: String, CodingKey { case address, password, rcon, servers }

    public init() {}

    public init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        address = c.setting(.address, default: "", damaged: &damaged)
        password = c.setting(.password, default: "", damaged: &damaged)
        rcon = c.setting(.rcon, default: "", damaged: &damaged)
        let records = c.setting(.servers, default: [SettingsRecord<Server>](), damaged: &damaged)
        for record in records {
            guard let server = record.value, !trimmed(server.address).isEmpty else {
                damaged = true
                continue
            }
            servers.append(server)
        }
    }
}

/// The launcher's own settings, as the game folder's mohlauncher.json holds them (the Windows and Linux launcher's
/// are the same)
public struct LauncherSettings: Codable {
    public var game = Game.alliedAssault
    public var slots = [GameSlot](repeating: GameSlot(), count: Game.allCases.count)
    /// Quit the launcher once the game has started (Single Player or Connect)
    public var closeOnStart = false

    public enum LoadState { case missing, loaded, recovery }
    public private(set) var loadState = LoadState.missing
    enum CodingKeys: String, CodingKey { case game, slots, closeOnStart }

    public init() {}

    public init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        var damaged = false
        game = c.setting(.game, default: Game.alliedAssault, damaged: &damaged)
        closeOnStart = c.setting(.closeOnStart, default: false, damaged: &damaged)
        let records = c.setting(.slots, default: [SettingsRecord<GameSlot>](), damaged: &damaged)
        slots = records.map { record in
            if record.value?.damaged != false { damaged = true }
            return record.value ?? GameSlot()
        }
        while slots.count < Game.allCases.count { slots.append(GameSlot()) }
        loadState = damaged ? .recovery : .loaded
    }

    private static var unreadable: LauncherSettings {
        var settings = LauncherSettings()
        settings.loadState = .recovery
        return settings
    }

    public static func from(json data: Data?) -> LauncherSettings {
        guard let data else { return LauncherSettings() }
        return (try? JSONDecoder().decode(LauncherSettings.self, from: data)) ?? unreadable
    }

    public static func load(from url: URL) -> LauncherSettings {
        do {
            return from(json: try Data(contentsOf: url))
        } catch CocoaError.fileReadNoSuchFile {
            return LauncherSettings()
        } catch {
            return unreadable
        }
    }

    /// A partial load is usable in memory. Leave the original intact until a clean reload.
    public func save(to url: URL) throws {
        guard loadState != .recovery else { throw CocoaError(.fileReadCorruptFile) }
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        try writePrivately(encoder.encode(self), to: url)
    }

    /// Bookmarks the server in the game's list (added at the end), with the passwords used: a server already there
    /// (or a built-in one) has its passwords kept; a new one only while the list has room (listRows), else false
    @discardableResult
    public mutating func remember(_ game: Game, address: String, password: String, rcon: String) -> Bool {
        let addr = trimmed(address)
        guard !addr.isEmpty else { return false }
        if let k = slots[game.rawValue].servers.firstIndex(where: { sameAddress($0.address, addr) }) {
            slots[game.rawValue].servers[k].address = addr
            slots[game.rawValue].servers[k].password = password
            slots[game.rawValue].servers[k].rcon = rcon
            return true
        }
        guard canBookmark(game, address: addr) else { return false }
        slots[game.rawValue].servers.append(Server(label: addr, address: addr, password: password, rcon: rcon))
        return true
    }

    /// The rows the game's servers take in the list: its built-in ones and the others saved
    public func rows(_ game: Game) -> Int {
        builtinServers.filter { $0.game == game }.count
            + slots[game.rawValue].servers.filter { !isBuiltin(game, $0.address) }.count
    }

    /// Bookmark can keep the server: it's in the list (its passwords then), built in, or the list has room
    public func canBookmark(_ game: Game, address: String) -> Bool {
        let addr = trimmed(address)
        guard !addr.isEmpty else { return false }
        return slots[game.rawValue].servers.contains { sameAddress($0.address, addr) } || isBuiltin(game, addr)
            || rows(game) < listRows
    }
}

/// Writes the file readable by its owner only from its first byte (mohlauncher.json holds passwords): a new file
/// beside it, created 0600, then renamed over it, as Data's atomic write does with the default permissions
public func writePrivately(_ data: Data, to url: URL) throws {
    let temp = url.deletingLastPathComponent().appendingPathComponent(".\(url.lastPathComponent).\(UUID().uuidString)")
    let fd = open(temp.path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0o600)
    guard fd >= 0 else { throw POSIXError(POSIXErrorCode(rawValue: errno) ?? .EIO) }
    var failure: Int32 = 0
    data.withUnsafeBytes { bytes in
        var done = 0
        while done < bytes.count {
            let n = write(fd, bytes.baseAddress! + done, bytes.count - done)
            if n <= 0 {
                if n < 0, errno == EINTR { continue }
                failure = n < 0 ? errno : EIO
                return
            }
            done += n
        }
    }
    if failure == 0, fcntl(fd, F_FULLFSYNC) != 0, fsync(fd) != 0 { failure = errno }
    if close(fd) != 0, failure == 0 { failure = errno }
    if failure == 0, rename(temp.path, url.path) != 0 { failure = errno }
    if failure != 0 {
        unlink(temp.path)
        throw POSIXError(POSIXErrorCode(rawValue: failure) ?? .EIO)
    }
}

/// The rows the server list has, the built-in servers' among them: no more are kept, so it never scrolls
public let listRows = 4

func isBuiltin(_ game: Game, _ address: String) -> Bool {
    builtinServers.contains { $0.game == game && sameAddress($0.address, address) }
}

/// The servers the launcher comes with, first in their game's list: they can't be renamed or removed
public let builtinServers: [(game: Game, label: String, address: String)] = [
    (.alliedAssault, "MoH Reloaded FFA", "151.80.234.90:12203"),
]

/// A server as the list shows it
public struct Listed: Identifiable {
    /// with the passwords last used on it
    public var server: Server
    /// its place in the game's saved servers, if it's there
    public var saved: Int?
    public var builtin: Bool
    public var id: String { builtin ? "builtin:" + server.address : server.id.uuidString }
}

/// The game's list: its built-in servers, then the ones the player bookmarked (a built-in one's entry, which keeps the
/// passwords used, isn't listed twice); the first listRows (a list saved with more before they were capped shows its
/// first ones, and removing one brings the next into view)
public func listedServers(_ settings: LauncherSettings, _ game: Game) -> [Listed] {
    let saved = settings.slots[game.rawValue].servers
    var list: [Listed] = []
    for b in builtinServers where b.game == game {
        let k = saved.firstIndex { sameAddress($0.address, b.address) }
        let server = Server(label: b.label, address: b.address, password: k.map { saved[$0].password } ?? "",
                            rcon: k.map { saved[$0].rcon } ?? "")
        list.append(Listed(server: server, saved: k, builtin: true))
    }
    for (k, s) in saved.enumerated() where !isBuiltin(game, s.address) {
        list.append(Listed(server: s, saved: k, builtin: false))
    }
    return Array(list.prefix(listRows))
}
