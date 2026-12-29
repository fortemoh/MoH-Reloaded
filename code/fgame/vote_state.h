#pragma once

#include "g_public.h"

// A kick vote belongs to the connection occupying the slot when voting began.
// Both disconnect and a new connection invalidate it, including during the delay.
struct VoteState {
    int startTime = 0;
    int executeTime = 0;
    int kickClient = -1;

    bool Pending() const { return startTime || executeTime; }

    bool CancelForClient(int slot)
    {
        if (slot != kickClient || !Pending()) {
            return false;
        }
        *this = {};
        return true;
    }

    void Schedule(int now)
    {
        startTime = 0;
        executeTime = now + 3000;
    }

    bool Due(int now) const { return executeTime && executeTime < now; }

    void Execute(const game_import_t& engine, const char *command)
    {
        if (!Pending()) {
            return;
        }

        // Dropping a client can re-enter the game. Consume the vote first and
        // never leave a slot number in the command queue for a later occupant.
        const int slot = kickClient;
        *this = {};
        if (slot >= 0) {
            engine.KickClientForReason(slot, nullptr);
        } else {
            engine.SendConsoleCommand(command);
        }
    }
};
