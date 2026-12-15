// Probe the real Unix scan with intercepted connect calls. No service needed.
#include <assert.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int attempts, success;
static int probe(int fd, const struct sockaddr *address, socklen_t length)
{
    const char *path = ((const struct sockaddr_un *)address)->sun_path;
    char expected[104];
    snprintf(expected, sizeof(expected), "%s/discord-ipc-%d", attempts < 10 ? "/fixture" : "/tmp", attempts % 10);
    assert(!strcmp(path, expected));
    assert(fcntl(fd, F_GETFL) & O_NONBLOCK);
    return ++attempts == success ? 0 : -1;
}

#define connect probe
#include "../../code/client/cl_discord.c"

int main(void)
{
    setenv("XDG_RUNTIME_DIR", "/fixture", 1);
    setenv("TMPDIR", "/fixture/", 1);
    setenv("TMP", "/tmp/", 1);
    unsetenv("TEMP");

    for (int i = 1; i <= 5; ++i) {
        assert(!Discord_Open());
        assert(attempts == i * 4);
        assert(discord.nextPath == attempts % 20);
    }

    attempts = 0;
    success = 7;
    assert(!Discord_Open());
    assert(Discord_Open());
    assert(attempts == 7 && !discord.nextPath);
    Discord_CloseHandle();
    puts("Discord: nonblocking, deduplicated, four attempts per call, absent and present passed");
}
