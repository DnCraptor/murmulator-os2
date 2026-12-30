#include "../memtest.h"

#define SRAM_SIZE (16 << 10)
#define PSRAM_SIZE (1 << 20)

static void w8(uint32_t a, uint32_t v) { *(volatile uint8_t*)a = v; }
static void w16(uint32_t a, uint32_t v) { *(volatile uint16_t*)a = v; }
static void w32(uint32_t a, uint32_t v) { *(volatile uint32_t*)a = v; }
static uint32_t r8(uint32_t a) { return *(volatile uint8_t*)a; }
static uint32_t r16(uint32_t a) { return *(volatile uint16_t*)a; }
static uint32_t r32(uint32_t a) { return *(volatile uint32_t*)a; }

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
    int res = test(p, sz, 8, w8, r8);
    if (res == OK) res = test(p, sz, 16, w16, r16);
    if (res == OK) res = test(p, sz, 32, w32, r32);
    free(buf);
    return res;
}

int main(void) {
    marked_to_exit = false;
    int res = test_heap(SRAM_SIZE, true);
    if (res == OK && get_heap_total() > (520 << 10)) res = test_heap(PSRAM_SIZE, false);
    return res;
}
