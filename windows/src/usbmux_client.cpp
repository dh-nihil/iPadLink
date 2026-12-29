#include "usbmux_client.hpp"
#include "logger.hpp"

#include <algorithm>
#include <chrono>

namespace ipadlink::win {

namespace {
constexpr const char* kTag = "usbmux";
}

UsbmuxClient::UsbmuxClient() {
    WSADATA wsa{};
    wsaInitialized_ = (WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
}

UsbmuxClient::~UsbmuxClient() {
    stop();
    if (wsaInitialized_) {
        WSACleanup();
    }
}

void UsbmuxClient::start(DeviceCallback onDevicesChanged) {
    if (running_.exchange(true)) {
        return;
    }
    callback_ = std::move(onDevicesChanged);
    thread_ = std::thread([this]() { listenLoop(); });
}

void UsbmuxClient::stop() {
    if (!running_.exchange(false)) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        closeSocket(listenSock_);
    }
    if (thread_.joinable()) {
        thread_.join();
    }
}

std::vector<UsbDeviceInfo> UsbmuxClient::devices() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return devices_;
}

std::optional<UsbDeviceInfo> UsbmuxClient::primaryUsbDevice() const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& d : devices_) {
        if (d.connectionType.empty() || d.connectionType == "USB") {
            return d;
        }
    }
    return std::nullopt;
}

SOCKET UsbmuxClient::openUsbmuxSocket(int timeoutMs) {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
        return INVALID_SOCKET;
    }

    DWORD tv = static_cast<DWORD>(std::max(100, timeoutMs));
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));

    BOOL nodelay = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(kUsbmuxdPort);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    if (connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        closesocket(s);
        return INVALID_SOCKET;
    }
    return s;
}

bool UsbmuxClient::readUsbmuxPacket(SOCKET sock, std::string& outXml) {
    uint8_t hdrBytes[UsbmuxProtocol::kHeaderSize];
    size_t got = 0;
    while (got < sizeof(hdrBytes)) {
        int n = recv(sock, reinterpret_cast<char*>(hdrBytes + got),
                     static_cast<int>(sizeof(hdrBytes) - got), 0);
        if (n <= 0) {
            return false;
        }
        got += static_cast<size_t>(n);
    }

    UsbmuxProtocol::UsbmuxHeader hdr;
    if (!UsbmuxProtocol::parseHeader(hdrBytes, hdr) ||
        hdr.length < UsbmuxProtocol::kHeaderSize ||
        hdr.length > 1024u * 1024u) {
        return false;
    }

    const size_t bodyLen = hdr.length - UsbmuxProtocol::kHeaderSize;
    outXml.resize(bodyLen);
    got = 0;
    while (got < bodyLen) {
        int n = recv(sock, outXml.data() + got, static_cast<int>(bodyLen - got), 0);
        if (n <= 0) {
            return false;
        }
        got += static_cast<size_t>(n);
    }
    return true;
}

