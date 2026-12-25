// loadgen.cpp - sends 80 new requests/second and prints what users experience.
//
// usage: ./loadgen <retries> [seconds] [port] [slow_ms] [budget]
//   port     9000 = server, 8000 = proxy
//   slow_ms  work time during the fault (default 1000; 10000 acts like a freeze)
//   budget   retries allowed, as a percentage of new requests (default: no limit)
//
// Each attempt times out after 1 second. A timed-out or rejected request is retried
// at once, up to <retries> times. That is bad client behavior, on purpose: the proxy
// has to cope with it. The server is slowed from t=10s to t=20s.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <string>
#include <unordered_map>

#include "retry_budget.h"

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

constexpr int kRate = 80;
constexpr auto kTimeout = milliseconds(1000);
constexpr int kSlowStart = 10, kSlowEnd = 20;     // seconds
constexpr int kNormalMs = 100;                    // server work time

struct Stats { int fresh = 0, sent = 0, ok = 0, failed = 0, wasted = 0, rejected = 0; };
struct Pending { long id; Clock::time_point deadline; };

void send_line(int fd, const std::string& line) {
    size_t sent = 0;
    while (sent < line.size()) {
        ssize_t n = write(fd, line.data() + sent, line.size() - sent);
        if (n <= 0) { std::perror("lost the server"); std::exit(1); }
        sent += static_cast<size_t>(n);
    }
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <retries> [seconds] [port]\n", argv[0]);
        return 1;
    }
    const int retries = std::atoi(argv[1]);
    const int seconds = argc > 2 ? std::atoi(argv[2]) : 90;
    const int port = argc > 3 ? std::atoi(argv[3]) : 9000;
    const int slow_ms = argc > 4 ? std::atoi(argv[4]) : 1000;
    const bool has_budget = argc > 5;
    RetryBudget budget(has_budget ? std::atof(argv[5]) : 0);
    std::signal(SIGPIPE, SIG_IGN);

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(static_cast<uint16_t>(port));
    if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) < 0) {
        std::perror("cannot connect (is ./server running?)");
        return 1;
    }

    std::unordered_map<long, int> live;  // attempt id -> attempt number
    std::deque<Pending> timeouts;        // same timeout for all, so always in order
    std::string buffer;
    Stats s;
    long next_id = 0, created = 0;

    auto send_attempt = [&](int attempt) {
        long id = next_id++;
        live[id] = attempt;
        timeouts.push_back({id, Clock::now() + kTimeout});
        send_line(fd, "REQ " + std::to_string(id) + "\n");
        ++s.sent;
    };

    // Try again if there are retries left and the budget allows it; otherwise the user sees an error.
    auto retry_or_fail = [&](int attempt) {
        bool allowed = attempt < retries && (!has_budget || budget.try_spend());
        if (allowed) send_attempt(attempt + 1);
        else ++s.failed;
    };

    std::printf("retries=%d\n%5s %5s %6s %5s %7s %7s %9s\n", retries,
                "sec", "new", "sent", "ok", "failed", "wasted", "rejected");
    send_line(fd, "DELAY " + std::to_string(kNormalMs) + "\n");
    const auto start = Clock::now();
    int second = 0;

    while (second < seconds) {
        auto now = Clock::now();

        // 1. Create new requests on schedule, however slow the server is.
        while (start + std::chrono::microseconds(created * 1000000L / kRate) <= now) {
            budget.on_new_request();
            send_attempt(0);
            ++s.fresh;
            ++created;
        }

        // 2. Give up on attempts that took too long, and maybe retry them.
        while (!timeouts.empty() && timeouts.front().deadline <= now) {
            auto it = live.find(timeouts.front().id);
            timeouts.pop_front();
            if (it == live.end()) continue;  // was answered in time
            int attempt = it->second;
            live.erase(it);
            retry_or_fail(attempt);
        }

        // 3. Print one row per second and switch the fault on and off.
        if (now >= start + std::chrono::seconds(second + 1)) {
            ++second;
            std::printf("%5d %5d %6d %5d %7d %7d %9d%s\n", second, s.fresh, s.sent, s.ok,
                        s.failed, s.wasted, s.rejected,
                        second == kSlowStart ? "   <- server slows down" :
                        second == kSlowEnd   ? "   <- server back to full speed" : "");
            std::fflush(stdout);
            s = Stats{};
            if (second == kSlowStart) send_line(fd, "DELAY " + std::to_string(slow_ms) + "\n");
            if (second == kSlowEnd) send_line(fd, "DELAY " + std::to_string(kNormalMs) + "\n");
        }

        // 4. Read replies. A reply to an abandoned attempt is wasted work.
        pollfd p{fd, POLLIN, 0};
        if (poll(&p, 1, 2) > 0) {
            char chunk[4096];
            ssize_t n = read(fd, chunk, sizeof chunk);
            if (n <= 0) { std::fprintf(stderr, "server closed the connection\n"); return 1; }
            buffer.append(chunk, static_cast<size_t>(n));
            size_t end;
            while ((end = buffer.find('\n')) != std::string::npos) {
                bool ok = buffer.rfind("OK ", 0) == 0;    // otherwise "NO <id>"
                long id = std::atol(buffer.c_str() + 3);
                buffer.erase(0, end + 1);
                auto it = live.find(id);
                if (ok) {
                    if (it == live.end()) ++s.wasted;
                    else { ++s.ok; live.erase(it); }
                } else {
                    ++s.rejected;
                    if (it == live.end()) continue;
                    int attempt = it->second;
                    live.erase(it);
                    retry_or_fail(attempt);
                }
            }
        }
    }
    close(fd);
}
