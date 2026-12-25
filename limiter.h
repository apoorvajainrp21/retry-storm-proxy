// limiter.h - decides how many requests may be in progress at once.
//
// The proxy calls try_acquire() when a request arrives and release() when its
// reply comes back. Many threads call these at the same time.
#pragma once

#include <algorithm>
#include <chrono>
#include <mutex>
#include <optional>
#include <set>

class Limiter {
public:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;
    using Millis = std::chrono::milliseconds;

    static constexpr int kMinLimit = 1;     // never 0, or we could never recover
    static constexpr int kMaxLimit = 200;
    static constexpr Millis kTarget{500};   // waiting longer than this means trouble

    explicit Limiter(int initial_limit) : limit_(initial_limit) {}

    // If a slot is free, takes it and returns the send time, which the caller must
    // hand back to release(). Otherwise returns nothing: reject the request.
    std::optional<Time> try_acquire(Time now = Clock::now()) {
        std::lock_guard<std::mutex> lock(mutex_);

        // Do not wait for a reply: an old unanswered request already means trouble.
        if (!waiting_.empty()) {
            const Time oldest = *waiting_.begin();
            if (now - oldest > kTarget) cut(oldest, now);
        }

        if (count() >= limit_) return std::nullopt;
        waiting_.insert(now);
        return now;
    }

    // Called once for every request that try_acquire() let through.
    void release(Time sent_at, Time now = Clock::now()) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (now - sent_at > kTarget) {
            cut(sent_at, now);                          // slow: back off quickly
        } else if (count() >= limit_) {
            limit_ = std::min(cap_, limit_ + 1);   // fast and full: try one more
        }
        waiting_.erase(waiting_.find(sent_at));  // last: the check above needs the count
    }

    // The most this proxy may allow, set from the shared limit. The adaptive rules
    // still work below it.
    void set_cap(int cap) {
        std::lock_guard<std::mutex> lock(mutex_);
        cap_ = std::max(kMinLimit, cap);
        limit_ = std::min(limit_, cap_);
    }

    int limit() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return limit_;
    }
    int in_flight() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return count();
    }

private:
    // Halves the limit, unless the slow request was sent before the last cut. In that
    // case it is old news and we have already reacted.
    void cut(Time sent_at, Time now) {
        if (sent_at <= last_cut_) return;
        limit_ = std::max(kMinLimit, limit_ / 2);
        last_cut_ = now;
    }

    int count() const { return static_cast<int>(waiting_.size()); }

    mutable std::mutex mutex_;
    int limit_;
    int cap_ = kMaxLimit;
    std::multiset<Time> waiting_;      // send times of unanswered requests, oldest first
    Time last_cut_ = Time::min();      // no cut yet
};
