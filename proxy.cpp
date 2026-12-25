// proxy.cpp - sits between clients and the server and limits requests in progress.
//
//   client --> proxy (port 8000) --> server (port 9000)
//
// usage: ./proxy                                       one proxy, adaptive limit
//        ./proxy <port> <name> <total> <num_proxies>   shares <total> with others
//
// "REQ <id>" is forwarded if the limiter allows it; otherwise the client gets
// "NO <id>" at once (our version of HTTP 503). Other lines pass straight through.
// The interesting decisions are in limiter.h and limit_share.h.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

#include "limit_share.h"
#include "limiter.h"

using Clock = Limiter::Clock;

constexpr int kServerPort = 9000;
constexpr int kCounterPort = 9100;
constexpr int kInitialLimit = 80;
constexpr auto kReportEvery = std::chrono::seconds(1);

std::atomic<int> g_arrivals{0};  // requests received since the last report

sockaddr_in local_address(int port) {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(static_cast<uint16_t>(port));
    return addr;
}

bool send_all(int fd, const std::string& data) {
    size_t sent = 0;
    while (sent < data.size()) {
        ssize_t n = write(fd, data.data() + sent, data.size() - sent);
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

// Calls on_line for each complete line until the other side closes.
template <typename Handler>
void read_lines(int fd, Handler on_line) {
    std::string buffer;
    char chunk[4096];
    ssize_t n;
    while ((n = read(fd, chunk, sizeof chunk)) > 0) {
        buffer.append(chunk, static_cast<size_t>(n));
        size_t end;
        while ((end = buffer.find('\n')) != std::string::npos) {
            on_line(buffer.substr(0, end));
            buffer.erase(0, end + 1);
        }
    }
}

// One client, with its own connection to the server.
class Session {
public:
    Session(int client, int server, Limiter& limiter)
        : client_(client), server_(server), limiter_(limiter) {}

    void run() {
        std::thread replies([this] {
            read_lines(server_, [this](const std::string& line) { on_reply(line); });
            shutdown(client_, SHUT_RDWR);
        });
        read_lines(client_, [this](const std::string& line) { on_request(line); });
        shutdown(server_, SHUT_WR);  // no more requests; still collect the replies
        replies.join();

        // The server died with requests unanswered: free their slots.
        for (const auto& entry : started_) limiter_.release(entry.second);
        close(client_);
        close(server_);
    }

private:
    void send_client(const std::string& line) {
        std::lock_guard<std::mutex> lock(client_mutex_);  // two threads write here
        send_all(client_, line + "\n");
    }

    void on_request(const std::string& line) {
        if (line == "STATUS") {
            send_client("LIMIT " + std::to_string(limiter_.limit()));
            return;
        }
        if (line.rfind("REQ ", 0) != 0) {
            send_all(server_, line + "\n");
            return;
        }
        ++g_arrivals;  // count arrivals, including those we reject
        const std::string id = line.substr(4);
        const auto sent_at = limiter_.try_acquire();
        if (!sent_at) {
            send_client("NO " + id);
            return;
        }
        {
            std::lock_guard<std::mutex> lock(started_mutex_);
            started_[id] = *sent_at;
        }
        send_all(server_, line + "\n");
    }

    void on_reply(const std::string& line) {  // "OK <id>"
        if (line.size() < 4) return;
        Clock::time_point start;
        {
            std::lock_guard<std::mutex> lock(started_mutex_);
            auto it = started_.find(line.substr(3));
            if (it == started_.end()) return;
            start = it->second;
            started_.erase(it);
        }
        limiter_.release(start);
        send_client(line);
    }

    const int client_;
    const int server_;
    Limiter& limiter_;
    std::mutex client_mutex_;
    std::mutex started_mutex_;
    std::unordered_map<std::string, Clock::time_point> started_;
};

void serve(int client, Limiter& limiter) {
    int server = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr = local_address(kServerPort);
    if (connect(server, reinterpret_cast<sockaddr*>(&addr), sizeof addr) < 0) {
        std::perror("cannot reach the server");
        close(server);
        close(client);
        return;
    }
    Session(client, server, limiter).run();
}

// Sends "REPORT <name> <arrivals>" and reads back "TOTAL <arrivals> <live proxies>".
// Returns false if the counter does not answer within a second.
bool ask_counter(const std::string& name, int arrivals, int& total, int& live) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    timeval timeout{1, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
    sockaddr_in addr = local_address(kCounterPort);
    bool ok = connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0 &&
              send_all(fd, "REPORT " + name + " " + std::to_string(arrivals) + "\n");
    std::string reply;
    char c;
    while (ok && (ok = read(fd, &c, 1) == 1) && c != '\n') reply += c;
    close(fd);
    return ok && std::sscanf(reply.c_str(), "TOTAL %d %d", &total, &live) == 2 && live > 0;
}

// Every second: report our traffic and update our part of the shared limit.
void share_limit(std::string name, int total_limit, int num_proxies, Limiter& limiter) {
    LimitShare share(total_limit, num_proxies);
    limiter.set_cap(share.limit());
    for (;;) {
        std::this_thread::sleep_for(kReportEvery);
        const int mine = g_arrivals.exchange(0);
        int total = 0, live = 0;
        if (ask_counter(name, mine, total, live)) share.on_update(mine, total, live);
        else share.on_miss();
        limiter.set_cap(share.limit());
    }
}

int main(int argc, char** argv) {
    const int port = argc > 1 ? std::atoi(argv[1]) : 8000;
    std::signal(SIGPIPE, SIG_IGN);
    int listener = socket(AF_INET, SOCK_STREAM, 0);
    int yes = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    sockaddr_in addr = local_address(port);
    if (bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof addr) < 0 ||
        listen(listener, 16) < 0) {
        std::perror("cannot listen");
        return 1;
    }

    Limiter limiter(kInitialLimit);
    if (argc > 4) {
        std::thread(share_limit, std::string(argv[2]), std::atoi(argv[3]),
                    std::atoi(argv[4]), std::ref(limiter)).detach();
    }
    std::thread([&limiter] {  // log the limiter once a second
        for (int second = 0;; ++second) {
            std::printf("%4d  limit=%d in_progress=%d\n", second, limiter.limit(),
                        limiter.in_flight());
            std::fflush(stdout);
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
    }).detach();

    for (;;) {
        int client = accept(listener, nullptr, nullptr);
        if (client >= 0) std::thread(serve, client, std::ref(limiter)).detach();
    }
}
