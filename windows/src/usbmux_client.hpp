#pragma once

#include "ipadlink/protocol.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace ipadlink::win {

struct UsbDeviceInfo {
    uint32_t deviceId = 0;
    std::string serialNumber;
    std::string connectionType;
};

class UsbmuxClient {
public:
    using DeviceCallback = std::function<void(const std::vector<UsbDeviceInfo>&)>;

    UsbmuxClient();
    ~UsbmuxClient();

    UsbmuxClient(const UsbmuxClient&) = delete;
    UsbmuxClient& operator=(const UsbmuxClient&) = delete;

    void start(DeviceCallback onDevicesChanged);
    void stop();

    [[nodiscard]] bool isServiceReachable() const noexcept { return serviceReachable_.load(); }
    [[nodiscard]] std::vector<UsbDeviceInfo> devices() const;
    [[nodiscard]] std::optional<UsbDeviceInfo> primaryUsbDevice() const;

    // Opens a TCP tunnel over usbmuxd to the given device port (TCP_NODELAY enabled).
    // Returns INVALID_SOCKET if the device or app port is not listening.
    SOCKET connectPort(uint32_t deviceId, uint16_t port, int timeoutMs = 2000);

    static bool sendAll(SOCKET sock, std::span<const uint8_t> data);
    static int recvSome(SOCKET sock, std::span<uint8_t> buf);
    static void closeSocket(SOCKET& sock);

private:
    void listenLoop();
    SOCKET openUsbmuxSocket(int timeoutMs);
    bool readUsbmuxPacket(SOCKET sock, std::string& outXml);

    std::atomic<bool> running_{false};
    std::atomic<bool> serviceReachable_{false};
    std::atomic<uint32_t> nextTag_{1};

    mutable std::mutex mutex_;
    std::vector<UsbDeviceInfo> devices_;
    SOCKET listenSock_ = INVALID_SOCKET;
    DeviceCallback callback_;
    std::thread thread_;
    bool wsaInitialized_ = false;
};

}  // namespace ipadlink::win
