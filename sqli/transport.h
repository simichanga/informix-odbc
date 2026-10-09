#pragma once

#include "sqli/error.h"

#include <cstddef>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace ifxsqli {

// A blocking TCP connection to an Informix server. Owns the socket; not
// copyable, movable. All reads/writes are exact-count (no short reads) since
// the SQLI framing above this layer depends on that.
class TcpSocket {
public:
#if defined(_WIN32)
    using SocketHandle = unsigned long long; // SOCKET, avoids pulling in winsock2.h here
    static constexpr SocketHandle kInvalid = static_cast<SocketHandle>(~0ULL);
#else
    using SocketHandle = int;
    static constexpr SocketHandle kInvalid = -1;
#endif

    TcpSocket() = default;
    ~TcpSocket();

    TcpSocket(const TcpSocket&) = delete;
    TcpSocket& operator=(const TcpSocket&) = delete;
    TcpSocket(TcpSocket&& other) noexcept;
    TcpSocket& operator=(TcpSocket&& other) noexcept;

    // `useTls` wraps the connection in TLS (Informix's `onsocssl` protocol -
    // a standard TLS handshake immediately after the TCP connect, with the
    // plaintext SQLI protocol running unchanged inside the tunnel above
    // this layer) before any SQLI bytes are sent. NOT yet confirmed against
    // a real `onsocssl` listener: the dev container's exposed ports are
    // 9088 (plain `onsoctcp`) and 9089, which its own sqlhosts lists as
    // `drsoctcp` (DRDA), not SSL - the real `onsocssl` listener is port
    // 9090, which docker-compose.yml does not expose, and the server has
    // no SSL keystore configured (no concsm.cfg, only the unused
    // concsm.example template). `openssl s_client` against both exposed
    // ports confirms neither speaks TLS. This code compiles and links
    // against OpenSSL but has NEITHER a unit test nor a live round trip
    // exercising it (grepped tests/ - nothing references useTls/TLS/SSL);
    // treat as an unverified gap, not a confirmed feature, until the dev
    // container is extended with a real onsocssl listener and a test is
    // written against it.
    // Linux-only for now - requesting TLS
    // on Windows returns a real error rather than silently connecting in
    // plaintext (no OpenSSL dependency on Windows builds at all; see
    // sqli/CMakeLists.txt). Certificate verification is NOT yet performed
    // (SSL_VERIFY_NONE - see transport.cpp's connect()) - encrypts the
    // wire, does not yet authenticate the server; a documented, deliberate
    // gap for this pass, not an oversight.
    [[nodiscard]] static std::expected<TcpSocket, Error> connect(const std::string& host, int port,
                                                                   bool useTls = false);

    [[nodiscard]] std::expected<void, Error> writeAll(std::span<const std::byte> data);
    [[nodiscard]] std::expected<void, Error> readExact(std::span<std::byte> out);

    // Convenience: read exactly n bytes into a freshly-sized buffer.
    [[nodiscard]] std::expected<std::vector<std::byte>, Error> readExactN(std::size_t n);

    void close();
    [[nodiscard]] bool isOpen() const { return fd_ != kInvalid; }

private:
    explicit TcpSocket(SocketHandle fd) : fd_(fd) {}
    TcpSocket(SocketHandle fd, void* ssl, void* sslCtx) : fd_(fd), ssl_(ssl), sslCtx_(sslCtx) {}

    SocketHandle fd_ = kInvalid;
    // SSL*/SSL_CTX*, opaque here so this header (included from driver/,
    // which also builds on Windows) never needs an OpenSSL include -
    // transport.cpp is the only translation unit that knows the real
    // types, and only on non-Windows. Both null when the connection isn't
    // using TLS.
    void* ssl_ = nullptr;
    void* sslCtx_ = nullptr;
};

} // namespace ifxsqli
