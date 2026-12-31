// The Finder entry point for the Apple Silicon client.
import AppKit
import CryptoKit

let files = FileManager.default
let env = ProcessInfo.processInfo.environment
let bundle = Bundle.main.bundleURL
let support = files.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
let profile = env["RINKSIDE_PROFILE"].map { URL(fileURLWithPath: $0) }
    ?? support.appendingPathComponent("RinkSide Mac")
let savedPath = profile.appendingPathComponent("game-path.txt")
let expected = "d818eb15775c1fee34b057b0fc494b211535d07123230ee45bd7d40991c55624"

if CommandLine.arguments.dropFirst().first == "--launcher-device-header" {
    if let header = computerID() { print(header) }
    exit(0)
}

func validationError(_ game: URL) -> String? {
    guard let image = try? Data(contentsOf: game.appendingPathComponent("default.xex"),
                                options: .mappedIfSafe) else {
        return "Choose the game folder containing default.xex."
    }
    guard SHA256.hash(data: image).map({ String(format: "%02x", $0) }).joined() == expected else {
        return "This copy of default.xex differs from the supported unmodified disc."
    }
    for file in ["boot.big", "cache.big", "_compiled/db/nhlng.db"] {
        if !files.fileExists(atPath: game.appendingPathComponent(file).path) {
            return "Missing \(file). Choose a complete, extracted RinkSide installation."
        }
    }
    return nil
}

func chooseGame() throws -> URL {
    if let override = env["RINKSIDE_GAME"] {
        let url = URL(fileURLWithPath: override)
        if let problem = validationError(url) {
            FileHandle.standardError.write(Data((problem + "\n").utf8))
            exit(2)
        }
        return url
    }
    let parent = bundle.deletingLastPathComponent()
    let saved = try? String(contentsOf: savedPath, encoding: .utf8)
    let local = Bundle.main.object(forInfoDictionaryKey: "RinkSideLocalGame") as? String
    let candidates = [local.map { URL(fileURLWithPath: $0) },
                      saved.map { URL(fileURLWithPath: $0) },
                      parent.appendingPathComponent("game"),
                      parent.appendingPathComponent("RinkSide Library/NHL Legacy/game")]
    if !NSEvent.modifierFlags.contains(.option) {
        for case let url? in candidates where validationError(url) == nil { return url }
    }

    NSApplication.shared.setActivationPolicy(.regular)
    NSApp.activate(ignoringOtherApps: true)
    let panel = NSOpenPanel()
    panel.title = "RinkSide • Locate Game"
    panel.message = "Choose the extracted game folder containing default.xex and _compiled."
    panel.canChooseDirectories = true
    panel.canChooseFiles = false
    panel.allowsMultipleSelection = false
    while panel.runModal() == .OK, let url = panel.url {
        if let problem = validationError(url) {
            let alert = NSAlert()
            alert.messageText = "RinkSide could not open this installation"
            alert.informativeText = problem
            alert.runModal()
            continue
        }
        // A local build's one-off selection must not change the regular app.
        if local == nil {
            try url.path.write(to: savedPath, atomically: true, encoding: .utf8)
        }
        return url
    }
    exit(0)
}

func localAddresses() -> String {
    var first: UnsafeMutablePointer<ifaddrs>?
    guard getifaddrs(&first) == 0, let first else { return "" }
    defer { freeifaddrs(first) }
    var ips = [String]()
    var next: UnsafeMutablePointer<ifaddrs>? = first
    while let entry = next {
        next = entry.pointee.ifa_next
        guard let address = entry.pointee.ifa_addr, address.pointee.sa_family == AF_INET,
              entry.pointee.ifa_flags & UInt32(IFF_UP | IFF_LOOPBACK) == UInt32(IFF_UP) else { continue }
        var buffer = [CChar](repeating: 0, count: Int(NI_MAXHOST))
        if getnameinfo(address, socklen_t(address.pointee.sa_len), &buffer, socklen_t(buffer.count),
                       nil, 0, NI_NUMERICHOST) == 0 {
            ips.append(String(cString: buffer))
        }
    }
    return ips.isEmpty ? "" : "\n\nThis Mac  " + ips.joined(separator: "  ·  ")
}

struct Session {
    let account: GameIdentity
    let service: RinkSideService
    let host: String
    let port: UInt16
    let roster: URL?
}
var onlineSession: Session?
var chosenGame: URL?

