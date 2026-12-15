// clang++ -std=c++17 code/client/tests/test_hudtimer.cpp -o /tmp/hudtimer && /tmp/hudtimer
#include "../cl_hudtimer.h"
#include <cassert>
#include <climits>
#include <initializer_list>

int main()
{
    for (int period : {8, 10, 20, 40}) {
        HudTimer print;
        print.Start(0, 4000);
        for (int t = 1; t <= 4000; ++t) {
            // Command-only updates at 100 Hz leave the client clock running.
            if (t % period == 0) assert(print.Remaining(t) == 4000 - t);
        }
        assert(!print.Remaining(4001));
    }

    HudTimer print, subtitle;
    print.Start(0, 4000);
    assert(print.Remaining(10, 10) == 4000); // first stock draw
    assert(print.Remaining(17, 7) == 3990);
    assert(print.Remaining(60, 10) == 3950); // intervening command-only ticks
    assert(print.Remaining(60, 10) == 3950); // same frame drawn twice
    assert(!print.Remaining(4010, 10));
    print.Start(1010, 4000); // received between draws
    subtitle.Start(1040, 6500);
    assert(print.Remaining(1040) == 3970 && subtitle.Remaining(1040) == 6500);
    assert(print.Remaining(1040) == 3970); // repeated screen update
    assert(!print.Remaining(5040) && subtitle.Remaining(5040) == 2500); // menu covered
    subtitle.Start(5040, 4000);
    assert(subtitle.Remaining(5040) == 4000);
    assert(!subtitle.Remaining(0)); // client clock reset
    print.Start(UINT_MAX - 9, 4000);
    assert(print.Remaining(10) == 3980);
    print = {};
    assert(!print.Remaining(10));
}
