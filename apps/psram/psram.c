#include "../memtest.h"

// SPI PSRAM, it is accessible by the API only
static int test_murm(uint32_t sz) {
    uint8_t id[8];
    psram_id(id);
    printf("Murm-PSRAM: %dK\nMF ID: %02X; KGD: %02X; EID: %02X%02X-%02X%02X-%02X%02X\n",
           sz >> 10, id[0], id[1], id[2], id[3], id[4], id[5], id[6], id[7]);
    return test_api(sz, 73, 76);
}

// Butter-PSRAM is a part of the heap: only the allocated block may be changed,
// 1/8 of the free one is left for other tasks
static int test_butter(uint32_t total) {
    HeapStats_t stat;
    vPortGetHeapStats(&stat);
    uint32_t sz = (stat.xSizeOfLargestFreeBlockInBytes / 8 * 7) & ~0xFFFF;
    void* buf = sz ? malloc(sz) : 0;
    uint32_t p = (uint32_t)buf;
    int res = NO_MEMORY;
    printf("Butter-PSRAM: %dM\n", total >> 20);
    if (!buf || p >= 0x20000000) {
        printf("No free memory for the test\n");
    } else {
        printf("Test of %dK at %Xh\n", sz >> 10, p);
        res = test_direct(p, sz);
    }
    free(buf);
    return res;
}

int main(void) {
    marked_to_exit = false;
    uint32_t sz = psram_size();
    uint32_t heap = get_heap_total();
    bool butter = heap > (520 << 10);
    if (!sz && !butter) {
        printf("PSRAM is not found\n");
        return NO_MEMORY;
    }
    int res = sz ? test_murm(sz) : OK;
    if (butter && res != INTERRUPTED) {
        int r = test_butter(heap);
        if (r != OK) res = r;
    }
    return res;
}