@MainActor
func signIn(server: URL, name: String, password: String, game: URL? = nil) -> Session? {
    let service = RinkSideService(server)
    let wait = NSAlert()
    wait.messageText = game == nil ? "Signing in to RinkSide…" : "Checking the release and online roster…"
    wait.informativeText = server.absoluteString
    wait.addButton(withTitle: "Cancel").keyEquivalent = "\u{1b}"
    var result: Result<Session, Error>?
    let task = Task {
        do {
            var roster: URL?
            if let game {
                roster = try await service.prepare(game: game, cache: profile.appendingPathComponent("Rosters"))
            }
            try Task.checkCancellation()
            wait.messageText = "Signing in to RinkSide…"
            let account = try await service.login(name, password)
            result = .success(Session(account: account, service: service, host: server.host!, port: 47801, roster: roster))
        } catch { result = .failure(error) }
    }
    let modal = NSApp.beginModalSession(for: wait.window)
    while result == nil && NSApp.runModalSession(modal) == .continue {
        RunLoop.current.run(until: Date(timeIntervalSinceNow: 0.05))
    }
    NSApp.endModalSession(modal)
    wait.window.orderOut(nil)
    guard let result else { task.cancel(); return nil }
    switch result {
    case .success(let identity): return identity
    case .failure(let error):
        let message = NSAlert()
        message.messageText = "RinkSide sign-in failed"
        message.informativeText = "Check the account, server address and supported client version. " + error.localizedDescription
        message.runModal()
        return nil
    }
}

@MainActor
func chooseServer() -> String? {
    let panel = NSAlert()
    panel.messageText = "Private Server • Experimental"
    panel.informativeText = "Use your account on a trusted private RinkSide server. Enter its HTTPS address and the game server’s IPv4 address. Use a separate password for testing."
    let api = NSTextField()
    api.placeholderString = "https://server.example"
    let password = NSSecureTextField()
    password.placeholderString = "Private server password"
    let player = NSTextField()
    player.placeholderString = "Player name"
    let host = NSTextField()
    host.placeholderString = "Server IPv4 address"
    let port = NSTextField(string: "47801")
    let grid = NSGridView(views: [
        [NSTextField(labelWithString: "Account API"), api],
        [NSTextField(labelWithString: "Player"), player],
        [NSTextField(labelWithString: "Password"), password],
        [NSTextField(labelWithString: "Server"), host],
        [NSTextField(labelWithString: "UDP tunnel"), port]
    ])
    for (field, label) in [(api, "Account API"), (player, "Player"), (password, "Password"),
                           (host, "Game server"), (port, "UDP tunnel")] {
        field.setAccessibilityLabel(label)
    }
    grid.column(at: 0).xPlacement = .trailing
    grid.column(at: 1).width = 215
    grid.rowSpacing = 8
    grid.frame.size = grid.fittingSize
    panel.accessoryView = grid
    panel.addButton(withTitle: "Connect")
    panel.addButton(withTitle: "Back").keyEquivalent = "\u{1b}"
    panel.window.initialFirstResponder = api
    while panel.runModal() == .alertFirstButtonReturn {
        let ip = host.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
        let name = player.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
        var parsed = in_addr()
        guard let server = URL(string: api.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)),
              let domain = server.host, !domain.isEmpty,
              server.user == nil, server.password == nil, server.query == nil, server.fragment == nil,
              server.scheme == "https" || (server.scheme == "http" && domain == "127.0.0.1" && ip == domain),
              !password.stringValue.isEmpty,
              let number = UInt16(port.stringValue), number > 0,
              inet_pton(AF_INET, ip, &parsed) == 1, parsed.s_addr != 0,
              name.range(of: "^[A-Za-z0-9_]{3,15}$", options: .regularExpression) != nil else {
            let message = NSAlert()
            message.messageText = "Check your details"
            message.informativeText = "Enter an HTTPS URL, your username (3–15 letters, digits or underscores), password, server IPv4 address and UDP port (1–65535)."
            message.runModal()
            continue
        }
        let login = signIn(server: server, name: name, password: password.stringValue)
        password.stringValue = ""
        guard let login else { continue }
        onlineSession = Session(account: login.account, service: login.service, host: ip, port: number, roster: nil)
        return "Private Servers/" + ip + "/" + login.account.id.lowercased()
    }
    return nil
}

