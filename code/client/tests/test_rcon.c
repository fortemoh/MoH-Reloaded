#include "../../qcommon/q_shared.h"
#include "../../qcommon/qcommon.h"
#include "../cl_rcon.h"

#define CHECK(test) do { if (!(test)) { fprintf(stderr, "Failed: %s\n", #test); return 1; } } while (0)

qboolean NET_CompareAdr(netadr_t a, netadr_t b)
{
    return a.type == b.type && !memcmp(a.ip, b.ip, sizeof(a.ip)) && a.port == b.port;
}

int main(void)
{
    rconRequest_t request = {0};
    netadr_t server = {0};
    server.type = NA_IP;
    server.ip[0] = 127;
    server.ip[3] = 1;
    server.port = 12203;
    CHECK(!CL_IsRconReply(&request, server, 0));

    request.address = server;
    request.sentAt = 100;
    CHECK(CL_IsRconReply(&request, server, 110));
    CHECK(CL_IsRconReply(&request, server, 5099));
    CHECK(!CL_IsRconReply(&request, server, 5100));
    netadr_t other = server;
    other.port++;
    CHECK(!CL_IsRconReply(&request, other, 110));
    other = server;
    other.ip[3]++;
    CHECK(!CL_IsRconReply(&request, other, 110));

    request.sentAt = (unsigned)-100;
    CHECK(CL_IsRconReply(&request, server, 20));
    CHECK(!CL_IsRconReply(&request, server, 4900));
    return 0;
}
