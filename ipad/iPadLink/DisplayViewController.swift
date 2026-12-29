import ReplayKit
import UIKit

final class DisplayViewController: UIViewController {
    private let inputViewLayer = PencilInputView()
    private var renderer: MetalRenderer?
    private let decoder = VideoDecoder()
    private let server = UsbTcpServer(port: IPadLinkProtocol.portWinToIpad, maxPendingVideoSends: 1, label: "com.ipadlink.mod1")

    private var settings = IPadLinkProtocol.SettingsSyncPayload()
    private var seq: UInt32 = 1
    private var frameCount = 0
    private var bytesReceived = 0
    private var lastStatTime = ProcessInfo.processInfo.systemUptime
    private var latestRttMs = 0.0
    private var lastIdrRequestTime: TimeInterval = 0

    // Idle & floating HUD views.
    private let idleOverlay = UIView()
    private let statusLabel = UILabel()
    private let hudLabel = UILabel()
    private let menuPillButton = UIButton(type: .system)
    private let quickMenuPanel = UIStackView()
    private let pencilLockButton = UIButton(type: .system)
    private let inputModeButton = UIButton(type: .system)
    private let orientButton = UIButton(type: .system)
    private let hudToggleButton = UIButton(type: .system)
    private let broadcastPickerContainer = UIView()

    override var prefersStatusBarHidden: Bool { true }
    override var prefersHomeIndicatorAutoHidden: Bool { true }
    override var preferredScreenEdgesDeferringSystemGestures: UIRectEdge { .all }

    override func viewDidLoad() {
        super.viewDidLoad()
        UIApplication.shared.isIdleTimerDisabled = true
        view.backgroundColor = .black

        inputViewLayer.frame = view.bounds
        inputViewLayer.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        view.addSubview(inputViewLayer)

        renderer = MetalRenderer(metalLayer: inputViewLayer.metalLayer)
        setupOverlayUI()
        wireCallbacks()
        applyOrientationLock()

        server.start()
    }

    override func viewDidLayoutSubviews() {
        super.viewDidLayoutSubviews()
        renderer?.updateDrawableSize(inputViewLayer.bounds.size, scale: UIScreen.main.nativeScale)
        renderer?.renderLatest()
    }

    deinit {
        UIApplication.shared.isIdleTimerDisabled = false
        server.stop()
        decoder.invalidate()
    }

