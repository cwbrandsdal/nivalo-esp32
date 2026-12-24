// The saved Wi-Fi's tries in an outage (NivaloOutageRetry.h, #185), at the defaults: a try every 30 s while nobody is
// on the setup Wi-Fi; while somebody is, after a wait from the end of the last try that starts at 30 s and doubles
// with each try up to 5 minutes, as before; somebody who comes or goes in between changes the next try at once.

#include "NivaloOutageRetry.h"

#include <cstdio>
#include <vector>

namespace
{
int failures = 0;

void check(bool condition, const char *what)
{
    if (condition) return;
    std::fprintf(stderr, "%s\n", what);
    ++failures;
}

const uint32_t EveryMs = 30000U;
const uint32_t MaximumMs = 300000U;
const uint32_t WindowMs = 20000U;

struct Run
{
    std::vector<uint32_t> tries;
    std::vector<uint32_t> failed;
};

// A pass every 100 ms from `from` up to `to`; someoneOnSetup(now) says who is on the setup Wi-Fi then. No try connects.
template <typename Someone> uint32_t passes(NivaloOutageRetry &retry, Run &run, uint32_t from, uint32_t to, Someone someone)
{
    for (uint32_t now = from; now < to; now += 100U)
    {
        const NivaloOutageRetry::Step step = retry.next(now, someone(now));
        if (step == NivaloOutageRetry::TRY) run.tries.push_back(now);
        if (step == NivaloOutageRetry::TRY_FAILED) run.failed.push_back(now);
    }
    return to;
}

bool nobody(uint32_t) { return false; }
bool somebody(uint32_t) { return true; }
} // namespace

int main()
{
    {
        // Nobody on the setup Wi-Fi: a try 30 s after the outage starts, then one every 30 s, each with its 20 s window.
        NivaloOutageRetry retry;
        Run run;
        retry.open(20000U, EveryMs, MaximumMs, WindowMs);
        passes(retry, run, 20000U, 620000U, nobody);
        bool every30 = run.tries.size() == 19U && run.failed.size() == run.tries.size();
        for (size_t i = 0; every30 && i < run.tries.size(); ++i)
            every30 = run.tries[i] == 50000U + 30000U * (uint32_t)i && run.failed[i] == run.tries[i] + WindowMs;
        check(every30, "nobody on the setup Wi-Fi: the tries don't come every 30 s");
    }
    {
        // Somebody on it from the start: the waits as before, 30, 60, 120, 240 and then 300 s after each try's end.
        NivaloOutageRetry retry;
        Run run;
        retry.open(20000U, EveryMs, MaximumMs, WindowMs);
        passes(retry, run, 20000U, 1200000U, somebody);
        const uint32_t expected[] = {50000U, 130000U, 270000U, 530000U, 850000U, 1170000U};
        bool grown = run.tries.size() == 6U;
        for (size_t i = 0; grown && i < 6U; ++i) grown = run.tries[i] == expected[i];
        check(grown, "somebody on the setup Wi-Fi: the waits don't grow as before");
        check(retry.waitMs() == MaximumMs, "the wait doesn't stop at 5 minutes");
    }
    {
        // Somebody comes during a wait: the next try waits from the end of the last one. They leave during the long
        // wait: the next try goes at once, 30 s since the last one began being long past.
        NivaloOutageRetry retry;
        Run run;
        retry.open(0U, EveryMs, MaximumMs, WindowMs);
        // Nobody: tries at 30, 60, 90 and 120 s; the wait has grown to 300 s by then (its fourth doubling).
        uint32_t now = passes(retry, run, 0U, 145000U, nobody);
        check(run.tries.size() == 4U && run.tries.back() == 120000U && run.failed.back() == 140000U,
              "the tries before somebody came aren't every 30 s");
        // Somebody comes at 145 s, before the try due at 150 s: none until 300 s after the last one ended.
        now = passes(retry, run, now, 400000U, somebody);
        check(run.tries.size() == 4U, "a try went while somebody had just come to the setup Wi-Fi");
        // They leave at 400 s: a try at once.
        now = passes(retry, run, now, 400200U, nobody);
        check(run.tries.size() == 5U && run.tries.back() == 400000U, "no try at once when somebody left the setup Wi-Fi");
        // Somebody comes back during that try's window and stays: the next 300 s after its end.
        now = passes(retry, run, now, 800000U, somebody);
        check(run.tries.size() == 6U && run.tries.back() == run.failed[4] + MaximumMs,
              "the try after somebody came back doesn't wait from the end of the last");
    }
    {
        // Connected again in between: the next outage starts from 30 s, and an outage right after another without a
        // connection waits longer (an earlier outage's wait goes on growing).
        NivaloOutageRetry retry;
        Run run;
        retry.open(0U, EveryMs, MaximumMs, WindowMs);
        uint32_t now = passes(retry, run, 0U, 100000U, somebody);
        retry.back();
        retry.open(now, EveryMs, MaximumMs, WindowMs);
        check(retry.waitMs() == EveryMs, "a new outage after a connection doesn't start from 30 s");
        retry.open(now, EveryMs, MaximumMs, WindowMs);
        check(retry.waitMs() == 2U * EveryMs, "an outage right after another doesn't wait longer");
    }
    return failures == 0 ? 0 : 1;
}
