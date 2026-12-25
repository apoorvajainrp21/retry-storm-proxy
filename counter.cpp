// counter.cpp - the shared counter. Proxies report here every second.
//
//   proxy -> counter   REPORT <name> <arrivals>
//   counter -> proxy   TOTAL <arrivals of all live proxies> <number of live proxies>
//
// A report doubles as a sign of life: a proxy that is silent for 3 seconds is left out.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <chrono>
#include <csignal>
#include <cstdio>
#include <map>
#include <string>

using Clock = std::chrono::steady_clock;

constexpr int kPort = 9100;
constexpr auto kMaxSilence = std::chrono::seconds(3);

struct Report { int arrivals; Clock::time_point when; };

int main() {
    std::signal(SIGPIPE, SIG_IGN);
    int listener = socket(AF_INET, SOCK_STREAM, 0);
    int yes = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(kPort);
    if (bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof addr) < 0 ||
        listen(listener, 16) < 0) {
        std::perror("cannot listen");
        return 1;
    }

    std::map<std::string, Report> reports;
    for (;;) {  // one short request at a time is plenty for a few proxies
        int fd = accept(listener, nullptr, nullptr);
        if (fd < 0) continue;
        timeval timeout{1, 0};  // do not let one stuck proxy block the others
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);

        std::string line;
        char c;
        while (line.size() < 200 && read(fd, &c, 1) == 1 && c != '\n') line += c;

        char name[32];
        int arrivals = 0;
        if (std::sscanf(line.c_str(), "REPORT %31s %d", name, &arrivals) == 2) {
            const auto now = Clock::now();
            reports[name] = {arrivals, now};
            int total = 0;
            for (auto it = reports.begin(); it != reports.end();) {
                if (now - it->second.when >= kMaxSilence) {
                    std::printf("%s is silent: leaving it out\n", it->first.c_str());
                    std::fflush(stdout);
                    it = reports.erase(it);
                } else {
                    total += it->second.arrivals;
                    ++it;
                }
            }
            std::string reply = "TOTAL " + std::to_string(total) + " " +
                                std::to_string(reports.size()) + "\n";
            if (write(fd, reply.data(), reply.size()) < 0) std::perror("reply failed");
        }
        close(fd);
    }
}
