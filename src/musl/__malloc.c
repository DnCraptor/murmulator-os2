#include "internal/stdio_impl.h"
#include "internal/__stdlib.h"
#include "FreeRTOS.h"
#include "task.h"
#include "cmd.h"

void* __new_ctx(void) {
    cmd_ctx_t* res = (cmd_ctx_t*)pvPortCalloc(1, sizeof(cmd_ctx_t));
    if (!res) return NULL;
    res->own_allocs = true;
    res->umask = 022;
    return res;
}

/// TODO: __delete_ctx

void __free_ctx(void* ctx) {
    if (!ctx)
        return;
    cmd_ctx_t* c = (cmd_ctx_t*)ctx;
    __stdio_free(c);
    vPortFreeOwned(c);
    c->own_allocs = false;
    if (c->pid) pids->p[c->pid] = 0; // its children are released by finish_process()
}

// The owner is marked in the header of the block, so it may be freed (or resized) by the kernel or by any other task also
static void* own(void* p) {
    cmd_ctx_t* ctx = p ? get_cmd_ctx() : 0;
    if (ctx && ctx->own_allocs) vPortSetOwner(p, ctx);
    return p;
}

void* __malloc(size_t sz) {
    return own(pvPortMalloc(sz));
}

void* __calloc(size_t n, size_t sz) {
    return own(pvPortCalloc(n, sz));
}

void* __realloc(void* p, size_t sz) {
    return own(pvPortRealloc(p, sz));
}

void __free(void* p) {
    vPortFree(p);
}

char* __copy_str(const char* s) {
    char* res = (char*)__malloc(strlen(s) + 1);
    strcpy(res, s);
    return res;
}
