#pragma once

// Time a message from its creation in cls.realtime. Command-only ticks advance
// this clock too. Extra screen updates at the same time cost nothing.
class HudTimer
{
    unsigned started = 0;
    float    life = 0;

public:
    void Start(unsigned now, float msec)
    {
        started = now;
        life = msec;
    }

    float Life() const { return life; }

    // Prints arrive in the event loop before CL_Frame advances realtime.
    // Sample their alpha at tick start, as before the draw's old decrement.
    // Subtitles are first observed during the draw, so use the current time.
    float Remaining(unsigned now, unsigned currentTick = 0)
    {
        const unsigned age = now - started;
        const unsigned elapsed = age > currentTick ? age - currentTick : 0;
        if (elapsed >= life) {
            life = 0;
            return 0;
        }
        return life - elapsed;
    }
};
