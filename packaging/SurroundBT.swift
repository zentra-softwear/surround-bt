// App nativa: abre una ventana propia con la interfaz y arranca/cierra el motor por dentro.
import Cocoa
import UniformTypeIdentifiers
import WebKit

final class AppDelegate: NSObject, NSApplicationDelegate, WKNavigationDelegate, WKUIDelegate, WKScriptMessageHandler {
    var window: NSWindow!
    var web: WKWebView!
    var server: Process?
    var port: Int = 8890
    var bootId: Int = 0
    var serverExitedEarly = false

    var logURL: URL {
        let logs = FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent("Library/Logs")
        try? FileManager.default.createDirectory(at: logs, withIntermediateDirectories: true)
        return logs.appendingPathComponent("Surround BT.log")
    }

    func applicationDidFinishLaunching(_ n: Notification) {
        buildMenu()
        let cfg = WKWebViewConfiguration()
        cfg.mediaTypesRequiringUserActionForPlayback = []
        if #available(macOS 12.3, *) { cfg.preferences.isElementFullscreenEnabled = true }

        let ucc = WKUserContentController()
        let macFlag = WKUserScript(
            source: "document.documentElement.classList.add('mac-app');",
            injectionTime: .atDocumentStart,
            forMainFrameOnly: true
        )
        ucc.addUserScript(macFlag)
        ucc.add(self, name: "pickFile")
        ucc.add(self, name: "nativeAction")
        cfg.userContentController = ucc

        web = WKWebView(frame: .zero, configuration: cfg)
        web.navigationDelegate = self
        web.uiDelegate = self
        web.setValue(false, forKey: "drawsBackground")

        window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 1240, height: 860),
                          styleMask: [.titled, .closable, .miniaturizable, .resizable, .fullSizeContentView],
                          backing: .buffered, defer: false)
        window.titlebarAppearsTransparent = true
        window.titleVisibility = .hidden
        window.title = "Surround BT"
        window.minSize = NSSize(width: 390, height: 580)
        window.backgroundColor = NSColor(name: nil) { a in
            a.bestMatch(from: [.darkAqua]) == .darkAqua
                ? NSColor(red: 0.04, green: 0.04, blue: 0.055, alpha: 1)
                : NSColor(red: 0.949, green: 0.953, blue: 0.969, alpha: 1)
        }
        window.contentView = web
        window.center()
        window.setFrameAutosaveName("SurroundBTWindow")
        window.makeKeyAndOrderFront(nil)

        bootEngine()
    }

    func bootEngine() {
        bootId += 1
        let currentBoot = bootId
        serverExitedEarly = false
        web.loadHTMLString(loadingHTML, baseURL: nil)

        if let p = server, p.isRunning { p.terminate() }
        server = nil

        DispatchQueue.global(qos: .userInitiated).async {
            if self.isSurroundRunning(on: 8890) {
                self.port = 8890
                DispatchQueue.main.async {
                    guard self.bootId == currentBoot else { return }
                    self.loadUI()
                }
                return
            }

            let chosen = self.findFreePort(startingAt: 8890) ?? 8890
            self.port = chosen

            DispatchQueue.main.async {
                guard self.bootId == currentBoot else { return }
                self.startServer(on: chosen, bootToken: currentBoot)
                self.waitAndLoad(tries: 0, bootToken: currentBoot)
            }
        }
    }

    func startServer(on chosenPort: Int, bootToken: Int) {
        guard let res = Bundle.main.resourcePath else {
            showError("No se encontró el motor interno dentro de la app.")
            return
        }
        let exe = URL(fileURLWithPath: res + "/server/sbt-server")
        guard FileManager.default.isExecutableFile(atPath: exe.path) else {
            showError("Falta el motor de sonido dentro de Surround BT.app.")
            return
        }

        let p = Process()
        p.executableURL = exe
        var env = ProcessInfo.processInfo.environment
        env["SBT_PORT"] = String(chosenPort)
        env["PYTHONUNBUFFERED"] = "1"
        p.environment = env

        let log = logURL
        FileManager.default.createFile(atPath: log.path, contents: nil)
        if let h = try? FileHandle(forWritingTo: log) {
            p.standardOutput = h
            p.standardError = h
        }

        p.terminationHandler = { [weak self] proc in
            DispatchQueue.main.async {
                guard let self = self, self.bootId == bootToken else { return }
                if proc.terminationStatus != 0 && !self.isSurroundRunning(on: self.port) {
                    self.serverExitedEarly = true
                    self.showError("El motor de sonido se cerró inesperadamente (código \(proc.terminationStatus)).")
                }
            }
        }

        do {
            try p.run()
            server = p
        } catch {
            NSLog("No pude arrancar el motor: \(error)")
            showError("No pude arrancar el motor: \(error.localizedDescription)")
        }
    }

    func waitAndLoad(tries: Int, bootToken: Int) {
        guard bootId == bootToken, !serverExitedEarly else { return }
        if portOpen(port) {
            loadUI()
        } else if tries < 120 {
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.25) {
                self.waitAndLoad(tries: tries + 1, bootToken: bootToken)
            }
        } else {
            showError("El motor tardó demasiado en responder.")
        }
    }

    func loadUI() {
        web.load(URLRequest(url: URL(string: "http://127.0.0.1:\(port)/")!))
    }

    func showError(_ detail: String) {
        let escaped = detail
            .replacingOccurrences(of: "&", with: "&amp;")
            .replacingOccurrences(of: "<", with: "&lt;")
            .replacingOccurrences(of: ">", with: "&gt;")
        web.loadHTMLString(errorHTML(detail: escaped), baseURL: nil)
    }

    func isSurroundRunning(on p: Int) -> Bool {
        guard portOpen(p), let url = URL(string: "http://127.0.0.1:\(p)/api/state") else { return false }
        let sem = DispatchSemaphore(value: 0)
        var ok = false
        var req = URLRequest(url: url)
        req.timeoutInterval = 0.6
        URLSession.shared.dataTask(with: req) { data, resp, _ in
            if let http = resp as? HTTPURLResponse, http.statusCode == 200,
               let data = data, let text = String(data: data, encoding: .utf8),
               text.contains("\"speakers\"") {
                ok = true
            }
            sem.signal()
        }.resume()
        _ = sem.wait(timeout: .now() + 0.8)
        return ok
    }

    func findFreePort(startingAt start: Int) -> Int? {
        for p in start..<(start + 30) {
            if !portOpen(p) { return p }
        }
        return nil
    }

    func portOpen(_ p: Int) -> Bool {
        let s = socket(AF_INET, SOCK_STREAM, 0)
        if s < 0 { return false }
        defer { close(s) }
        var addr = sockaddr_in()
        addr.sin_family = sa_family_t(AF_INET)
        addr.sin_port = in_port_t(UInt16(p).bigEndian)
        addr.sin_addr.s_addr = inet_addr("127.0.0.1")
        return withUnsafePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                connect(s, $0, socklen_t(MemoryLayout<sockaddr_in>.size)) == 0
            }
        }
    }

    // Puente JS -> App nativa (selector de archivos Finder y acciones de recuperación).
    func userContentController(_ userContentController: WKUserContentController, didReceive message: WKScriptMessage) {
        if message.name == "pickFile" {
            openMediaPanel()
        } else if message.name == "nativeAction", let action = message.body as? String {
            if action == "retry" {
                bootEngine()
            } else if action == "openLog" {
                NSWorkspace.shared.open(logURL)
            }
        }
    }

    func openMediaPanel() {
        let panel = NSOpenPanel()
        panel.title = "Elegir video o música"
        panel.prompt = "Elegir"
        panel.canChooseFiles = true
        panel.canChooseDirectories = false
        panel.allowsMultipleSelection = false
        var types: [UTType] = [.movie, .audio, .mpeg4Movie, .quickTimeMovie, .mp3, .wav, .aiff]
        for ext in ["mkv", "webm", "m4v", "m4a", "flac", "ogg", "aac", "ac3", "avi"] {
            if let t = UTType(filenameExtension: ext) { types.append(t) }
        }
        panel.allowedContentTypes = types
        panel.beginSheetModal(for: window) { [weak self] resp in
            guard resp == .OK, let url = panel.url, let self = self else { return }
            if let data = try? JSONSerialization.data(withJSONObject: [url.path]),
               let json = String(data: data, encoding: .utf8) {
                self.web.evaluateJavaScript("window.__onPickedFile && window.__onPickedFile(\(json)[0]);", completionHandler: nil)
            }
        }
    }

    // Enlaces externos (descargar BlackHole, etc.) en el navegador.
    func webView(_ w: WKWebView, decidePolicyFor a: WKNavigationAction,
                 decisionHandler: @escaping (WKNavigationActionPolicy) -> Void) {
        if let u = a.request.url, let h = u.host, h != "127.0.0.1", h != "localhost", u.scheme?.hasPrefix("http") == true {
            NSWorkspace.shared.open(u); decisionHandler(.cancel); return
        }
        decisionHandler(.allow)
    }

    // Diálogos de JavaScript (confirm/alert).
    func webView(_ w: WKWebView, runJavaScriptConfirmPanelWithMessage message: String,
                 initiatedByFrame frame: WKFrameInfo, completionHandler: @escaping (Bool) -> Void) {
        let a = NSAlert()
        a.messageText = message
        a.addButton(withTitle: "Aceptar")
        a.addButton(withTitle: "Cancelar")
        a.beginSheetModal(for: window) { completionHandler($0 == .alertFirstButtonReturn) }
    }

    func webView(_ w: WKWebView, runJavaScriptAlertPanelWithMessage message: String,
                 initiatedByFrame frame: WKFrameInfo, completionHandler: @escaping () -> Void) {
        let a = NSAlert()
        a.messageText = message
        a.addButton(withTitle: "Aceptar")
        a.beginSheetModal(for: window) { _ in completionHandler() }
    }

    func applicationShouldHandleReopen(_ sender: NSApplication, hasVisibleWindows flag: Bool) -> Bool {
        window.makeKeyAndOrderFront(nil)
        return true
    }

    func applicationShouldTerminateAfterLastWindowClosed(_ s: NSApplication) -> Bool { true }

    func applicationWillTerminate(_ n: Notification) {
        guard let p = server, p.isRunning else { return }
        p.terminate()
        let deadline = Date().addingTimeInterval(1.5)
        while p.isRunning && Date() < deadline {
            Thread.sleep(forTimeInterval: 0.05)
        }
    }

    func buildMenu() {
        let main = NSMenu()
        let appItem = NSMenuItem(); main.addItem(appItem)
        let app = NSMenu()
        app.addItem(withTitle: "Acerca de Surround BT", action: #selector(NSApplication.orderFrontStandardAboutPanel(_:)), keyEquivalent: "")
        app.addItem(.separator())
        app.addItem(withTitle: "Configuración guiada…", action: #selector(openWizard), keyEquivalent: ",")
        app.addItem(withTitle: "Ver registro técnico", action: #selector(openLog), keyEquivalent: "")
        app.addItem(.separator())
        app.addItem(withTitle: "Ocultar Surround BT", action: #selector(NSApplication.hide(_:)), keyEquivalent: "h")
        app.addItem(withTitle: "Salir de Surround BT", action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q")
        appItem.submenu = app

        let editItem = NSMenuItem(); main.addItem(editItem)
        let edit = NSMenu(title: "Edición")
        edit.addItem(withTitle: "Cortar", action: #selector(NSText.cut(_:)), keyEquivalent: "x")
        edit.addItem(withTitle: "Copiar", action: #selector(NSText.copy(_:)), keyEquivalent: "c")
        edit.addItem(withTitle: "Pegar", action: #selector(NSText.paste(_:)), keyEquivalent: "v")
        edit.addItem(withTitle: "Seleccionar todo", action: #selector(NSText.selectAll(_:)), keyEquivalent: "a")
        editItem.submenu = edit

        let winItem = NSMenuItem(); main.addItem(winItem)
        let win = NSMenu(title: "Ventana")
        win.addItem(withTitle: "Cerrar ventana", action: #selector(NSWindow.performClose(_:)), keyEquivalent: "w")
        win.addItem(withTitle: "Minimizar", action: #selector(NSWindow.performMiniaturize(_:)), keyEquivalent: "m")
        win.addItem(withTitle: "Recargar", action: #selector(reload), keyEquivalent: "r")
        winItem.submenu = win
        NSApp.mainMenu = main
    }

    @objc func reload() { web.reload() }
    @objc func openWizard() { web.evaluateJavaScript("typeof openWizard==='function'&&openWizard();", completionHandler: nil) }
    @objc func openLog() { NSWorkspace.shared.open(logURL) }

    let loadingHTML = """
    <!doctype html><html lang="es"><head><meta charset="utf-8"><style>
    :root{--bg:#f2f3f7;--ink:#111318;--muted:#52525b;--acc:#0062cc}
    @media (prefers-color-scheme:dark){:root{--bg:#0a0a0e;--ink:#f4f5f8;--muted:#a1a1aa;--acc:#3b9eff}}
    body{margin:0;height:100vh;display:grid;place-items:center;background:var(--bg);color:var(--ink);
      font:500 16px -apple-system,BlinkMacSystemFont,sans-serif;-webkit-font-smoothing:antialiased}
    .box{display:flex;flex-direction:column;align-items:center;gap:14px;text-align:center}
    .spin{width:30px;height:30px;border-radius:50%;border:3px solid rgba(128,128,128,.22);border-top-color:var(--acc);
      animation:r .85s linear infinite}
    @keyframes r{to{transform:rotate(360deg)}}
    .t{font-size:18px;font-weight:700;letter-spacing:-.02em}
    .s{font-size:14px;color:var(--muted)}
    </style></head><body><div class="box"><div class="spin"></div><div class="t">Surround BT</div>
    <div class="s">Preparando el motor de sonido…</div></div></body></html>
    """

    func errorHTML(detail: String) -> String {
        return """
        <!doctype html><html lang="es"><head><meta charset="utf-8"><style>
        :root{--bg:#f2f3f7;--card:#fff;--ink:#111318;--muted:#52525b;--acc:#0062cc;--btn:#e5e7eb}
        @media (prefers-color-scheme:dark){:root{--bg:#0a0a0e;--card:#15161c;--ink:#f4f5f8;--muted:#a1a1aa;--acc:#3b9eff;--btn:#252730}}
        body{margin:0;height:100vh;display:grid;place-items:center;background:var(--bg);color:var(--ink);
          font:400 15px -apple-system,sans-serif;padding:24px}
        .card{max-width:420px;background:var(--card);border-radius:20px;padding:28px;text-align:center;
          box-shadow:0 12px 32px rgba(0,0,0,.12)}
        h1{margin:0 0 8px;font-size:19px}
        p{margin:0 0 20px;color:var(--muted);line-height:1.5}
        .row{display:flex;gap:10px;justify-content:center}
        button{border:0;border-radius:999px;padding:10px 18px;font:600 14px -apple-system,sans-serif;cursor:pointer}
        .p{background:var(--acc);color:#fff}
        .s{background:var(--btn);color:var(--ink)}
        </style></head><body><div class="card"><h1>No se pudo iniciar el sonido</h1>
        <p>\(detail)</p>
        <div class="row">
          <button class="p" onclick="webkit.messageHandlers.nativeAction.postMessage('retry')">Reintentar</button>
          <button class="s" onclick="webkit.messageHandlers.nativeAction.postMessage('openLog')">Ver registro</button>
        </div></div></body></html>
        """
    }
}

let app = NSApplication.shared
let delegate = AppDelegate()
app.delegate = delegate
app.setActivationPolicy(.regular)
app.activate(ignoringOtherApps: true)
app.run()
