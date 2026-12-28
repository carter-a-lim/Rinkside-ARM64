import Foundation
import CryptoKit
import IOKit

// Gameplay release stamped before compilation by tools/release/macos/version.py. This is separate from the
// bundle build number. Never infer the local version from a remote response.
let rinkSideRelease = "0.33.14"
let community = URL(string: "https://play.zamboni.gg")!

struct ServiceError: LocalizedError {
    let errorDescription: String?
    init(_ message: String) { errorDescription = message }
}

final class NoRedirects: NSObject, URLSessionTaskDelegate {
    func urlSession(_ session: URLSession, task: URLSessionTask,
                    willPerformHTTPRedirection response: HTTPURLResponse,
                    newRequest request: URLRequest, completionHandler: @escaping (URLRequest?) -> Void) {
        completionHandler(nil)
    }
}

private func hex<S: Sequence>(_ bytes: S) -> String where S.Element == UInt8 {
    bytes.map { String(format: "%02x", $0) }.joined()
}

// RinkSide's DMI part format (launcher/core/src/hwid.rs). Apple Silicon
// exposes the system UUID via IOPlatformExpertDevice instead of sysfs.
// Only the official login and ticket requests receive the truncated digest.
func computerID() -> String? {
    let service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("IOPlatformExpertDevice"))
    guard service != 0 else { return nil }
    defer { IOObjectRelease(service) }
    guard let text = IORegistryEntryCreateCFProperty(service, "IOPlatformUUID" as CFString, kCFAllocatorDefault, 0)?
        .takeRetainedValue() as? String, var uuid = UUID(uuidString: text)?.uuid else { return nil }
    var data = Data("rinkside-hwid-v1\0smb\0".utf8)
    withUnsafeBytes(of: &uuid) { data.append(contentsOf: $0) }
    data.append(contentsOf: "||".utf8)
    return "v1;smb=" + hex(SHA256.hash(data: data).prefix(16))
}

struct GameIdentity {
    let name, id, ticket, token: String
}

// Only the fields accepted by the match server may cross the helper socket.
struct LiveScore: Codable {
    enum Side: String, Codable { case home, away }
    enum Position: String, Codable { case C, RW, LW, RD, LD, G }
    let away, home, period, clock: String
    let away_score, home_score: Int
    let side: Side?
    let position: Position?
}

final class RinkSideService {
    let server: URL
    private let session: URLSession
    init(_ server: URL = community) {
        self.server = server
        let config = URLSessionConfiguration.ephemeral
        config.timeoutIntervalForRequest = 20
        config.timeoutIntervalForResource = 120
        config.urlCredentialStorage = nil
        config.httpShouldSetCookies = false
        session = URLSession(configuration: config, delegate: NoRedirects(), delegateQueue: nil)
    }
    deinit { session.invalidateAndCancel() }

    private func fetch(_ route: String, fields: (any Encodable)? = nil, token: String? = nil,
                       query: [URLQueryItem] = []) async throws -> Data {
        var url = server.appendingPathComponent(route)
        if !query.isEmpty { url.append(queryItems: query) }
        var request = URLRequest(url: url, cachePolicy: .reloadIgnoringLocalCacheData)
        if let fields {
            request.httpMethod = "POST"
            request.setValue("application/json", forHTTPHeaderField: "Content-Type")
            request.httpBody = try JSONEncoder().encode(fields)
        }
        if server == community && (route == "api/login" || route == "api/game-ticket") {
            request.setValue(computerID(), forHTTPHeaderField: "X-RinkSide-Hwid")
        }
        if let token { request.setValue("Bearer " + token, forHTTPHeaderField: "Authorization") }
        let (data, response) = try await session.data(for: request)
        try Task.checkCancellation()
        let status = (response as? HTTPURLResponse)?.statusCode ?? 0
        guard status == 200 else {
            struct Failure: Decodable { let error: String }
            let reason = try? JSONDecoder().decode(Failure.self, from: data)
            throw ServiceError(reason?.error ?? "RinkSide returned HTTP \(status).")
        }
        return data
    }

    func get<T: Decodable>(_ route: String, token: String? = nil, query: [URLQueryItem] = []) async throws -> T {
        try JSONDecoder().decode(T.self, from: await fetch(route, token: token, query: query))
    }