void UsbmuxClient::listenLoop() {
    while (running_.load()) {
        SOCKET s = openUsbmuxSocket(5000);
        if (s == INVALID_SOCKET) {
            serviceReachable_.store(false);
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (!devices_.empty()) {
                    devices_.clear();
                    if (callback_) {
                        callback_(devices_);
                    }
                }
            }
            for (int i = 0; i < 15 && running_.load(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            continue;
        }

        // Disable receive timeout for the persistent event stream.
        DWORD noTimeout = 0;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&noTimeout), sizeof(noTimeout));

        {
            std::lock_guard<std::mutex> lock(mutex_);
            listenSock_ = s;
        }

        const auto listenPkt = UsbmuxProtocol::buildListenPacket(nextTag_.fetch_add(1));
        if (!sendAll(s, listenPkt)) {
            std::lock_guard<std::mutex> lock(mutex_);
            closeSocket(listenSock_);
            serviceReachable_.store(false);
            continue;
        }

        serviceReachable_.store(true);
        IL_LOG_INFO(kTag, "Connected to Apple Mobile Device Service (usbmuxd).");

        std::string xml;
        while (running_.load() && readUsbmuxPacket(s, xml)) {
            const auto ev = UsbmuxProtocol::parseUsbmuxMessage(xml);
            bool changed = false;
            std::vector<UsbDeviceInfo> snapshot;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (ev.kind == UsbmuxProtocol::EventKind::Attached && ev.deviceId != 0) {
                    if (ev.connectionType.empty() || ev.connectionType == "USB") {
                        auto it = std::find_if(devices_.begin(), devices_.end(),
                                               [&](const UsbDeviceInfo& d) { return d.deviceId == ev.deviceId; });
                        if (it == devices_.end()) {
                            devices_.push_back(UsbDeviceInfo{ev.deviceId, ev.serialNumber, ev.connectionType});
                            changed = true;
                            IL_LOG_INFO(kTag, "iPad attached via USB (DeviceID=" + std::to_string(ev.deviceId) +
                                                  ", Serial=" + ev.serialNumber + ")");
                        }
                    }
                } else if (ev.kind == UsbmuxProtocol::EventKind::Detached && ev.deviceId != 0) {
                    auto prevSize = devices_.size();
                    std::erase_if(devices_, [&](const UsbDeviceInfo& d) { return d.deviceId == ev.deviceId; });
                    if (devices_.size() != prevSize) {
                        changed = true;
                        IL_LOG_INFO(kTag, "iPad detached (DeviceID=" + std::to_string(ev.deviceId) + ")");
                    }
                }
                if (changed) {
                    snapshot = devices_;
                }
            }
            if (changed && callback_) {
                callback_(snapshot);
            }
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            closeSocket(listenSock_);
            serviceReachable_.store(false);
            if (!devices_.empty()) {
                devices_.clear();
                if (callback_) {
                    callback_(devices_);
                }
            }
        }
        if (running_.load()) {
            IL_LOG_WARN(kTag, "usbmuxd connection lost; retrying...");
            std::this_thread::sleep_for(std::chrono::milliseconds(1000));
        }
    }
}

SOCKET UsbmuxClient::connectPort(uint32_t deviceId, uint16_t port, int timeoutMs) {
    SOCKET s = openUsbmuxSocket(timeoutMs);
    if (s == INVALID_SOCKET) {
        return INVALID_SOCKET;
    }

    const auto pkt = UsbmuxProtocol::buildConnectPacket(deviceId, port, nextTag_.fetch_add(1));
    if (!sendAll(s, pkt)) {
        closesocket(s);
        return INVALID_SOCKET;
    }

    std::string reply;
    if (!readUsbmuxPacket(s, reply)) {
        closesocket(s);
        return INVALID_SOCKET;
    }

    const auto ev = UsbmuxProtocol::parseUsbmuxMessage(reply);
    if (ev.kind != UsbmuxProtocol::EventKind::Result || ev.resultNumber != 0) {
        closesocket(s);
        return INVALID_SOCKET;
    }

    // Tune tunnel socket for high-throughput, ultra-low-latency streaming.
    BOOL nodelay = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
    int bufSize = 256 * 1024;
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&bufSize), sizeof(bufSize));
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&bufSize), sizeof(bufSize));

    DWORD ioTimeout = 2000;
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&ioTimeout), sizeof(ioTimeout));
    DWORD rcvTimeout = 250;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rcvTimeout), sizeof(rcvTimeout));

    return s;
}

bool UsbmuxClient::sendAll(SOCKET sock, std::span<const uint8_t> data) {
    if (sock == INVALID_SOCKET) {
        return false;
    }
    size_t sent = 0;
    while (sent < data.size()) {
        int n = send(sock, reinterpret_cast<const char*>(data.data() + sent),
                     static_cast<int>(data.size() - sent), 0);
        if (n <= 0) {
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    return true;
}

int UsbmuxClient::recvSome(SOCKET sock, std::span<uint8_t> buf) {
    if (sock == INVALID_SOCKET || buf.empty()) {
        return -1;
    }
    int n = recv(sock, reinterpret_cast<char*>(buf.data()), static_cast<int>(buf.size()), 0);
    if (n > 0) {
        return n;
    }
    if (n == 0) {
        return -1;  // Clean disconnect
    }
    const int err = WSAGetLastError();
    if (err == WSAETIMEDOUT || err == WSAEWOULDBLOCK) {
        return 0;  // Non-fatal timeout
    }
    return -1;
}

void UsbmuxClient::closeSocket(SOCKET& sock) {
    if (sock != INVALID_SOCKET) {
        shutdown(sock, SD_BOTH);
        closesocket(sock);
        sock = INVALID_SOCKET;
    }
}

}  // namespace ipadlink::win