@MainActor
func chooseCommunity() -> String? {
    let panel = NSAlert()
    panel.messageText = "Play Online"
    panel.informativeText = "Sign in to play.zamboni.gg with your RinkSide account. This experimental Mac port checks the online roster and sends a hashed device ID for RinkSide moderation. Your password isn’t saved."
    let username = NSTextField()
    username.placeholderString = "RinkSide username"
    username.setAccessibilityLabel("RinkSide username")
    let password = NSSecureTextField()
    password.placeholderString = "Password"
    password.setAccessibilityLabel("Password")
    let fields = NSStackView(views: [username, password])
    fields.orientation = .vertical
    fields.alignment = .leading
    for field in [username, password] {
        field.widthAnchor.constraint(equalToConstant: 300).isActive = true
    }
    fields.frame = NSRect(x: 0, y: 0, width: 300, height: 60)
    panel.accessoryView = fields
    panel.addButton(withTitle: "Sign In and Play")
    panel.addButton(withTitle: "Back").keyEquivalent = "\u{1b}"
    panel.window.initialFirstResponder = username
    while panel.runModal() == .alertFirstButtonReturn {
        let name = username.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !name.isEmpty, !password.stringValue.isEmpty else {
            let alert = NSAlert()
            alert.messageText = "Enter your RinkSide username and password."
            alert.runModal()
            continue
        }
        do {
            let game = try chooseGame()
            let login = signIn(server: community, name: name, password: password.stringValue, game: game)
            password.stringValue = ""
            if let login {
                chosenGame = game
                onlineSession = login
                return "Online/" + login.account.id.lowercased()
            }
        } catch { NSAlert(error: error).runModal() }
    }
    return nil
}

// Direct play uses the original two-controller UDP mode. Both players need an
// identical install, a matching client and a new profile on their first game.
@MainActor
func chooseMode() -> String? {
    if let role = env["NHL_NETPLAY"], !role.isEmpty { return "Direct Play" }
    if env["NHL_ONLINE"] == "1" { return "Private Servers/CLI" }
    if env["NHL_VPAD_STDIN"] != nil || env["RINKSIDE_PROFILE"] != nil { return nil }
    NSApplication.shared.setActivationPolicy(.regular)
    NSApp.finishLaunching()
    NSApp.activate(ignoringOtherApps: true)
    let launcher = NSAlert()
    launcher.messageText = "RinkSide"
    launcher.informativeText = "Apple Silicon  •  RinkSide \(rinkSideRelease)\nChoose Play Online for RinkSide matchmaking."
    launcher.addButton(withTitle: "Play Online…")
    launcher.addButton(withTitle: "Play Offline")
    launcher.addButton(withTitle: "Live Lobbies…")
    launcher.addButton(withTitle: "Direct Play…")
    launcher.addButton(withTitle: "Private Server…")
    launcher.addButton(withTitle: "Quit").keyEquivalent = "\u{1b}"
    let address = NSTextField()
    address.placeholderString = "Host IPv4 address"
    address.setAccessibilityLabel("Host IPv4 address")
    let port = NSTextField(string: "47700")
    port.setAccessibilityLabel("UDP port")
    let fields = NSStackView(views: [address, NSTextField(labelWithString: "UDP"), port])
    fields.frame = NSRect(x: 0, y: 0, width: 320, height: 30)
    fields.orientation = .horizontal
    port.widthAnchor.constraint(equalToConstant: 70).isActive = true
    let panel = NSAlert()
    panel.messageText = "Direct Play • Experimental"
    panel.informativeText = "Use the same game data and settings on a trusted network. Host as player 1 or enter the host’s address to join as player 2. Choose Play Now together. Games may fall out of sync." + localAddresses()
    panel.accessoryView = fields
    panel.addButton(withTitle: "Join")
    panel.addButton(withTitle: "Host")
    panel.addButton(withTitle: "Back").keyEquivalent = "\u{1b}"
    panel.window.initialFirstResponder = address
    while true {
        switch launcher.runModal() {
        case .alertFirstButtonReturn:
            if let name = chooseCommunity() { return name }
            continue
        case .alertSecondButtonReturn: return nil
        case .alertThirdButtonReturn:
            showLobby()
            continue
        case NSApplication.ModalResponse(rawValue: 1003): break
        case NSApplication.ModalResponse(rawValue: 1004):
            if let name = chooseServer() { return name }
            continue
        default: exit(0)
        }
        while true {
            let response = panel.runModal()
            if response != .alertFirstButtonReturn && response != .alertSecondButtonReturn { break }
            let ip = address.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
            var parsed = in_addr()
            let host = response == .alertSecondButtonReturn
            guard let number = UInt16(port.stringValue), number > 0,
                  host || (inet_pton(AF_INET, ip, &parsed) == 1 && parsed.s_addr != 0) else {
                let problem = NSAlert()
                problem.messageText = "Check the connection details"
                problem.informativeText = "Enter a UDP port from 1 to 65535. To join, enter the host’s IPv4 address."
                problem.runModal()
                continue
            }
            setenv("NHL_NETPLAY", host ? "host" : "join:" + ip, 1)
            setenv("NHL_NETPLAY_PORT", String(number), 1)
            return "Direct Play"
        }
    }
}

