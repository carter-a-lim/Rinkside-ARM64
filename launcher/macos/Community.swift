import AppKit

struct LobbySnapshot: Decodable {
    struct Player: Decodable { let username: String }
    struct Room: Decodable {
        let name, kind: String
        let capacity: Int
        let members: [Player]
    }
    struct Game: Decodable {
        let mode: String
        let playing: Bool
        let capacity: Int?
        let players: [Player]
    }
    struct Queue: Decodable { let mode: String; let players: Int }
    let rooms: [Room]
    let games: [Game]
    let queues: [Queue]

    var summary: String {
        var lines = rooms.map { room in
            let names = room.members.map(\.username).joined(separator: ", ")
            return "\(room.name)  ·  \(room.members.count)/\(room.capacity)" + (names.isEmpty ? "" : "\n" + names)
        }
        if lines.isEmpty { lines.append("No rooms listed") }
        for queue in queues { lines.append("\(queue.mode)  ·  \(queue.players) searching") }
        for game in games {
            let state = game.playing ? "Playing" : "Lobby"
            let count = String(game.players.count) + (game.capacity.map { "/\($0)" } ?? "")
            lines.append("\(game.mode)  ·  \(state)  ·  \(count)\n" + game.players.map(\.username).joined(separator: ", "))
        }
        return lines.joined(separator: "\n\n")
    }
}

struct ChatPage: Codable {
    struct Message: Codable { let id: Int; let from, text: String }
    let messages: [Message]
    let last: Int
}

@MainActor
func showLobby() {
    let panel = NSAlert()
    panel.messageText = "RinkSide lobbies"
    panel.informativeText = "Current rooms, queues and matches"
    panel.addButton(withTitle: "Back")
    let (scroll, text) = communityText(height: 300)
    scroll.frame.size = NSSize(width: 360, height: 300)
    text.string = "Loading…"
    panel.accessoryView = scroll
    let task = Task {
        do {
            let snapshot: LobbySnapshot = try await RinkSideService().get("api/lobbies")
            text.string = snapshot.summary
        } catch { text.string = error.localizedDescription }
    }
    // Run the default loop between modal passes so that URLSession can finish.
    let modal = NSApp.beginModalSession(for: panel.window)
    while NSApp.runModalSession(modal) == .continue {
        RunLoop.current.run(until: Date(timeIntervalSinceNow: 0.05))
    }
    NSApp.endModalSession(modal)
    panel.window.orderOut(nil)
    task.cancel()
}

@MainActor
private func communityText(height: CGFloat) -> (NSScrollView, NSTextView) {
    let scroll = NSTextView.scrollableTextView()
    scroll.borderType = .bezelBorder
    scroll.hasVerticalScroller = true
    let text = scroll.documentView as! NSTextView
    text.isEditable = false
    text.isRichText = false
    text.font = .systemFont(ofSize: 13)
    text.textContainerInset = NSSize(width: 5, height: 7)
    scroll.heightAnchor.constraint(greaterThanOrEqualToConstant: height).isActive = true
    return (scroll, text)
}

// The helper holds the account token. Chat, live scores and the lobby summary
// use fixed routes. The game cannot supply a URL or arbitrary request.
struct CommunityBridge {
    let service: RinkSideService
    let token: String

    private struct Request: Decodable {
        let game: UInt64
        let after: UInt64?
        let text: String?
        let lobbies: Bool?
        let route: String?
        let method: String?
        let body: String?
    }
    private struct Reply: Encodable {
        var error: String?
        var summary: String?
    }

    private func reply(_ data: Data) async throws -> Data {
        let request = try JSONDecoder().decode(Request.self, from: data)
        let encoder = JSONEncoder()
        if let route = request.route, let method = request.method {
            return try await service.gameRequest(route: route, method: method,
                                                 body: request.body ?? "", token: token)
        }
        if request.lobbies == true {
            let rooms: LobbySnapshot = try await service.get("api/lobbies")
            return try encoder.encode(Reply(summary: rooms.summary))
        }
        if let text = request.text {
            guard !text.isEmpty, text.utf8.count <= 96 else { throw ServiceError("Invalid chat length") }
            try await service.postMessage(text, token: token, game: request.game)
            return try encoder.encode(Reply())
        }
        var query = [URLQueryItem(name: "after", value: String(request.after ?? 0))]
        if request.game != 0 { query.append(.init(name: "game", value: String(request.game))) }
        let page: ChatPage = try await service.get("api/chat", token: token, query: query)
        return try encoder.encode(page)
    }

    func serve(_ local: FileHandle) async {
        defer { try? local.close() }
        do {
            var request = Data()
            for try await byte in local.bytes {
                if byte != 10 {
                    guard request.count < 4 * 1024 * 1024 else { return }
                    request.append(byte)
                    continue
                }
                var answer: Data
                do { answer = try await reply(request) }
                catch { answer = try JSONEncoder().encode(Reply(error: error.localizedDescription)) }
                answer.append(10)
                try local.write(contentsOf: answer)
                request.removeAll(keepingCapacity: true)
            }
        } catch { return } // The game closed the channel.
    }

    func run(_ game: Process) throws -> Never {
        var pair = [Int32](repeating: -1, count: 2)
        guard socketpair(AF_UNIX, SOCK_STREAM, 0, &pair) == 0 else { throw ServiceError("Cannot connect chat") }
        var one: Int32 = 1
        for fd in pair {
            _ = fcntl(fd, F_SETFD, FD_CLOEXEC)
            setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, socklen_t(MemoryLayout<Int32>.size))
        }
        let local = FileHandle(fileDescriptor: pair[0], closeOnDealloc: true)
        let remote = FileHandle(fileDescriptor: pair[1], closeOnDealloc: true)
        game.standardInput = remote
        game.environment = (game.environment ?? ProcessInfo.processInfo.environment).merging(
            ["RINKSIDE_CHAT_SOCKET": "1"]) { _, value in value }
        NSApp.setActivationPolicy(.prohibited)
        try game.run()
        try? remote.close()
        Task.detached { await serve(local) }
        game.waitUntilExit()
        exit(game.terminationStatus)
    }
}
