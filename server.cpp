// server.cpp - a service with a fixed capacity and an unbounded queue.
//
// Capacity = 10 workers x 100 ms per request = 100 requests/second.
// Protocol (one command per line):
//   client -> server   REQ <id>     do some work, then reply "OK <id>"
//   client -> server   DELAY <ms>   change the work time (injects the fault)
//   server -> client   OK <id>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>

constexpr int kWorkers = 10;
std::atomic<int> g_work_ms{100};

// One client connection. The socket closes when the last job using it is done.
struct Connection {
    explicit Connection(int f) : fd(f) {}
    ~Connection() { close(fd); }
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    void send_line(const std::string& line) {
        std::lock_guard<std::mutex> lock(write_mutex);
        size_t sent = 0;
        while (sent < line.size()) {
            ssize_t n = write(fd, line.data() + sent, line.size() - sent);
            if (n <= 0) return;  // client has gone away
            sent += static_cast<size_t>(n);
        }
    }

    const int fd;
    std::mutex write_mutex;
};

struct Job {
    std::shared_ptr<Connection> conn;
    std::string id;
};

// Unbounded on purpose: this is one of the design flaws we will fix later.
class JobQueue {
public:
    void push(Job job) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            jobs_.push(std::move(job));
        }
        ready_.notify_one();
    }
    Job pop() {
        std::unique_lock<std::mutex> lock(mutex_);
        ready_.wait(lock, [this] { return !jobs_.empty(); });
        Job job = std::move(jobs_.front());
        jobs_.pop();
        return job;
    }

private:
    std::mutex mutex_;
    std::condition_variable ready_;
    std::queue<Job> jobs_;
};

void worker(JobQueue& queue) {
    for (;;) {
        Job job = queue.pop();
        std::this_thread::sleep_for(std::chrono::milliseconds(g_work_ms.load()));
        // The server cannot tell whether the client already gave up.
        job.conn->send_line("OK " + job.id + "\n");
    }
}

void handle_line(const std::string& line, const std::shared_ptr<Connection>& conn,
                 JobQueue& queue) {
    if (line.rfind("REQ ", 0) == 0) {
        queue.push({conn, line.substr(4)});
    } else if (line.rfind("DELAY ", 0) == 0) {
        int ms = std::atoi(line.c_str() + 6);
        if (ms > 0) g_work_ms = ms;
        std::printf("work time is now %d ms\n", g_work_ms.load());
        std::fflush(stdout);
    }
}

// TCP is a byte stream, so collect bytes until there is a complete line.
void read_client(std::shared_ptr<Connection> conn, JobQueue& queue) {
    std::string buffer;
    char chunk[4096];
    ssize_t n;
    while ((n = read(conn->fd, chunk, sizeof chunk)) > 0) {
        buffer.append(chunk, static_cast<size_t>(n));
        size_t end;
        while ((end = buffer.find('\n')) != std::string::npos) {
            handle_line(buffer.substr(0, end), conn, queue);
            buffer.erase(0, end + 1);
        }
    }
}

int main(int argc, char** argv) {
    const int port = argc > 1 ? std::atoi(argv[1]) : 9000;
    std::signal(SIGPIPE, SIG_IGN);

    int listener = socket(AF_INET, SOCK_STREAM, 0);
    int yes = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(static_cast<uint16_t>(port));
    if (bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof addr) < 0 ||
        listen(listener, 16) < 0) {
        std::perror("cannot listen");
        return 1;
    }

    JobQueue queue;
    std::vector<std::thread> workers;
    for (int i = 0; i < kWorkers; ++i) workers.emplace_back(worker, std::ref(queue));
    std::printf("server on port %d, capacity 100 req/s\n", port);
    std::fflush(stdout);

    for (;;) {
        int fd = accept(listener, nullptr, nullptr);
        if (fd < 0) continue;
        std::thread(read_client, std::make_shared<Connection>(fd), std::ref(queue)).detach();
    }
}