// The Tauri launcher supplies an already authenticated account on a private
// pipe. Do not pass a password or a long-lived token in argv or the game env.
private struct LauncherSession: Decodable {
    let version, server, name, id, ticket, token: String
}

@MainActor
private func launcherMode() throws -> String? {
    guard CommandLine.arguments.dropFirst().first == "--launcher-session" else {
        return chooseMode()
    }
    NSApplication.shared.setActivationPolicy(.regular)
    NSApp.finishLaunching()
    let game = try chooseGame()
    chosenGame = game
    let data = try FileHandle.standardInput.read(upToCount: 65536) ?? Data()
    if data.isEmpty { return nil }
    let account = try JSONDecoder().decode(LauncherSession.self, from: data)
    guard account.version == rinkSideRelease, account.server == community.absoluteString,
          !account.ticket.isEmpty, !account.token.isEmpty,
          !account.name.isEmpty, !account.id.isEmpty, account.id != ".", account.id != "..",
          !account.id.contains("/"), !account.id.contains("\\") else {
        throw ServiceError("The launcher and Mac game need matching releases and a valid RinkSide session.")
    }
    let service = RinkSideService()
    let wait = NSAlert()
    wait.messageText = "Checking the RinkSide roster…"
    wait.addButton(withTitle: "Cancel")
    var result: Result<URL, Error>?
    let task = Task {
        do {
            let roster = try await service.prepare(game: game, cache: profile.appendingPathComponent("Rosters"))
            result = .success(roster)
        } catch { result = .failure(error) }
    }
    let modal = NSApp.beginModalSession(for: wait.window)
    while result == nil && NSApp.runModalSession(modal) == .continue {
        RunLoop.current.run(until: Date(timeIntervalSinceNow: 0.05))
    }
    NSApp.endModalSession(modal)
    wait.window.orderOut(nil)
    guard let result else { task.cancel(); exit(0) }
    let identity = GameIdentity(name: account.name, id: account.id, ticket: account.ticket, token: account.token)
    onlineSession = Session(account: identity, service: service, host: community.host!, port: 47801,
                            roster: try result.get())
    return "Online/" + account.id.lowercased()
}

