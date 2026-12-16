// hal_sim.cpp: HAL for the simulation target: UDP to/from the simulator.
//
//   receive  udp :5001   SENSOR + COMMAND from the sim
//   send     sim:5002    ACTUATOR, TELEMETRY, EVENT, COMMAND_ACK
//
// Why non-blocking sockets: in the FreeRTOS POSIX port each task is a pthread,
// but the FreeRTOS scheduler decides which ONE runs. A task stuck in a
// blocking recv() would hold the CPU "slot" and starve every other task. So we
// never block. SensorTask polls, and hal_get_sensors() drains whatever is
// waiting.
//
// Environment: OV_SIM_HOST (default "sim"), OV_SIM_PORT (5002), OV_FSW_PORT (5001).

#include "hal/hal.h"

#include <arpa/inet.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include "FreeRTOS.h"
#include "task.h"
#include "core/json_codec.h"

namespace {

constexpr int kMaxDatagramsPerDrain = 64;  // bound the loop: at most this many per call
constexpr int kMaxEintrRetries = 8;
constexpr int kResolveAttempts = 120;      // x 0.5 s = wait up to a minute for "sim"
constexpr std::size_t kCmdQueueLen = 8;

int g_sock = -1;
sockaddr_in g_sim_addr{};

// Latest SENSOR (only touched by the task calling hal_get_sensors()).
ov::SensorFrame g_latest{};
bool g_have_new = false;

// Commands received while draining; read by hal_poll_command() from another
// task, so the ring is protected by a FreeRTOS critical section.
ov::CommandFrame g_cmd_ring[kCmdQueueLen];
std::size_t g_cmd_head = 0;  // next to read
std::size_t g_cmd_count = 0;

unsigned long g_rx_bad = 0;
unsigned long g_cmd_dropped = 0;

int env_int(const char* name, int fallback) {
    const char* v = std::getenv(name);
    return (v != nullptr && *v != '\0') ? std::atoi(v) : fallback;
}

void sleep_ms(long ms) {
    timespec ts{ms / 1000, (ms % 1000) * 1000000L};
    nanosleep(&ts, nullptr);
}

bool resolve_sim(const char* host, int port) {
    for (int attempt = 0; attempt < kResolveAttempts; ++attempt) {
        addrinfo hints{};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        addrinfo* res = nullptr;
        // getaddrinfo allocates inside libc; that's fine here because it only
        // runs during init, before the scheduler starts.
        if (getaddrinfo(host, nullptr, &hints, &res) == 0 && res != nullptr) {
            g_sim_addr = *reinterpret_cast<sockaddr_in*>(res->ai_addr);
            g_sim_addr.sin_port = htons(static_cast<uint16_t>(port));
            freeaddrinfo(res);
            return true;
        }
        if (attempt == 0) {
            std::printf("[fsw] waiting for simulator host '%s' to resolve...\n", host);
        }
        sleep_ms(500);
    }
    return false;
}

void push_command(const ov::CommandFrame& c) {
    taskENTER_CRITICAL();
    if (g_cmd_count < kCmdQueueLen) {
        g_cmd_ring[(g_cmd_head + g_cmd_count) % kCmdQueueLen] = c;
        ++g_cmd_count;
    } else {
        ++g_cmd_dropped;  // keep the oldest: commands are executed in order
    }
    taskEXIT_CRITICAL();
}

// Read every waiting datagram (bounded), keeping the newest SENSOR and
// queueing COMMANDs.
void drain() {
    static char buf[ov::kMaxPacketBytes + 1];
    int eintr = 0;
    for (int i = 0; i < kMaxDatagramsPerDrain; ++i) {
        const ssize_t n = recvfrom(g_sock, buf, sizeof(buf), MSG_DONTWAIT, nullptr, nullptr);
        if (n < 0) {
            // The POSIX port's tick signal can interrupt a syscall: retry a few times.
            if (errno == EINTR && ++eintr < kMaxEintrRetries) {
                --i;
                continue;
            }
            return;  // EAGAIN (nothing left) or a real error
        }
        const auto len = static_cast<std::size_t>(n);
        if (len > ov::kMaxPacketBytes) {  // can't happen with this buffer, but be explicit
            ++g_rx_bad;
            continue;
        }
        ov::PacketType type;
        if (!ov::peek_packet_type(buf, len, type)) {
            ++g_rx_bad;
            continue;
        }
        if (type == ov::PacketType::Sensor) {
            ov::SensorFrame f;
            if (ov::decode_sensor(buf, len, f)) {
                g_latest = f;
                g_have_new = true;
            } else {
                ++g_rx_bad;
            }
        } else if (type == ov::PacketType::Command) {
            ov::CommandFrame c;
            if (ov::decode_command(buf, len, c)) {
                push_command(c);
            } else {
                ++g_rx_bad;
            }
        } else {
            ++g_rx_bad;  // nothing else should arrive on this port
        }
    }
}

bool send_raw(const char* data, std::size_t len) {
    if (g_sock < 0 || data == nullptr || len == 0 || len > ov::kMaxPacketBytes) {
        return false;
    }
    for (int attempt = 0; attempt < kMaxEintrRetries; ++attempt) {
        const ssize_t n = sendto(g_sock, data, len, MSG_DONTWAIT,
                                 reinterpret_cast<const sockaddr*>(&g_sim_addr), sizeof(g_sim_addr));
        if (n == static_cast<ssize_t>(len)) return true;
        if (n < 0 && errno == EINTR) continue;
        return false;  // e.g. sim not up yet (ICMP refused): drop, like a real radio link
    }
    return false;
}

}  // namespace

