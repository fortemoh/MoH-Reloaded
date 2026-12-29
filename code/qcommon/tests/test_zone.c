// Minimal zone allocator for standalone command buffer tests.
#include "q_shared.h"
#include "qcommon.h"

char *CopyString(const char *in)
{
    return strdup(in);
}

#ifdef ZONE_DEBUG
void *Z_TagMallocDebug(int size, int tag, const char *label, const char *file, int line)
#else
void *Z_TagMalloc(int size, int tag)
#endif
{
    return calloc(1, (size_t)size);
}

void Z_Free(void *ptr)
{
    free(ptr);
}