do {
    try files.createDirectory(at: profile, withIntermediateDirectories: true)
    let mode = try MainActor.assumeIsolated { try launcherMode() }
    let game = try chosenGame ?? chooseGame()
    // Share graphics choices across modes while isolating game saves.
    let settingsRoot = profile.path
    let profile = env["RINKSIDE_PROFILE"] == nil
        ? mode.map { profile.appendingPathComponent($0) } ?? profile : profile
    try files.createDirectory(at: profile, withIntermediateDirectories: true)
    if mode == "Direct Play" {
        unsetenv("NHL_ONLINE")
        // Diagnostic memory dumps are platform-specific. Timing must match the PC.
        setenv("NHL_NETPLAY_HASH_EVERY", "0", 0)
        setenv("NHL_NETPLAY_FPS", "30", 0)
        setenv("NHL_NETPLAY_CLOCK", "quantized", 0)
    }
    let executable = bundle.appendingPathComponent("Contents/MacOS/nhllegacy").path
    guard files.changeCurrentDirectoryPath(profile.path) else {
        throw CocoaError(.fileWriteNoPermission)
    }
    // SDL uses points for the window and physical pixels for its Metal layer.
    // Borderless fills the current desktop. Native fullscreen gets its own Space.
    let display = env["RINKSIDE_DISPLAY_MODE"] ?? "2"
    let width = min(1280, max(640, Int(env["RINKSIDE_WINDOW_WIDTH"] ?? "") ?? 640))
    let cap = Int(env["RINKSIDE_FPS_CAP"] ?? "") ?? 0
    // Only Direct Play advances its lockstep clock on every swap. Normal
    // RinkSide sessions can use the same render limiter as offline play.
    // CAMetalLayer handles display V-Sync independently.
    let fastClock = mode != "Direct Play" && (cap == -1 || (30...240).contains(cap))
    // Match one guest mix period per SDL pull at 48 kHz. Large pulls
    // wake the guest mixer in bursts and can return silent intro blocks
    // even when the output queue is full.
    let defaults = ["RINKSIDE_SETTINGS_ROOT": settingsRoot,
                    "NHL_OFFICIALS_STRIDES": bundle.appendingPathComponent("Contents/Resources/officials").path,
                    "SDL_AUDIO_DEVICE_SAMPLE_FRAMES": "256",
                    "XE_METAL_UPSCALING": "system",
                    "RINKSIDE_METAL_SHADER_DIR": game.appendingPathComponent("_compiled/shaders").path,
                    "SDL_VIDEO_MAC_FULLSCREEN_SPACES": display == "1" ? "0" : "1",
                    // Two guest refresh ticks per replay frame at 60 fps.
                    "REX_UI_VIDEO_MODE_REFRESH_RATE": "120", "XE_METAL_RESOLVE_COMMIT_MIN_DRAWS": "96",
                    "XE_METAL_RESOLVE_WATCH_SCOPE": "range", "XE_METAL_DEFER_RESOLVE_READBACK": "1",
                    // Publish larger batches and park between them instead of
                    // spinning a performance core through gaps in replay draws.
                    "XE_METAL_ENCODE_SPINS": "512", "XE_METAL_ENCODE_PUBLISH_BYTES": "4096",
                    "XE_METAL_ARCHIVE_SAVE_INTERVAL_S": "30"]
    // One mix frame is 256 samples at 48 kHz. The deeper queue can
    // bridge a replay stall at the cost of 43 ms of extra audio delay.
    let mixFrames = env["RINKSIDE_AUDIO_QUEUE_FRAMES"] == "24" ? 24 : 32
    let args = [
        executable, "--app.root=\(profile.path)", "--app.cache_root=\(profile.path)/cache",
        "--app.user_root=\(profile.path)/user", "--title.game_root=\(game.path)",
        "--gpu.driver=metal", "--gpu.vsync=\(!fastClock)", "--apu.max_queued_frames=\(mixFrames)",
        "--runtime.title_memory_mb=0", "--runtime.protect_zero=false",
        "--gpu.xenos.allow_invalid_fetch_constants=true",
        "--gpu.xenos.execute_unclipped_draw_vs_on_cpu=true",
        "--gpu.metal.gpu_allow_invalid_fetch_constants=true",
        "--ui.title=RinkSide", "--ui.fullscreen=\(display != "0")", "--ui.fullscreen_exclusive=false",
        "--ui.window_width=\(width)", "--ui.window_height=\(width * 9 / 16)",
        // Keep the old 640x360 window's guest mode (clamped to 640x480) in all sizes.
        "--ui.video_mode_width=640", "--ui.video_mode_height=480"
    ]
    if let session = onlineSession {
        var environment = env.merging(defaults) { existing, _ in existing }
        for key in environment.keys where key.hasPrefix("NHL_NETPLAY") || key.hasPrefix("NHL_ONLINE") {
            environment.removeValue(forKey: key)
        }
        environment["NHL_ACCOUNT_TOKEN"] = nil
        environment["NHL_ONLINE"] = "1"
        environment["NHL_ONLINE_SERVER"] = session.host
        environment["NHL_ONLINE_TUNNEL"] = session.host + ":" + String(session.port)
        environment["NHL_MATCH_SERVER"] = session.service.server.absoluteString
        environment["NHL_PROFILE_NAME"] = session.account.name
        environment["NHL_PROFILE_ID"] = session.account.id
        environment["NHL_ONLINE_TICKET"] = session.account.ticket
        environment["NHL_RINKSIDE_VERSION"] = rinkSideRelease
        environment["NHL_RINKSIDE_PLATFORM"] = "macos"
        environment["RINKSIDE_ROSTER_ROOT"] = session.roster?.path
        let child = Process()
        child.executableURL = URL(fileURLWithPath: executable)
        child.arguments = Array(args.dropFirst())
        child.environment = environment
        child.currentDirectoryURL = profile
        try CommunityBridge(service: session.service, token: session.account.token).run(child)
    }
    for (key, value) in defaults { setenv(key, value, 0) }
    var argv = args.map { strdup($0) } + [nil]
    execv(executable, &argv)
    throw POSIXError(POSIXErrorCode(rawValue: errno) ?? .EIO)
} catch {
    NSApplication.shared.setActivationPolicy(.regular)
    NSAlert(error: error).runModal()
    exit(1)
}
