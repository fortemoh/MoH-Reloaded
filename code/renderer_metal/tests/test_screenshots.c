// SPDX-License-Identifier: GPL-2.0-or-later
#include "../tr_init.c"
#include "../tr_cmds.c"
#include <assert.h>

refimport_t ri;
void QDECL Com_Error(int level, const char *error, ...) { abort(); }

static backEndData_t data;
backEndData_t *backEndData = &data;

int main(void)
{
    char name[] = "first.tga";
    R_TakeScreenshot(0, 0, 16, 16, name, qfalse);
    strcpy(name, "next.jpg");
    R_TakeScreenshot(0, 0, 16, 16, name, qtrue);
    screenshotCommand_t *first = (void *)data.commands.cmds;
    screenshotCommand_t *next = PADP(first + 1, sizeof(void *));
    assert(first->commandId == RC_SCREENSHOT && next->commandId == RC_SCREENSHOT);
    assert(!strcmp(first->fileName, "first.tga") && !first->jpeg);
    assert(!strcmp(next->fileName, "next.jpg") && next->jpeg);
    assert(data.commands.used == 2 * PAD(sizeof(*first), sizeof(void *)));
    puts("Queued screenshot names and command alignment passed");
}
