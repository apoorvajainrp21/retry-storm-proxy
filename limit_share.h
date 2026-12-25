// limit_share.h - decides one proxy's share of the total limit.
//
// Every second the proxy calls on_update() if it could read the shared counter,
// or on_miss() if it could not. One thread calls this, so there is no lock.
#pragma once

#include <algorithm>
#include <chrono>

class LimitShare {
public:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;

    static constexpr std::chrono::seconds kMaxAge{3};  // three missed checks

    // total_limit should be at least num_proxies, so that everyone can have 1 slot.
    LimitShare(int total_limit, int num_proxies, Time now = Clock::now())
        : total_limit_(total_limit),
          equal_share_(std::max(1, total_limit / num_proxies)),
          limit_(equal_share_),
          last_update_(now) {}

    // The counter answered: take a share that matches our share of the traffic.
    // live_proxies leaves out proxies that have stopped reporting.
    void on_update(int my_arrivals, int total_arrivals, int live_proxies,
                   Time now = Clock::now()) {
        last_update_ = now;
        if (total_arrivals == 0) {
            limit_ = std::max(1, total_limit_ / live_proxies);  // no traffic: we cannot know who gets busy next
        } else {
            // Everyone gets 1 slot first; only the rest is split by traffic. Rounding
            // down means the limits can never add up to more than the total.
            const int spare = std::max(0, total_limit_ - live_proxies);
            limit_ = 1 + spare * my_arrivals / total_arrivals;
        }
    }

    // The counter did not answer: keep the old limit until it is too old to trust.
    void on_miss(Time now = Clock::now()) {
        if (now - last_update_ >= kMaxAge) limit_ = equal_share_;
    }

    int limit() const { return limit_; }

private:
    const int total_limit_;
    const int equal_share_;
    int limit_;
    Time last_update_;
};
