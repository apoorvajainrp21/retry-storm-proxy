// cluster_load.cpp - 80 users/second through three proxies (ports 8001, 8002, 8003).
//
// 80% of the traffic goes to one proxy: A until t=10s, then B. A crashed proxy is
// skipped. Failed attempts are retried at once, up to 3 times.
//
// usage: ./cluster_load [seconds]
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
#include <vector>

using Clock = std::chrono::steady_clock;

constexpr int kProxies = 3, kRate = 80, kRetries = 3, kMoveTraffic = 10;
constexpr auto kTimeout = std::chrono::milliseconds(1000);

struct Attempt { int number; int proxy; };
struct Pending { long id; Clock::time_point deadline; };
struct Proxy { int fd = -1; std::string buffer; int limit = 0; };
struct Stats { int ok = 0, failed = 0, rejected = 0; };

int connect_to(int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(static_cast<uint16_t>(port));
    if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0) return fd;
    close(fd);
    return -1;
}

class Load {
public:
    Load() : proxies_(kProxies) {
        for (int i = 0; i < kProxies; ++i) proxies_[i].fd = connect_to(8001 + i);
    }

    void run(int seconds) {
        std::printf("%5s %5s %7s %9s   %s\n", "sec", "ok", "failed", "rejected", "limits A/B/C");
        const auto start = Clock::now();
        long created = 0;
        for (int second = 0; second < seconds;) {
            const auto now = Clock::now();
            while (start + std::chrono::microseconds(created * 1000000L / kRate) <= now) {
                send_attempt(0);
                ++created;
            }
            while (!timeouts_.empty() && timeouts_.front().deadline <= now) {
                const long id = timeouts_.front().id;
                timeouts_.pop_front();
                fail(id);
            }
            if (now >= start + std::chrono::seconds(second + 1)) {
                print_row(++second);
                if (second == kMoveTraffic) hot_ = 1;
            }
            read_replies();
        }
    }

private:
    // 8 of every 10 attempts go to the hot proxy, one to each of the others. If the
    // chosen proxy is down, the ones that are left take turns.
    int choose_proxy() {
        const int turn = static_cast<int>(turn_++ % 10);
        const int choice = turn < 8 ? hot_ : (hot_ + turn - 7) % kProxies;
        if (proxies_[choice].fd >= 0) return choice;
        for (int tries = 0; tries < kProxies; ++tries) {
            spare_turn_ = (spare_turn_ + 1) % kProxies;
            if (proxies_[spare_turn_].fd >= 0) return spare_turn_;
        }
        return -1;
    }

    void send_attempt(int number) {
        const int p = choose_proxy();
        if (p < 0) { ++s_.failed; return; }
        const long id = next_id_++;
        live_[id] = {number, p};
        timeouts_.push_back({id, Clock::now() + kTimeout});
        send_line(p, "REQ " + std::to_string(id) + "\n");
    }

    // Lines are tiny, so a partial write is not expected here. A dead proxy is
    // noticed in read_replies().
    void send_line(int p, const std::string& line) {
        if (write(proxies_[p].fd, line.data(), line.size()) < 0) return;
    }

    void fail(long id) {
        auto it = live_.find(id);
        if (it == live_.end()) return;  // answered, or already handled
        const int number = it->second.number;
        live_.erase(it);
        if (number < kRetries) send_attempt(number + 1);
        else ++s_.failed;
    }

    void read_replies() {
        std::vector<pollfd> fds;
        for (const Proxy& p : proxies_) fds.push_back({p.fd, POLLIN, 0});  // -1 is ignored
        if (poll(fds.data(), fds.size(), 2) <= 0) return;
        for (int i = 0; i < kProxies; ++i) {
            if (fds[i].revents == 0) continue;
            char chunk[4096];
            const ssize_t n = read(proxies_[i].fd, chunk, sizeof chunk);
            if (n <= 0) { lose_proxy(i); continue; }
            std::string& buffer = proxies_[i].buffer;
            buffer.append(chunk, static_cast<size_t>(n));
            size_t end;
            while ((end = buffer.find('\n')) != std::string::npos) {
                const std::string line = buffer.substr(0, end);
                buffer.erase(0, end + 1);
                on_line(i, line);
            }
        }
    }

    void on_line(int proxy, const std::string& line) {
        if (line.rfind("LIMIT ", 0) == 0) {
            proxies_[proxy].limit = std::atoi(line.c_str() + 6);
        } else if (line.rfind("OK ", 0) == 0) {
            if (live_.erase(std::atol(line.c_str() + 3))) ++s_.ok;
        } else {  // "NO <id>"
            ++s_.rejected;
            fail(std::atol(line.c_str() + 3));
        }
    }

    // The proxy crashed: everything it was holding for us has failed.
    void lose_proxy(int i) {
        close(proxies_[i].fd);
        proxies_[i] = Proxy{};
        std::vector<long> lost;
        for (const auto& entry : live_) if (entry.second.proxy == i) lost.push_back(entry.first);
        for (long id : lost) fail(id);
    }

    void print_row(int second) {
        std::printf("%5d %5d %7d %9d   ", second, s_.ok, s_.failed, s_.rejected);
        for (int i = 0; i < kProxies; ++i) {
            if (i) std::printf(" / ");
            if (proxies_[i].fd < 0) std::printf("-");
            else std::printf("%d", proxies_[i].limit);
        }
        std::printf("\n");
        std::fflush(stdout);
        s_ = Stats{};
        for (int i = 0; i < kProxies; ++i) if (proxies_[i].fd >= 0) send_line(i, "STATUS\n");
    }

    std::vector<Proxy> proxies_;
    std::unordered_map<long, Attempt> live_;
    std::deque<Pending> timeouts_;
    Stats s_;
    long next_id_ = 0, turn_ = 0;
    int hot_ = 0, spare_turn_ = 0;
};

int main(int argc, char** argv) {
    std::signal(SIGPIPE, SIG_IGN);
    Load().run(argc > 1 ? std::atoi(argv[1]) : 50);
}