bool hal_init() {
    const char* host = std::getenv("OV_SIM_HOST");
    if (host == nullptr || *host == '\0') host = "sim";
    const int sim_port = env_int("OV_SIM_PORT", 5002);
    const int my_port = env_int("OV_FSW_PORT", 5001);

    g_sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (g_sock < 0) {
        std::perror("[fsw] socket");
        return false;
    }
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    local.sin_port = htons(static_cast<uint16_t>(my_port));
    if (bind(g_sock, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0) {
        std::perror("[fsw] bind");
        return false;
    }
    const int flags = fcntl(g_sock, F_GETFL, 0);
    if (flags < 0 || fcntl(g_sock, F_SETFL, flags | O_NONBLOCK) != 0) {
        std::perror("[fsw] fcntl O_NONBLOCK");
        return false;
    }
    if (!resolve_sim(host, sim_port)) {
        std::printf("[fsw] could not resolve simulator host '%s'\n", host);
        return false;
    }
    char ip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &g_sim_addr.sin_addr, ip, sizeof(ip));
    std::printf("[fsw] HAL(sim): listening udp :%d, sending to %s (%s:%d)\n", my_port, host, ip,
                sim_port);
    return true;
}

bool hal_get_sensors(ov::SensorFrame& out) {
    drain();
    if (!g_have_new) {
        return false;
    }
    out = g_latest;
    g_have_new = false;
    return true;
}

bool hal_set_actuators(const ov::ActuatorFrame& frame) {
    static char buf[ov::kMaxPacketBytes + 1];
    const std::size_t n = ov::encode_actuator(frame, buf, sizeof(buf));
    return n > 0 && send_raw(buf, n);
}

// Print one line to stdout WITHOUT stdio. printf() takes a lock on stdout; if
// the watchdog deletes a task (pthread_cancel) while it's inside printf, that
// lock is never released and every later printf hangs forever. A single
// write(2) syscall holds no user-space lock, so a cancel can't leave one behind.
void log_line(const char* data, std::size_t len) {
    static constexpr char kPrefix[] = "[fsw] ";
    char line[ov::kMaxPacketBytes + 16];
    if (len > ov::kMaxPacketBytes) len = ov::kMaxPacketBytes;
    std::memcpy(line, kPrefix, sizeof(kPrefix) - 1);
    std::memcpy(line + sizeof(kPrefix) - 1, data, len);
    line[sizeof(kPrefix) - 1 + len] = '\n';
    const ssize_t ignored = write(STDOUT_FILENO, line, sizeof(kPrefix) + len);
    (void)ignored;  // logging is best-effort
}

bool hal_send_packet(const char* json, size_t len) {
    // Dev visibility: print EVENT packets to stdout (docker compose logs fsw).
    // This is a HAL detail of the sim target; the STM32 HAL won't print.
    if (json != nullptr && len > 0 && std::strstr(json, "\"type\":\"EVENT\"") != nullptr) {
        log_line(json, len);
    }
    return send_raw(json, len);
}

bool hal_poll_command(ov::CommandFrame& out) {
    bool got = false;
    taskENTER_CRITICAL();
    if (g_cmd_count > 0) {
        out = g_cmd_ring[g_cmd_head];
        g_cmd_head = (g_cmd_head + 1) % kCmdQueueLen;
        --g_cmd_count;
        got = true;
    }
    taskEXIT_CRITICAL();
    return got;
}

void hal_led_set_mode(ov::Mode /*m*/) {
    // No LED in the simulation.
}

#ifdef OV_TEST_HOOKS
// ---- Test builds only (DESIGN.md §5.6): UDP 5003 freeze hook ------------------
namespace {
int g_hook_sock = -2;  // -2: not opened yet, -1: failed

void open_hook_socket() {
    g_hook_sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (g_hook_sock < 0) return;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(static_cast<uint16_t>(env_int("OV_HOOK_PORT", 5003)));
    const int flags = fcntl(g_hook_sock, F_GETFL, 0);
    if (bind(g_hook_sock, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0 || flags < 0 ||
        fcntl(g_hook_sock, F_SETFL, flags | O_NONBLOCK) != 0) {
        close(g_hook_sock);
        g_hook_sock = -1;
        return;
    }
    static constexpr char kMsg[] = "TEST HOOKS ENABLED: listening udp :5003 (not a flight build)";
    log_line(kMsg, sizeof(kMsg) - 1);  // runs inside SensorTask: no stdio (see log_line)
}
}  // namespace

bool hal_poll_test_hook(HalTestHook& out) {
    if (g_hook_sock == -2) open_hook_socket();
    if (g_hook_sock < 0) return false;
    char buf[512];
    const ssize_t n = recvfrom(g_hook_sock, buf, sizeof(buf), MSG_DONTWAIT, nullptr, nullptr);
    if (n <= 0) return false;
    return ov::decode_freeze_hook(buf, static_cast<std::size_t>(n), out.task, sizeof(out.task),
                                  out.duration_s);
}
#endif
