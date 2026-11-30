// SPDX-License-Identifier: GPL-3.0-only
#include "visor/transport.h"

#include <cstring>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <winsock2.h>
#  include <ws2tcpip.h>
#  pragma comment(lib, "ws2_32.lib")
using socket_t = SOCKET;
static constexpr socket_t kBadSocket = INVALID_SOCKET;
#else
#  include <arpa/inet.h>
#  include <errno.h>
#  include <fcntl.h>
#  include <netinet/in.h>
#  include <netinet/tcp.h>
#  include <sys/socket.h>
#  include <unistd.h>
using socket_t = int;
static constexpr socket_t kBadSocket = -1;
#endif

namespace visor {
namespace {

std::string last_socket_error() {
#if defined(_WIN32)
    const int code = WSAGetLastError();
    char *text = nullptr;
    FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM
                       | FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr, static_cast<DWORD>(code), 0,
                   reinterpret_cast<LPSTR>(&text), 0, nullptr);
    std::string message = text ? text : "";
    if (text) LocalFree(text);
    while (!message.empty() && (message.back() == '\n' || message.back() == '\r'))
        message.pop_back();
    return message.empty() ? ("winsock error " + std::to_string(code))
                           : (message + " (" + std::to_string(code) + ")");
#else
    return std::string(std::strerror(errno)) + " (" + std::to_string(errno) + ")";
#endif
}

void set_blocking(socket_t handle, bool blocking) {
#if defined(_WIN32)
    u_long mode = blocking ? 0 : 1;
    ioctlsocket(handle, FIONBIO, &mode);
#else
    const int flags = fcntl(handle, F_GETFL, 0);
    fcntl(handle, F_SETFL, blocking ? (flags & ~O_NONBLOCK) : (flags | O_NONBLOCK));
#endif
}

} // namespace

struct TcpSource::Impl {
    socket_t handle = kBadSocket;
#if defined(_WIN32)
    bool winsock_started = false;
#endif
};

const char *transport_state_name(TransportState state) {
    switch (state) {
    case TransportState::Idle: return "idle";
    case TransportState::Connecting: return "connecting";
    case TransportState::Connected: return "connected";
    case TransportState::Stalled: return "stalled";
    case TransportState::Failed: return "failed";
    }
    return "?";
}

TcpSource::TcpSource() : impl_(new Impl) {}

TcpSource::~TcpSource() {
    close();
#if defined(_WIN32)
    if (impl_->winsock_started) WSACleanup();
#endif
    delete impl_;
}

bool TcpSource::is_open() const { return impl_->handle != kBadSocket; }

void TcpSource::cancel() { cancelled_.store(true); }

double TcpSource::bitrate_bps() const {
    if (connected_at_.time_since_epoch().count() == 0) return 0.0;
    const auto seconds = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - connected_at_).count();
    return seconds > 0.05 ? static_cast<double>(bytes_) * 8.0 / seconds : 0.0;
}

