import Foundation
import Network

final class UsbTcpServer {
    var onConnectionStateChanged: ((Bool) -> Void)?
    var onPacketReceived: ((IPadLinkProtocol.Packet) -> Void)?

    private let port: UInt16
    private let queue: DispatchQueue
    private var listener: NWListener?
    private var activeConnection: NWConnection?
    private let reader = IPadLinkProtocol.FrameReader()
    private let sendLock = NSLock()
    private var pendingSends = 0
    private let maxPendingVideoSends: Int

    init(port: UInt16, maxPendingVideoSends: Int = 1, label: String = "com.ipadlink.tcp") {
        self.port = port
        self.maxPendingVideoSends = maxPendingVideoSends
        self.queue = DispatchQueue(label: label, qos: .userInteractive)
    }

    var isConnected: Bool {
        sendLock.lock()
        defer { sendLock.unlock() }
        return activeConnection?.state == .ready
    }

    func start() {
        guard listener == nil else { return }
        let tcpOpts = NWProtocolTCP.Options()
        tcpOpts.noDelay = true
        tcpOpts.enableKeepalive = true
        tcpOpts.keepaliveIdle = 2

        let params = NWParameters(tls: nil, tcp: tcpOpts)
        params.allowLocalEndpointReuse = true
        params.requiredLocalEndpoint = NWEndpoint.hostPort(
            host: "127.0.0.1",
            port: NWEndpoint.Port(rawValue: port)!
        )

        guard let nwListener = try? NWListener(using: params) else {
            return
        }
        nwListener.newConnectionHandler = { [weak self] conn in
            self?.accept(conn)
        }
        nwListener.stateUpdateHandler = { [weak self] state in
            if case .failed = state {
                self?.listener?.cancel()
                self?.listener = nil
            }
        }
        listener = nwListener
        nwListener.start(queue: queue)
    }

    func stop() {
        activeConnection?.cancel()
        activeConnection = nil
        listener?.cancel()
        listener = nil
        reader.reset()
        onConnectionStateChanged?(false)
    }

    private func accept(_ conn: NWConnection) {
        // Single active host tunnel at a time.
        activeConnection?.cancel()
        reader.reset()
        activeConnection = conn

        conn.stateUpdateHandler = { [weak self] state in
            guard let self = self else { return }
            switch state {
            case .ready:
                self.onConnectionStateChanged?(true)
                self.receiveLoop(conn)
            case .failed, .cancelled:
                if self.activeConnection === conn {
                    self.activeConnection = nil
                    self.reader.reset()
                    self.onConnectionStateChanged?(false)
                }
            default:
                break
            }
        }
        conn.start(queue: queue)
    }

    private func receiveLoop(_ conn: NWConnection) {
        conn.receive(minimumIncompleteLength: 1, maximumLength: 65536) { [weak self] content, _, isComplete, error in
            guard let self = self, self.activeConnection === conn else { return }
            if let data = content, !data.isEmpty {
                let res = self.reader.push(data)
                if res.error {
                    conn.cancel()
                    return
                }
                for pkt in res.packets {
                    self.onPacketReceived?(pkt)
                }
            }
            if isComplete || error != nil {
                conn.cancel()
                return
            }
            self.receiveLoop(conn)
        }
    }

    @discardableResult
    func send(_ data: Data, droppable: Bool = false) -> Bool {
        sendLock.lock()
        guard let conn = activeConnection, conn.state == .ready else {
            sendLock.unlock()
            return false
        }
        if droppable && pendingSends >= maxPendingVideoSends {
            sendLock.unlock()
            return false
        }
        if droppable {
            pendingSends += 1
        }
        sendLock.unlock()

        conn.send(content: data, completion: .contentProcessed { [weak self] _ in
            if droppable, let self = self {
                self.sendLock.lock()
                self.pendingSends = max(0, self.pendingSends - 1)
                self.sendLock.unlock()
            }
        })
        return true
    }
}
