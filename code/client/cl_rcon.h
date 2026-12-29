#pragma once

// A disconnected RCON command can produce several connectionless print packets.
typedef struct {
    netadr_t address;
    unsigned sentAt;
} rconRequest_t;

static inline qboolean CL_IsRconReply(const rconRequest_t *request, netadr_t from, unsigned now)
{
    if (request->address.type == NA_BAD || now - request->sentAt >= 5000u) {
        return qfalse;
    }
    return NET_CompareAdr(from, request->address);
}