    // Only the helper has the account credential. Accept game operations at the
    // configured service, never a caller-supplied URL, headers or credentials.
    func gameRequest(route: String, method: String, body: String, token: String) async throws -> Data {
        struct Response: Encodable { let status: Int; let body: String }
        guard let parts = URLComponents(string: route), parts.scheme == nil, parts.host == nil,
              parts.fragment == nil, parts.percentEncodedPath == parts.path,
              route.utf8.count <= 1024 else { throw ServiceError("Invalid game route") }
        let path = parts.path
        let allowed: Bool
        switch method {
        case "GET":
            allowed = ["/api/me", "/api/chat", "/api/online", "/api/friends", "/api/lobbies",
                       "/api/release", "/api/card-backgrounds", "/api/name-colors", "/api/spectate/pending",
                       "/api/discord/app"].contains(path) ||
                      path.range(of: #"^/api/players/[A-Za-z0-9_]{1,15}$"#, options: .regularExpression) != nil
        case "POST":
            allowed = ["/api/chat", "/api/live", "/api/join", "/api/netstats", "/api/desync",
                       "/api/activity", "/api/card-backgrounds", "/api/card-backgrounds/secret",
                       "/api/name-colors",
                       "/api/spectate/ack", "/api/friends"].contains(path)
        case "DELETE":
            allowed = path.range(of: #"^/api/friends/[A-Za-z0-9_]{1,15}$"#, options: .regularExpression) != nil
        default: allowed = false
        }
        guard allowed else { throw ServiceError("Unsupported game request") }
        var url = server.appendingPathComponent(String(path.dropFirst()))
        // The socket also carries chat and live scores. Never hold it for a long poll.
        if path == "/api/spectate/pending" {
            url.append(queryItems: [.init(name: "wait", value: "0")])
        } else if let query = parts.queryItems {
            url.append(queryItems: query)
        }
        var request = URLRequest(url: url, cachePolicy: .reloadIgnoringLocalCacheData, timeoutInterval: 6)
        request.httpMethod = method
        request.setValue("Bearer " + token, forHTTPHeaderField: "Authorization")
        if method == "POST" {
            request.setValue("application/json", forHTTPHeaderField: "Content-Type")
            request.httpBody = Data(body.utf8)
        }
        let (data, response) = try await session.data(for: request)
        guard data.count <= 256 * 1024 else { throw ServiceError("Game response too large") }
        let status = (response as? HTTPURLResponse)?.statusCode ?? 0
        return try JSONEncoder().encode(Response(status: status, body: String(decoding: data, as: UTF8.self)))
    }

    func login(_ name: String, _ password: String) async throws -> GameIdentity {
        struct Account: Decodable { let username, id_name, token: String }
        struct Ticket: Decodable { let ticket: String }
        let login = try JSONDecoder().decode(Account.self, from: await fetch("api/login",
            fields: ["username": name, "password": password]))
        let valid = { (s: String) in s.range(of: "^[A-Za-z0-9_]{1,15}$", options: .regularExpression) != nil }
        guard valid(login.id_name), valid(login.username), !login.token.isEmpty,
              login.username.caseInsensitiveCompare(name) == .orderedSame else { throw URLError(.cannotParseResponse) }
        let result = try JSONDecoder().decode(Ticket.self, from: await fetch("api/game-ticket",
            fields: ["platform": "macos", "version": rinkSideRelease], token: login.token))
        guard (1...64).contains(result.ticket.utf8.count), !result.ticket.utf8.contains(0) else {
            throw URLError(.cannotParseResponse)
        }
        return GameIdentity(name: login.username, id: login.id_name, ticket: result.ticket, token: login.token)
    }

    func postLiveScore(_ score: LiveScore, token: String) async throws {
        _ = try await fetch("api/live", fields: score, token: token)
    }

    func postMessage(_ text: String, token: String, game: UInt64 = 0) async throws {
        var fields = ["text": text]
        if game != 0 { fields["game"] = String(game) }
        _ = try await fetch("api/chat", fields: fields, token: token)
    }

    // Build a versioned, read-only overlay. Never edit the source installation,
    // offline roster or a directory currently mounted by another client.
    func prepare(game: URL, cache: URL) async throws -> URL {
        struct Release: Decodable { let latest: String }
        struct Info: Decodable { let sha256: String; let size: Int }
        let release: Release = try await get("api/release", query: [
            .init(name: "version", value: rinkSideRelease), .init(name: "platform", value: "macos")])
        guard release.latest.isEmpty || release.latest == rinkSideRelease else {
            throw ServiceError("RinkSide \(release.latest) is required. This Mac build uses \(rinkSideRelease).")
        }
        let info: Info = try await get("rosters/latest.json")
        guard info.sha256.range(of: "^[a-f0-9]{64}$", options: .regularExpression) != nil,
              (12...268435456).contains(info.size) else { throw URLError(.cannotParseResponse) }
        let target = cache.appendingPathComponent(info.sha256, isDirectory: true)
        let fm = FileManager.default
        let packName = "roster.nhlpack"
        func digest(_ bytes: Data) -> String { hex(SHA256.hash(data: bytes)) }
        let cached: Bool
        let pack: Data
        if let data = try? Data(contentsOf: target.appendingPathComponent(packName)),
           data.count == info.size && digest(data) == info.sha256 {
            cached = true
            pack = data
        } else {
            cached = false
            pack = try await fetch("rosters/latest.nhlpack")
            guard pack.count == info.size, digest(pack) == info.sha256 else {
                throw ServiceError("Roster download did not match the server manifest. Please retry.")
            }
        }
        let header = try RosterPack(pack)
        if cached && header.matches(target) {
            return target
        }
        let stage = cache.appendingPathComponent(UUID().uuidString)
        try fm.createDirectory(at: stage, withIntermediateDirectories: true)
        defer { try? fm.removeItem(at: stage) }
        try header.apply(pack, from: game.appendingPathComponent("_compiled"), to: stage)
        try pack.write(to: stage.appendingPathComponent(packName))
        try Task.checkCancellation()
        if fm.fileExists(atPath: target.path) {
            _ = try fm.replaceItemAt(target, withItemAt: stage)
        } else {
            try fm.moveItem(at: stage, to: target)
        }
        return target
    }
}

// NHLRPAK1, as used by launcher/core/src/packs.rs. All offsets are little endian.
private struct RosterPack {
    struct Entry: Decodable {
        let path, source_sha256, target_sha256: String
        let source: String?
        let target_size: Int
    }
    struct Header: Decodable { let files: [Entry] }
    let files: [Entry]
    let start: Int
    static let bad = ServiceError("Invalid RinkSide roster pack.")
    init(_ data: Data) throws {
        guard data.count >= 12, data.prefix(8) == Data("NHLRPAK1".utf8) else { throw Self.bad }
        start = 12 + Int(data.withUnsafeBytes { $0.loadUnaligned(fromByteOffset: 8, as: UInt32.self) }.littleEndian)
        guard start <= data.count else { throw Self.bad }
        files = try JSONDecoder().decode(Header.self, from: data[12..<start]).files
        var budget = 1 << 30
        var names = Set<String>()
        for entry in files {
            guard !entry.path.isEmpty, (0...budget).contains(entry.target_size), names.insert(entry.path.lowercased()).inserted else { throw Self.bad }
            budget -= entry.target_size
            for name in [entry.path, entry.source].compactMap({ $0 }).filter({ !$0.isEmpty }) {
                guard !name.contains("\\"), !name.contains("\0"), !name.contains(":"),
                      name.contains("/"), name.split(separator: "/", omittingEmptySubsequences: false)
                        .allSatisfy({ !$0.isEmpty && $0 != "." && $0 != ".." }) else { throw Self.bad }
            }
        }
        guard names.contains("db/nhlng.db") else { throw Self.bad }
    }

    func matches(_ folder: URL) -> Bool {
        files.allSatisfy { entry in
            guard let bytes = try? Data(contentsOf: folder.appendingPathComponent(entry.path), options: .mappedIfSafe),
                  bytes.count == entry.target_size else { return false }
            return hex(SHA256.hash(data: bytes)) == entry.target_sha256
        }
    }

    func apply(_ pack: Data, from source: URL, to target: URL) throws {
        var pos = start
        func number<T: FixedWidthInteger>(_ type: T.Type) throws -> Int {
            guard MemoryLayout<T>.size <= pack.count - pos else { throw Self.bad }
            let raw = pack.withUnsafeBytes { $0.loadUnaligned(fromByteOffset: pos, as: T.self) }
            pos += MemoryLayout<T>.size
            guard let value = Int(exactly: T(littleEndian: raw)) else { throw Self.bad }
            return value
        }
        for entry in files {
            try Task.checkCancellation()
            let name = entry.source.flatMap { $0.isEmpty ? nil : $0 } ?? entry.path
            let original = try Data(contentsOf: source.appendingPathComponent(name), options: .mappedIfSafe)
            guard hex(SHA256.hash(data: original)) == entry.source_sha256 else {
                throw ServiceError("The source file \(name) differs from the one required by this roster.")
            }
            var output = Data()
            while true {
                let op = try number(UInt8.self)
                if op == 2 { break }
                guard op == 0 || op == 1 else { throw Self.bad }
                let offset = op == 0 ? try number(UInt64.self) : 0
                let n = try number(UInt32.self)
                let buffer = op == 0 ? original : pack
                let begin = op == 0 ? offset : pos
                guard n <= entry.target_size - output.count, begin <= buffer.count,
                      n <= buffer.count - begin else { throw Self.bad }
                output.append(buffer[begin..<(begin+n)])
                if op == 1 { pos += n }
            }
            guard output.count == entry.target_size, hex(SHA256.hash(data: output)) == entry.target_sha256 else {
                throw Self.bad
            }
            let file = target.appendingPathComponent(entry.path)
            try FileManager.default.createDirectory(at: file.deletingLastPathComponent(), withIntermediateDirectories: true)
            try output.write(to: file)
        }
        guard pos == pack.count else { throw Self.bad }
    }
}
