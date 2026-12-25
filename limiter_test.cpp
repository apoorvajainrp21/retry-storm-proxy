// limiter_test.cpp - quick checks for limiter.h. Times are passed in, so no waiting.
#include "limiter.h"

#include <cstdio>

int failures = 0;

void check(const char* what, int got, int want) {
    bool pass = got == want;
    if (!pass) ++failures;
    std::printf("%s  %s", pass ? "PASS" : "FAIL", what);
    if (!pass) std::printf("  (got %d, want %d)", got, want);
    std::printf("\n");
}

int main() {
    const Limiter::Time start = Limiter::Clock::now();
    auto at = [start](int ms) { return start + Limiter::Millis(ms); };

    {
        Limiter l(2);
        check("1. first request is allowed", l.try_acquire(at(0)).has_value(), true);
        check("1. second request is allowed", l.try_acquire(at(0)).has_value(), true);
        check("1. third request is rejected", l.try_acquire(at(0)).has_value(), false);
        check("1. a rejected request takes no slot", l.in_flight(), 2);
    }
    {
        Limiter l(80);
        l.try_acquire(at(0));
        l.release(at(0), at(900));
        check("2. slow reply halves the limit", l.limit(), 40);
        check("2. the slot is freed", l.in_flight(), 0);
    }
    {
        Limiter l(1);
        l.try_acquire(at(0));
        l.release(at(0), at(900));
        check("2. limit never drops below 1", l.limit(), 1);
    }
    {
        Limiter l(2);
        l.try_acquire(at(0));
        l.try_acquire(at(0));
        l.release(at(0), at(100));
        check("2. fast reply with all slots in use raises the limit", l.limit(), 3);
    }
    {
        Limiter l(10);
        l.try_acquire(at(0));
        l.release(at(0), at(100));
        check("2. fast reply with spare slots leaves the limit alone", l.limit(), 10);
    }
    {
        Limiter l(Limiter::kMaxLimit);
        for (int i = 0; i < Limiter::kMaxLimit; ++i) l.try_acquire(at(0));
        l.release(at(0), at(100));
        check("2. limit never rises above the maximum", l.limit(), Limiter::kMaxLimit);
    }
    {
        Limiter l(80);
        l.try_acquire(at(0));
        l.try_acquire(at(10));
        l.release(at(0), at(900));
        l.release(at(10), at(910));
        check("3. slow replies sent before the cut are ignored", l.limit(), 40);
        l.try_acquire(at(1000));
        l.release(at(1000), at(1900));
        check("3. a slow reply sent after the cut halves it again", l.limit(), 20);
    }
    {
        Limiter l(80);
        l.try_acquire(at(0));
        l.try_acquire(at(400));
        check("4. a young unanswered request changes nothing", l.limit(), 80);
        l.try_acquire(at(600));
        check("4. an old unanswered request halves the limit", l.limit(), 40);
        l.try_acquire(at(700));
        check("4. the same old request is only counted once", l.limit(), 40);
    }
    if (failures) std::printf("\n%d check(s) failing\n", failures);
    else std::printf("\nAll checks pass\n");
    return failures ? 1 : 0;
}