    private func setupOverlayUI() {
        // Idle waiting overlay with native resolution + 1-tap ReplayKit picker for Mod 2.
        idleOverlay.translatesAutoresizingMaskIntoConstraints = false
        idleOverlay.backgroundColor = UIColor(white: 0.07, alpha: 0.96)
        view.addSubview(idleOverlay)

        let title = UILabel()
        title.translatesAutoresizingMaskIntoConstraints = false
        title.text = "iPadLink"
        title.font = .systemFont(ofSize: 38, weight: .bold)
        title.textColor = .white

        let nativeBounds = UIScreen.main.nativeBounds
        statusLabel.translatesAutoresizingMaskIntoConstraints = false
        statusLabel.numberOfLines = 0
        statusLabel.textAlignment = .center
        statusLabel.textColor = UIColor(white: 0.78, alpha: 1.0)
        statusLabel.font = .systemFont(ofSize: 16, weight: .medium)
        statusLabel.text = "USB-C bağlantısı bekleniyor...\nDoğal Çözünürlük: \(Int(nativeBounds.width))×\(Int(nativeBounds.height)) @ 60Hz\n\nMod 2 (Ekranı Windows'a Aktar) için aşağıdaki düğmeye dokunun:"

        let broadcastBundleId = (Bundle.main.bundleIdentifier ?? "com.ipadlink.app") + ".broadcast"

        // Pre-bound ReplayKit broadcast picker (launches iPadLinkBroadcast extension).
        broadcastPickerContainer.translatesAutoresizingMaskIntoConstraints = false
        let picker = RPSystemBroadcastPickerView(frame: CGRect(x: 0, y: 0, width: 64, height: 64))
        picker.preferredExtension = broadcastBundleId
        picker.showsMicrophoneButton = false
        picker.backgroundColor = UIColor.systemBlue
        picker.layer.cornerRadius = 32
        picker.tintColor = .white
        broadcastPickerContainer.addSubview(picker)

        let pickerCaption = UILabel()
        pickerCaption.translatesAutoresizingMaskIntoConstraints = false
        pickerCaption.text = "Ekranı Windows'a Aktar (Mod 2)"
        pickerCaption.textColor = .systemBlue
        pickerCaption.font = .systemFont(ofSize: 14, weight: .semibold)

        idleOverlay.addSubview(title)
        idleOverlay.addSubview(statusLabel)
        idleOverlay.addSubview(broadcastPickerContainer)
        idleOverlay.addSubview(pickerCaption)

        NSLayoutConstraint.activate([
            idleOverlay.topAnchor.constraint(equalTo: view.topAnchor),
            idleOverlay.bottomAnchor.constraint(equalTo: view.bottomAnchor),
            idleOverlay.leadingAnchor.constraint(equalTo: view.leadingAnchor),
            idleOverlay.trailingAnchor.constraint(equalTo: view.trailingAnchor),

            title.centerXAnchor.constraint(equalTo: idleOverlay.centerXAnchor),
            title.centerYAnchor.constraint(equalTo: idleOverlay.centerYAnchor, constant: -90),

            statusLabel.centerXAnchor.constraint(equalTo: idleOverlay.centerXAnchor),
            statusLabel.topAnchor.constraint(equalTo: title.bottomAnchor, constant: 16),
            statusLabel.widthAnchor.constraint(lessThanOrEqualToConstant: 520),

            broadcastPickerContainer.centerXAnchor.constraint(equalTo: idleOverlay.centerXAnchor),
            broadcastPickerContainer.topAnchor.constraint(equalTo: statusLabel.bottomAnchor, constant: 24),
            broadcastPickerContainer.widthAnchor.constraint(equalToConstant: 64),
            broadcastPickerContainer.heightAnchor.constraint(equalToConstant: 64),

            pickerCaption.centerXAnchor.constraint(equalTo: idleOverlay.centerXAnchor),
            pickerCaption.topAnchor.constraint(equalTo: broadcastPickerContainer.bottomAnchor, constant: 10),
        ])

        // Compact floating stats HUD.
        hudLabel.translatesAutoresizingMaskIntoConstraints = false
        hudLabel.backgroundColor = UIColor(white: 0.0, alpha: 0.55)
        hudLabel.textColor = .white
        hudLabel.font = .monospacedDigitSystemFont(ofSize: 12, weight: .medium)
        hudLabel.layer.cornerRadius = 8
        hudLabel.clipsToBounds = true
        hudLabel.text = "  -- FPS | -- ms | -- Mbps  "
        view.addSubview(hudLabel)

        // Subtle edge pill to open Quick Menu without interrupting drawing.
        menuPillButton.translatesAutoresizingMaskIntoConstraints = false
        menuPillButton.setTitle("•••", for: .normal)
        menuPillButton.setTitleColor(.white, for: .normal)
        menuPillButton.backgroundColor = UIColor(white: 0.15, alpha: 0.55)
        menuPillButton.layer.cornerRadius = 16
        menuPillButton.addTarget(self, action: #selector(toggleQuickMenu), for: .touchUpInside)
        view.addSubview(menuPillButton)

        // Floating Quick Menu panel (3-finger tap or pill button).
        quickMenuPanel.translatesAutoresizingMaskIntoConstraints = false
        quickMenuPanel.axis = .vertical
        quickMenuPanel.spacing = 10
        quickMenuPanel.alignment = .fill
        quickMenuPanel.isLayoutMarginsRelativeArrangement = true
        quickMenuPanel.layoutMargins = UIEdgeInsets(top: 14, left: 16, bottom: 14, right: 16)
        quickMenuPanel.backgroundColor = UIColor(white: 0.12, alpha: 0.92)
        quickMenuPanel.layer.cornerRadius = 16
        quickMenuPanel.isHidden = true

        styleMenuButton(pencilLockButton, action: #selector(togglePencilOnly))
        styleMenuButton(inputModeButton, action: #selector(toggleInputMode))
        styleMenuButton(orientButton, action: #selector(cycleOrientation))
        styleMenuButton(hudToggleButton, action: #selector(toggleHud))

        let menuBroadcastBtn = RPSystemBroadcastPickerView(frame: CGRect(x: 0, y: 0, width: 220, height: 38))
        menuBroadcastBtn.translatesAutoresizingMaskIntoConstraints = false
        menuBroadcastBtn.preferredExtension = broadcastBundleId
        menuBroadcastBtn.showsMicrophoneButton = false
        menuBroadcastBtn.backgroundColor = UIColor.systemBlue.withAlphaComponent(0.3)
        menuBroadcastBtn.layer.cornerRadius = 8
        menuBroadcastBtn.tintColor = .white

        let mod2Label = UILabel()
        mod2Label.text = "Mod 2: Ekranı Windows'a Aktar"
        mod2Label.textColor = .systemBlue
        mod2Label.font = .systemFont(ofSize: 13, weight: .semibold)
        mod2Label.textAlignment = .center

        quickMenuPanel.addArrangedSubview(pencilLockButton)
        quickMenuPanel.addArrangedSubview(inputModeButton)
        quickMenuPanel.addArrangedSubview(orientButton)
        quickMenuPanel.addArrangedSubview(hudToggleButton)
        quickMenuPanel.addArrangedSubview(mod2Label)
        quickMenuPanel.addArrangedSubview(menuBroadcastBtn)
        view.addSubview(quickMenuPanel)

        NSLayoutConstraint.activate([
            menuBroadcastBtn.heightAnchor.constraint(equalToConstant: 38),

            hudLabel.topAnchor.constraint(equalTo: view.safeAreaLayoutGuide.topAnchor, constant: 8),
            hudLabel.leadingAnchor.constraint(equalTo: view.safeAreaLayoutGuide.leadingAnchor, constant: 12),
            hudLabel.heightAnchor.constraint(equalToConstant: 26),

            menuPillButton.topAnchor.constraint(equalTo: view.safeAreaLayoutGuide.topAnchor, constant: 8),
            menuPillButton.trailingAnchor.constraint(equalTo: view.safeAreaLayoutGuide.trailingAnchor, constant: -12),
            menuPillButton.widthAnchor.constraint(equalToConstant: 48),
            menuPillButton.heightAnchor.constraint(equalToConstant: 32),

            quickMenuPanel.topAnchor.constraint(equalTo: menuPillButton.bottomAnchor, constant: 8),
            quickMenuPanel.trailingAnchor.constraint(equalTo: view.safeAreaLayoutGuide.trailingAnchor, constant: -12),
            quickMenuPanel.widthAnchor.constraint(equalToConstant: 260),
        ])

        refreshMenuTitles()
    }

    private func styleMenuButton(_ btn: UIButton, action: Selector) {
        btn.setTitleColor(.white, for: .normal)
        btn.backgroundColor = UIColor(white: 0.25, alpha: 0.9)
        btn.layer.cornerRadius = 10
        btn.titleLabel?.font = .systemFont(ofSize: 15, weight: .medium)
        btn.contentEdgeInsets = UIEdgeInsets(top: 10, left: 12, bottom: 10, right: 12)
        btn.addTarget(self, action: action, for: .touchUpInside)
    }

    private func refreshMenuTitles() {
        pencilLockButton.setTitle(settings.pencilOnlyLock ? "Sadece Kalem: AÇIK" : "Sadece Kalem: Kapalı", for: .normal)
        inputModeButton.setTitle(settings.inputMode == .windowsInk ? "Girdi: Windows Ink" : "Girdi: Fare Modu", for: .normal)
        switch settings.orientationLock {
        case .landscape: orientButton.setTitle("Yön: Yatay Kilitli", for: .normal)
        case .auto:      orientButton.setTitle("Yön: Otomatik", for: .normal)
        case .portrait:  orientButton.setTitle("Yön: Dikey Kilitli", for: .normal)
        }
        hudToggleButton.setTitle(settings.showHud ? "İstatistik HUD: AÇIK" : "İstatistik HUD: Gizli", for: .normal)
        hudLabel.isHidden = !settings.showHud || idleOverlay.isHidden == false
        inputViewLayer.pencilOnlyLock = settings.pencilOnlyLock
    }

    private func wireCallbacks() {
        decoder.onFrameDecoded = { [weak self] pixelBuffer, fullRange in
            self?.renderer?.display(pixelBuffer: pixelBuffer, fullRange: fullRange)
        }
        decoder.onRequestIdr = { [weak self] in
            self?.requestIdrThrottled()
        }

        inputViewLayer.onPenEvent = { [weak self] p in
            guard let self = self else { return }
            let pkt = IPadLinkProtocol.encodePacket(type: .inputPen, seq: self.nextSeq(), payload: p.encode())
            self.server.send(pkt, droppable: false)
        }
        inputViewLayer.onTouchEvent = { [weak self] t in
            guard let self = self else { return }
            let pkt = IPadLinkProtocol.encodePacket(type: .inputTouch, seq: self.nextSeq(), payload: t.encode())
            self.server.send(pkt, droppable: false)
        }
        inputViewLayer.onPencilAction = { [weak self] a in
            guard let self = self else { return }
            let pkt = IPadLinkProtocol.encodePacket(type: .inputPencilAction, seq: self.nextSeq(), payload: a.encode())
            self.server.send(pkt, droppable: false)
        }
        inputViewLayer.onToggleQuickMenu = { [weak self] in
            self?.toggleQuickMenu()
        }

        server.onConnectionStateChanged = { [weak self] connected in
            DispatchQueue.main.async {
                guard let self = self else { return }
                self.idleOverlay.isHidden = connected
                self.refreshMenuTitles()
                if connected {
                    self.sendHello()
                    self.requestIdrThrottled()
                } else {
                    self.quickMenuPanel.isHidden = true
                    self.renderer?.flush()
                }
            }
        }

        server.onPacketReceived = { [weak self] pkt in
            self?.handlePacket(pkt)
        }
    }

    private func nextSeq() -> UInt32 {
        let cur = seq
        seq &+= 1
        return cur
    }

    private func sendHello() {
        let native = UIScreen.main.nativeBounds
        let w = UInt32(max(native.width, native.height))
        let h = UInt32(min(native.width, native.height))
        let hasPencilPro: UInt8
        if #available(iOS 17.5, *) { hasPencilPro = 1 } else { hasPencilPro = 0 }

        let hello = IPadLinkProtocol.HelloPayload(
            role: .iPadDisplay,
            preferredCodec: .hevc,
            nativeWidth: w,
            nativeHeight: h,
            refreshHz: 60,
            supportsHevc: 1,
            supportsPencilPro: hasPencilPro,
            deviceName: UIDevice.current.name
        )
        let pkt = IPadLinkProtocol.encodePacket(type: .hello, seq: nextSeq(), payload: hello.encode())
        server.send(pkt, droppable: false)
    }

    private func requestIdrThrottled() {
        let now = ProcessInfo.processInfo.systemUptime
        guard now - lastIdrRequestTime > 0.3 else { return }
        lastIdrRequestTime = now
        let pkt = IPadLinkProtocol.encodePacket(type: .requestIdr, seq: nextSeq(), payload: Data())
        server.send(pkt, droppable: false)
    }

    private func handlePacket(_ pkt: IPadLinkProtocol.Packet) {
        switch pkt.header.type {
        case .videoConfig:
            if let cfg = IPadLinkProtocol.VideoConfigPayload.decode(pkt.payload) {
                decoder.configure(codec: cfg.codec, extraData: cfg.extraData)
            }
        case .videoFrame:
            guard pkt.payload.count > IPadLinkProtocol.VideoFrameHeader.size,
                  let fh = IPadLinkProtocol.VideoFrameHeader.decode(pkt.payload) else {
                return
            }
            let bs = Data(pkt.payload.dropFirst(IPadLinkProtocol.VideoFrameHeader.size))
            let isKey = pkt.header.flags.contains(.keyframe)
            decoder.decode(codec: fh.codec, annexB: bs, ptsUs: fh.ptsUs, isKeyframe: isKey)

            frameCount += 1
            bytesReceived += pkt.payload.count
            let now = ProcessInfo.processInfo.systemUptime
            if now - lastStatTime >= 1.0 {
                let dt = now - lastStatTime
                let fps = Double(frameCount) / dt
                let mbps = (Double(bytesReceived) * 8.0) / (dt * 1_000_000.0)
                let rtt = latestRttMs
                lastStatTime = now
                frameCount = 0
                bytesReceived = 0
                DispatchQueue.main.async { [weak self] in
                    self?.hudLabel.text = String(format: "  %.0f FPS | %.1f ms | %.1f Mbps  ", fps, rtt, mbps)
                }
            }
        case .settingsSync:
            if let sp = IPadLinkProtocol.SettingsSyncPayload.decode(pkt.payload) {
                DispatchQueue.main.async { [weak self] in
                    guard let self = self else { return }
                    self.settings = sp
                    self.applyOrientationLock()
                    self.refreshMenuTitles()
                }
            }
        case .ping:
            if pkt.payload.count >= 8 {
                let ts = pkt.payload.readUInt64LE(at: 0)
                let pong = IPadLinkProtocol.encodePingPong(type: .pong, seq: nextSeq(), timestampUs: ts)
                server.send(pong, droppable: false)
            }
        case .pong:
            if pkt.payload.count >= 8 {
                let ts = pkt.payload.readUInt64LE(at: 0)
                let nowUs = UInt64(ProcessInfo.processInfo.systemUptime * 1_000_000.0)
                if nowUs >= ts {
                    latestRttMs = Double(nowUs - ts) / 1000.0
                }
            }
        default:
            break
        }
    }

    private func sendSettingsSync() {
        let pkt = IPadLinkProtocol.encodePacket(type: .settingsSync, seq: nextSeq(), payload: settings.encode())
        server.send(pkt, droppable: false)
    }

    private func applyOrientationLock() {
        guard let delegate = UIApplication.shared.delegate as? AppDelegate else { return }
        switch settings.orientationLock {
        case .landscape: delegate.orientationLock = .landscape
        case .auto:      delegate.orientationLock = .all
        case .portrait:  delegate.orientationLock = .portrait
        }
        setNeedsUpdateOfSupportedInterfaceOrientations()
        if let scene = view.window?.windowScene {
            let prefs = UIWindowScene.GeometryPreferences.iOS(interfaceOrientations: delegate.orientationLock)
            scene.requestGeometryUpdate(prefs)
        }
    }

    @objc private func toggleQuickMenu() {
        quickMenuPanel.isHidden.toggle()
    }

    @objc private func togglePencilOnly() {
        settings.pencilOnlyLock.toggle()
        refreshMenuTitles()
        sendSettingsSync()
    }

    @objc private func toggleInputMode() {
        settings.inputMode = (settings.inputMode == .windowsInk) ? .mouse : .windowsInk
        refreshMenuTitles()
        sendSettingsSync()
    }

    @objc private func cycleOrientation() {
        switch settings.orientationLock {
        case .landscape: settings.orientationLock = .auto
        case .auto:      settings.orientationLock = .portrait
        case .portrait:  settings.orientationLock = .landscape
        }
        applyOrientationLock()
        refreshMenuTitles()
        sendSettingsSync()
    }

    @objc private func toggleHud() {
        settings.showHud.toggle()
        refreshMenuTitles()
        sendSettingsSync()
    }
}