bool TcpSource::open(const TransportConfig &config, std::string *error) {
    close();
    cancelled_.store(false);
    state_.store(TransportState::Connecting);
    auto fail = [&](const std::string &what) {
        if (error) *error = what;
        state_.store(TransportState::Failed);
        close();
        return false;
    };

#if defined(_WIN32)
    if (!impl_->winsock_started) {
        WSADATA data;
        if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return fail("WSAStartup failed");
        impl_->winsock_started = true;
    }
#endif

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(config.port);
    if (inet_pton(AF_INET, config.host.c_str(), &address.sin_addr) != 1)
        return fail("not a numeric IPv4 address: " + config.host);

    socket_t handle = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (handle == kBadSocket) return fail("socket(): " + last_socket_error());
    impl_->handle = handle;

    // Connect with a timeout: the goggles are often not up yet, and a default
    // connect can block for tens of seconds.
    set_blocking(handle, false);
    const int started = ::connect(handle, reinterpret_cast<sockaddr *>(&address), sizeof address);
    if (started != 0) {
#if defined(_WIN32)
        const bool in_progress = WSAGetLastError() == WSAEWOULDBLOCK;
#else
        const bool in_progress = errno == EINPROGRESS;
#endif
        if (!in_progress) return fail("connect(): " + last_socket_error());

        fd_set writable;
        FD_ZERO(&writable);
        FD_SET(handle, &writable);
        timeval timeout{config.connect_timeout_ms / 1000,
                        (config.connect_timeout_ms % 1000) * 1000};
        const int ready = ::select(static_cast<int>(handle) + 1, nullptr, &writable, nullptr, &timeout);
        if (ready == 0) return fail("connect timed out after "
                                    + std::to_string(config.connect_timeout_ms) + " ms");
        if (ready < 0) return fail("select(): " + last_socket_error());

        int sockerr = 0;
        socklen_t length = sizeof sockerr;
        if (::getsockopt(handle, SOL_SOCKET, SO_ERROR,
                         reinterpret_cast<char *>(&sockerr), &length) != 0)
            return fail("getsockopt(SO_ERROR): " + last_socket_error());
        if (sockerr != 0) {
#if defined(_WIN32)
            WSASetLastError(sockerr);
#else
            errno = sockerr;
#endif
            return fail("connect(): " + last_socket_error());
        }
    }
    set_blocking(handle, true);

    // A deep receive buffer matters: the stream has been measured at 21-65
    // Mbit/s and a short stall must not cost pictures.
    int size = config.receive_buffer_bytes;
    ::setsockopt(handle, SOL_SOCKET, SO_RCVBUF,
                 reinterpret_cast<const char *>(&size), sizeof size);
    if (config.no_delay) {
        int one = 1;
        ::setsockopt(handle, IPPROTO_TCP, TCP_NODELAY,
                     reinterpret_cast<const char *>(&one), sizeof one);
    }
    // Bound each read so a dead link is noticed without a watchdog thread.
#if defined(_WIN32)
    DWORD read_timeout = static_cast<DWORD>(config.read_timeout_ms);
    ::setsockopt(handle, SOL_SOCKET, SO_RCVTIMEO,
                 reinterpret_cast<const char *>(&read_timeout), sizeof read_timeout);
#else
    timeval read_timeout{config.read_timeout_ms / 1000,
                         (config.read_timeout_ms % 1000) * 1000};
    ::setsockopt(handle, SOL_SOCKET, SO_RCVTIMEO, &read_timeout, sizeof read_timeout);
#endif

    bytes_ = 0;
    connected_at_ = std::chrono::steady_clock::now();
    state_.store(TransportState::Connected);
    if (error) error->clear();
    return true;
}

long TcpSource::read(uint8_t *data, size_t size, std::string *error) {
    if (!is_open()) {
        if (error) *error = "not connected";
        return -1;
    }
    if (cancelled_.load()) {
        if (error) *error = "cancelled";
        return -1;
    }
    const int got = ::recv(impl_->handle, reinterpret_cast<char *>(data),
                           static_cast<int>(size), 0);
    if (got > 0) {
        bytes_ += static_cast<uint64_t>(got);
        state_.store(TransportState::Connected);
        return got;
    }
    if (got == 0) {
        // A real orderly shutdown. The goggles do this when the stream is
        // stopped or another client takes the single slot.
        if (error) *error = "peer closed the connection";
        state_.store(TransportState::Failed);
        return -1;
    }
#if defined(_WIN32)
    const int code = WSAGetLastError();
    const bool timed_out = code == WSAETIMEDOUT || code == WSAEWOULDBLOCK;
#else
    const bool timed_out = errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
#endif
    if (timed_out) {
        // NOT end of stream. The aircraft can be quiet between pictures and
        // during a mode change; treat it as a stall and keep the socket.
        state_.store(TransportState::Stalled);
        if (error) error->clear();
        return 0;
    }
    if (error) *error = "recv(): " + last_socket_error();
    state_.store(TransportState::Failed);
    return -1;
}

void TcpSource::close() {
    if (impl_->handle != kBadSocket) {
#if defined(_WIN32)
        ::shutdown(impl_->handle, SD_BOTH);
        ::closesocket(impl_->handle);
#else
        ::shutdown(impl_->handle, SHUT_RDWR);
        ::close(impl_->handle);
#endif
        impl_->handle = kBadSocket;
    }
    if (state_.load() != TransportState::Failed) state_.store(TransportState::Idle);
}

} // namespace visor
