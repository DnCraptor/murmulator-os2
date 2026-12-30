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
    if (c->pid) {
        pids->p[c->pid] = 0;
        if (c->pid > 1) {
            for (size_t i = 0; i < pids->size; ++i) {
                cmd_ctx_t* c2 = (cmd_ctx_t*)pids->p[i];
                if (!c2) continue;
                if (c2->ppid == c->pid) {
                    c2->parent_task = 0; // like old "detached" style
                    c2->ppid = 1; // assign to init proc
                }
            }
        }
    }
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
