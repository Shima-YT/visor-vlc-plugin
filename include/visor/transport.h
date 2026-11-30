// SPDX-License-Identifier: GPL-3.0-only
// TCP transport for the goggles' raw video output.
//
// The goggles' liveview-stream plugin listens on the USB network address
// 192.168.60.2 port 9100 and accepts ONE client at a time. It performs no
// handshake and reads nothing from us: on accept it writes its cached parameter
// sets and then the aircraft's elementary stream, as plain Annex B.
//
// No VLC dependency, so it can be unit-tested and reused by other front ends.
// Windows (Winsock2) and POSIX are both supported.

#ifndef VISOR_TRANSPORT_H
#define VISOR_TRANSPORT_H

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

namespace visor {

struct TransportConfig {
    std::string host = "192.168.60.2";
    uint16_t port = 9100;
    int connect_timeout_ms = 3000;
    int read_timeout_ms = 1500;     // a read that returns nothing for this long
                                    // is reported so the caller can show "stalled"
    int receive_buffer_bytes = 4 << 20;  // the stream peaks around 60 Mbit/s
    bool no_delay = true;           // we never send, but keep the stack honest
};

enum class TransportState { Idle, Connecting, Connected, Stalled, Failed };

const char *transport_state_name(TransportState state);

class TcpSource {
public:
    TcpSource();
    ~TcpSource();
    TcpSource(const TcpSource &) = delete;
    TcpSource &operator=(const TcpSource &) = delete;

    bool open(const TransportConfig &config, std::string *error);
    void close();
    bool is_open() const;

    // Blocking read, bounded by read_timeout_ms.
    //   > 0  bytes received
    //   = 0  timed out with nothing to read (not an error; state becomes Stalled)
    //   < 0  peer closed or a socket error; error is set
    long read(uint8_t *data, size_t size, std::string *error);

    // Ask the reader to give up from another thread. Safe to call any time.
    void cancel();

    TransportState state() const { return state_.load(); }
    uint64_t bytes_received() const { return bytes_; }
    std::chrono::steady_clock::time_point connected_at() const { return connected_at_; }

    // Measured throughput since the connection opened, bits per second.
    double bitrate_bps() const;

private:
    struct Impl;
    Impl *impl_;
    std::atomic<TransportState> state_{TransportState::Idle};
    std::atomic<bool> cancelled_{false};
    uint64_t bytes_ = 0;
    std::chrono::steady_clock::time_point connected_at_{};
};

} // namespace visor

#endif // VISOR_TRANSPORT_H
