// retry_budget.h - limits how much extra traffic a client's retries can add.
//
// One jar of tokens per client, shared by all of its requests. The client runs on
// one thread, so there is no lock here.
#pragma once

#include <algorithm>

class RetryBudget {
public:
    // percent = 10 means at most 1 retry for every 10 new requests.
    explicit RetryBudget(double percent) : earn_(percent / 100.0) {}

    // Every new request earns part of a retry.
    void on_new_request() { tokens_ = std::min(kMaxTokens, tokens_ + earn_); }

    // Call when a request fails. True: retry. False: give up and report the error.
    bool try_spend() {
        if (tokens_ < 1.0) return false;
        tokens_ -= 1.0;
        return true;
    }

private:
    static constexpr double kMaxTokens = 10.0;  // a quiet hour cannot save up a storm
    const double earn_;
    double tokens_ = 0.0;
};
