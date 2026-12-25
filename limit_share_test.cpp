// limit_share_test.cpp - quick checks for limit_share.h.
#include "limit_share.h"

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
    const LimitShare::Time start = LimitShare::Clock::now();
    auto at = [start](int s) { return start + std::chrono::seconds(s); };

    LimitShare a(12, 3, at(0)), b(12, 3, at(0));
    check("starts with an equal share", a.limit(), 4);

    a.on_update(128, 160, 3, at(2));  // 80% of the traffic
    b.on_update(16, 160, 3, at(2));   // 10%
    check("busy proxy gets a bigger share", a.limit(), 8);
    check("quiet proxy gets a smaller share", b.limit(), 1);

    b.on_update(0, 160, 3, at(2));
    check("a proxy with no traffic keeps at least 1", b.limit(), 1);

    a.on_miss(at(3));
    check("one missed check changes nothing", a.limit(), 8);
    a.on_miss(at(4));
    check("two missed checks change nothing", a.limit(), 8);
    a.on_miss(at(5));
    check("three missed checks: back to an equal share", a.limit(), 4);

    a.on_update(128, 160, 3, at(10));
    check("counter is back: follows traffic again", a.limit(), 8);
    a.on_update(0, 0, 3, at(12));
    check("no traffic at all: equal share, no crash", a.limit(), 4);

    LimitShare all(12, 3, at(0)), none(12, 3, at(0));
    all.on_update(160, 160, 3, at(2));
    none.on_update(0, 160, 3, at(2));
    check("all traffic to one proxy: it gets 10", all.limit(), 10);
    check("all traffic to one proxy: the others get 1", none.limit(), 1);

    LimitShare left(12, 3, at(0));
    left.on_update(80, 160, 2, at(2));
    check("one proxy gone: two split the total", left.limit(), 6);

    int highest = 0;  // try every way to split 100 requests between three proxies
    for (int x = 0; x <= 100; ++x) {
        for (int y = 0; x + y <= 100; ++y) {
            int sum = 0;
            for (int arrivals : {x, y, 100 - x - y}) {
                LimitShare p(12, 3, at(0));
                p.on_update(arrivals, 100, 3, at(2));
                sum += p.limit();
            }
            highest = std::max(highest, sum);
        }
    }
    check("the total never goes above 12, for any split", highest, 12);

    if (failures) std::printf("\n%d check(s) failing\n", failures);
    else std::printf("\nAll checks pass\n");
    return failures ? 1 : 0;
}
