#include "../memtest.h"

#define SRAM_SIZE (16 << 10)
#define PSRAM_SIZE (1 << 20)

// Large blocks are allocated in Butter-PSRAM, when there is no place in SRAM
static int test_heap(uint32_t sz, bool sram) {
    void* buf = malloc(sz);
    uint32_t p = (uint32_t)buf;
    if (!buf || (p >= 0x20000000) != sram) {
        printf("No memory\n");
        free(buf);
        return NO_MEMORY;
    }
    printf("%s: %dK at %Xh\n", sram ? "SRAM" : "Butter-PSRAM", sz >> 10, p);
    int res = test_direct(p, sz);
    free(buf);
    return res;
}

int main(void) {
    marked_to_exit = false;
    int res = test_heap(SRAM_SIZE, true);
    if (res == OK && get_heap_total() > (520 << 10)) res = test_heap(PSRAM_SIZE, false);
    return res;
}
