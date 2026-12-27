import XCTest
@testable import LauncherCore

final class SettingsRecoveryTests: XCTestCase {
    private func withFile(_ test: (URL) throws -> Void) throws {
        let fm = FileManager.default
        let root = fm.temporaryDirectory.appendingPathComponent("settings-\(UUID().uuidString)")
        try fm.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? fm.removeItem(at: root) }
        try test(root.appendingPathComponent("mohlauncher.json"))
    }

    func testMissingAndLegacyFilesAreWritable() throws {
        try withFile { url in
            let initial = LauncherSettings.load(from: url)
            XCTAssertEqual(initial.loadState, .missing)
            try initial.save(to: url)
            XCTAssertEqual(LauncherSettings.load(from: url).loadState, .loaded)
            try writePrivately(Data(#"{"slots":[{"servers":[{"address":"legacy"}]}]}"#.utf8), to: url)
            let old = LauncherSettings.load(from: url)
            XCTAssertEqual(old.loadState, .loaded)
            try old.save(to: url)
            let reloaded = LauncherSettings.load(from: url)
            XCTAssertEqual(reloaded.slots.count, 3)
            XCTAssertEqual(reloaded.slots[0].servers.first?.label, "legacy")
            XCTAssertFalse(reloaded.closeOnStart)
        }
    }

    func testDamagedRecordsKeepTheirNeighborsAndGame() throws {
        try withFile { url in
            let original = Data("""
            {"game":2,"closeOnStart":true,"slots":[
              {"servers":[{"address":"first","password":"p"},{"address":17},{"address":"last","rcon":"r"}]},
              7, {"address":false,"servers":[{"address":"third"}]}]}
            """.utf8)
            try writePrivately(original, to: url)
            var s = LauncherSettings.load(from: url)
            XCTAssertEqual(s.loadState, .recovery)
            XCTAssertEqual(s.game, .breakthrough)
            XCTAssertTrue(s.closeOnStart)
            XCTAssertEqual(s.slots.map { $0.servers.map(\.address) }, [["first", "last"], [], ["third"]])
            s.closeOnStart = false
            XCTAssertThrowsError(try s.save(to: url))
            XCTAssertEqual(try Data(contentsOf: url), original)
            let recovered = LauncherSettings.from(json: try JSONEncoder().encode(s))
            XCTAssertEqual(recovered.slots[0].servers.first?.password, "p")
            XCTAssertEqual(recovered.slots[0].servers.last?.rcon, "r")
            XCTAssertEqual(recovered.slots[2].servers.first?.address, "third")
        }
    }

    func testReadFailureCannotOverwriteAfterAccessReturns() throws {
        try withFile { url in
            let fm = FileManager.default
            try fm.createDirectory(at: url, withIntermediateDirectories: false)
            let failed = LauncherSettings.load(from: url)
            XCTAssertEqual(failed.loadState, .recovery)
            try fm.removeItem(at: url)
            let original = Data(#"{"game":1}"#.utf8)
            try writePrivately(original, to: url)
            XCTAssertThrowsError(try failed.save(to: url))
            XCTAssertEqual(try Data(contentsOf: url), original)
            XCTAssertEqual(LauncherSettings.load(from: url).game, .spearhead)
        }
    }

    func testBadJSONAndUnknownGameStayReadOnly() throws {
        try withFile { url in
            for text in ["{", #"{"game":8,"slots":[{"address":"keep"}]}"#] {
                let original = Data(text.utf8)
                try writePrivately(original, to: url)
                let s = LauncherSettings.load(from: url)
                XCTAssertEqual(s.game, .alliedAssault)
                XCTAssertEqual(s.loadState, .recovery)
                if text.count > 1 { XCTAssertEqual(s.slots[0].address, "keep") }
                XCTAssertThrowsError(try s.save(to: url))
                XCTAssertEqual(try Data(contentsOf: url), original)
            }
        }
    }

    func testNullFieldsAndTruncatedFilesStayReadOnly() throws {
        try withFile { url in
            for text in ["", #"{"slots":null}"#, #"{"game":null}"#, #"{"closeOnStart":null}"#,
                         #"{"slots":[{"servers":null}]}"#, #"{"slots":[{"address":null}]}"#] {
                let original = Data(text.utf8)
                try writePrivately(original, to: url)
                let s = LauncherSettings.load(from: url)
                XCTAssertEqual(s.loadState, .recovery, text)
                XCTAssertThrowsError(try s.save(to: url), text)
                XCTAssertEqual(try Data(contentsOf: url), original, text)
            }
        }
    }
}
