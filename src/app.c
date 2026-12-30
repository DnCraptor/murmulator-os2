#include "FreeRTOS.h"
#include "task.h"
#include "app.h"
#include <pico/platform.h>
#include <hardware/flash.h>
#include <pico/bootrom.h>
#include <pico/stdlib.h>
#include <pico/multicore.h>
#include "ff.h"
#include "graphics.h"
#include "keyboard.h"
#include "sys_table.h"
#include "elf32.h"
#include "mez.h"
#include "../../api/m-os-api-c-hash.h"
#include "overclock.h"

pid_t __setsid(void); // posix.1

extern const char TEMP[];
const char _flash_me[] = ".flash_me";
extern uint32_t butter_psram_size;
#if TFT
extern void suspend_tft_refresh(void);
#endif

#define M_OS_APP_TABLE_BASE ((size_t)(XIP_BASE + (FIRMWARE_OFFSET << 10)))
typedef int (*boota_ptr_t)( void *argv );
#define OS_FLASH_SIZE (260 << 10) // end of flash: 4k for the sector 0 of a firmware + 252k HFA + 4k sys table

volatile bool reboot_is_requested = false;

typedef struct {
    // 32 byte header
    uint32_t magicStart0;
    uint32_t magicStart1;
    uint32_t flags;
    uint32_t targetAddr;
    uint32_t payloadSize;
    uint32_t blockNo;
    uint32_t numBlocks;
    uint32_t fileSize; // or familyID;
    uint8_t data[476];
    uint32_t magicEnd;
} UF2_Block_t;

uint32_t flash_size;

inline static uint32_t __in_hfa() read_flash_block(FIL * f, uint8_t * buffer, uint32_t expected_flash_target_offset, UF2_Block_t* puf2, size_t* psz) {
    *psz = 0;
    UINT bytes_read = 0;
    uint32_t data_sector_index = 0;
    for(; data_sector_index < FLASH_SECTOR_SIZE; data_sector_index += 256) {
        //fgoutf(get_stdout(), "Read block: %ph; ", f_tell(f));
        f_read(f, puf2, sizeof(UF2_Block_t), &bytes_read);
        if (!bytes_read) break;
        if (puf2->targetAddr == XIP_BASE + 0xFFFF00) { // ignore such block
            f_read(f, puf2, sizeof(UF2_Block_t), &bytes_read);
            if (!bytes_read) break;
        }
        *psz += bytes_read;
        //fgoutf(get_stdout(), "(%d bytes) ", bytes_read);
        if (expected_flash_target_offset != puf2->targetAddr - XIP_BASE) {
            f_lseek(f, f_tell(f) - sizeof(UF2_Block_t)); // we will reread this block, it doesnt belong to this continues block
            expected_flash_target_offset = puf2->targetAddr - XIP_BASE;
            *psz -= bytes_read;
            //fgoutf(get_stdout(), "Flash target offset: %ph\n", expected_flash_target_offset);
            break;
        }
        //fgoutf(get_stdout(), "Flash target offset: %ph\n", expected_flash_target_offset);
        memcpy(buffer + data_sector_index, puf2->data, 256);
        expected_flash_target_offset += 256;
    }
    return expected_flash_target_offset;
}

static size_t flash_addr = M_OS_APP_TABLE_BASE;
static list_t* flash_list = NULL;
typedef struct to_flash_rec {
    size_t offset;
    size_t size;
} to_flash_rec_t;

size_t __in_hfa() free_app_flash(void) {
    return flash_size - OS_FLASH_SIZE - (flash_addr - XIP_BASE);
}

void __not_in_flash_func(flash_block)(uint8_t* buffer, size_t flash_target_offset) {
    if (!flash_list) {
        flash_list = new_list_v(0, 0, 0);
    }
    node_t* n = flash_list->first;
    while (n) {
        to_flash_rec_t* rec = (to_flash_rec_t*)n->data;
        if (flash_target_offset >= rec->offset && flash_target_offset < rec->offset + FLASH_SECTOR_SIZE) {
            fgoutf(get_stdout(),
                "WARN: Attempt to use already allocated flash block: [%p]-[%p] (rejected)\n",
                 flash_target_offset,
                 flash_target_offset + FLASH_SECTOR_SIZE
            );
            return;
        }
        n = n->next;
    }
    to_flash_rec_t* rec = (to_flash_rec_t*)pvPortMalloc(sizeof(to_flash_rec_t));
    rec->offset = flash_target_offset;
    rec->size = FLASH_SECTOR_SIZE;
    flash_addr = flash_target_offset + FLASH_SECTOR_SIZE + XIP_BASE;
    list_push_back(flash_list, rec);

    if (flash_target_offset == ZERO_BLOCK_OFFSET) {
     // заставить всегда стирать/писать, не читая XIP на сравнение
    } else {
        uint8_t *e = (uint8_t*)(XIP_BASE + flash_target_offset);
        for (uint32_t i = 0; i < FLASH_SECTOR_SIZE; ++i) {
            if (e[i] != buffer[i]) {
                e = 0;
                break;
            }
        }
        if (e) { // the block is already eq.s to flash state
            return;
        }
    }
    gpio_put(PICO_DEFAULT_LED_PIN, true);
    multicore_lockout_start_blocking();
    const uint32_t ints = save_and_disable_interrupts();
    mos_flash_slow_begin();
    mos_flash_range_erase(flash_target_offset, FLASH_SECTOR_SIZE);
    mos_flash_range_program(flash_target_offset, buffer, FLASH_SECTOR_SIZE);
    mos_flash_slow_end();
    restore_interrupts(ints);
    multicore_lockout_end_blocking();
    gpio_put(PICO_DEFAULT_LED_PIN, false);
}

void __in_hfa() link_firmware(FIL* pf, const char* pathname) {
    f_open(pf, FIRMWARE_MARKER_FN, FA_CREATE_ALWAYS | FA_WRITE);
    fgoutf(pf, "%s\n", pathname);
    f_close(pf);
}

const uint8_t erase_blok[4096]
    __aligned(4096)
    __attribute__((section(".erase_block"), used)) = { [0 ... 4095] = 0xFF };

bool __not_in_flash_func(load_firmware_sram)(char* pathname) {
    FILINFO* pfi = (FILINFO*)pvPortMalloc(sizeof(FILINFO));
    FIL* pf = (FIL*)pvPortMalloc(sizeof(FIL));
    if (FR_OK != f_stat(pathname, pfi) || FR_OK != f_open(pf, pathname, FA_READ)) {
        vPortFree(pf);
        vPortFree(pfi);
        return false;
    }
    if (flash_list) list_cleanup(flash_list);
    uint32_t expected_to_write_size = pfi->fsize >> 1;
    vPortFree(pfi);
    UF2_Block_t* uf2 = (UF2_Block_t*)pvPortMalloc(sizeof(UF2_Block_t));
    char* alloc = (char*)pvPortCalloc(1, FLASH_SECTOR_SIZE + 511);
    char* buffer = (char*)((uint32_t)(alloc + 511) & 0xFFFFFE00); // align 512

    size_t len = strlen(pathname);
    bool over_mode = strcmp(pathname + len - 4, ".UF2") == 0 ||
                 strcmp(pathname + len - 4, ".uf2") == 0;

#if TFT
    bool display_suspended = false;
#endif
    uint32_t flash_target_offset = 0;
    uint32_t already_written = 0;
    mos_flash_slow_begin(); // the whole UF2 is written at <= 252 MHz (see overclock.c)
    while(true) {
        size_t sz = 0;
        uint32_t next_flash_target_offset = read_flash_block(pf, buffer, flash_target_offset, uf2, &sz);
        if (next_flash_target_offset == flash_target_offset) {
            break;
        }
        if (sz == 0) { // replace target
            flash_target_offset = next_flash_target_offset; 
            fgoutf(get_stdout(), "Replace targe offset: %ph\n", flash_target_offset);
            continue;
        }
        already_written += FLASH_SECTOR_SIZE;
        uint32_t pcts = already_written * 100 / expected_to_write_size;
        if (pcts > 100) pcts = 100;

        if (over_mode) {
            if (flash_target_offset == 0) { // .uf2 mode
                uint32_t *v = (uint32_t*)buffer;
                uint32_t nm = v[1023];
                v[1023] = 0x3836d91a; // MAGIC 2
                // save original block
#if TFT
                if (!display_suspended) {
                    suspend_tft_refresh();
                    display_suspended = true;
                }
#endif
                flash_block(buffer, ZERO_BLOCK_OFFSET);
                /// patch 0x10000004 by my entry point
                v[1] = *(uint32_t*)(XIP_BASE + 4); // my Reset (any MSP, ISRx, ets. is ok for me)
                v[1023] = nm; // recover original value
            }
        } else {
            if (flash_target_offset < (FIRMWARE_OFFSET << 10)) {
                fgoutf(get_stdout(), "Unexpected offset: %ph (%d%%). Breaking the process...\n", flash_target_offset, pcts);
                goto err;
            }
            if (flash_target_offset == (FIRMWARE_OFFSET << 10)) {
                uint32_t *v = (uint32_t*)buffer;
                uint32_t nm = v[1023];
                v[1023] = 0x3836d91b; // MAGIC 5
                // save original block
#if TFT
                if (!display_suspended) {
                    suspend_tft_refresh();
                    display_suspended = true;
                }
#endif
                flash_block(buffer, ZERO_BLOCK_OFFSET);
                v[1023] = nm; // recover original value
            }
        }
        fgoutf(get_stdout(), "Erase and write to flash, offset: %ph (%d%%)\n", flash_target_offset, pcts);
#if TFT
        if (!display_suspended) {
            suspend_tft_refresh();
            display_suspended = true;
        }
#endif
        flash_block(buffer, flash_target_offset);
        flash_target_offset = next_flash_target_offset;
    }
    vPortFree(alloc);
    f_close(pf);
    goutf("Write FIRMWARE MARKER '%s' to '%s'\n", pathname, FIRMWARE_MARKER_FN);
    link_firmware(pf, pathname);
    goutf("Reboot is required!\n");
    *(uint32_t*)(0x20000000 + (512 << 10) - 8) = 0x383da910; // magic 3
    reboot_is_requested = true;
    while(true) ;
err:
    mos_flash_slow_end();
    vPortFree(alloc);
    f_close(pf);
    vPortFree(pf);
    vPortFree(uf2);
    return false;
}

bool __in_hfa() load_firmware(char* pathname) {
    FILINFO* pfileinfo = pvPortMalloc(sizeof(FILINFO));
    f_stat(pathname, pfileinfo);
    size_t sz = (size_t)((pfileinfo->fsize >> 1) & 0xFFFFFFFF);
    size_t max = flash_size - OS_FLASH_SIZE;
    if (max < sz) { // TODO: free, ...
        goutf("ERROR: Firmware too large: %dK (%dK max) Canceled!\n", (sz >> 10), (max >> 10));
        vPortFree(pfileinfo);
        return false;
    }
    vPortFree(pfileinfo);
    goutf("Loading firmware: '%s'\n", pathname);
    return load_firmware_sram(pathname);
}

void __in_hfa() vAppTask(void *pv) {
    int res = ((boota_ptr_t)M_OS_APP_TABLE_BASE)(pv); // TODO: 0 - 2nd page, what exactly page used by app?
    // goutf("RET_CODE: %d\n", res);
    vTaskDelete( NULL );
    // TODO: ?? return res;
}

void __in_hfa() run_app(char * name) {
    xTaskCreate(vAppTask, name, 2048, NULL, configMAX_PRIORITIES - 1, NULL);
}

static const char* s = "Unexpected ELF file";

static bool __in_hfa() is_elf_app(const elf32_header* ehdr, uint32_t size, const char* name) {
    if (ehdr->common.magic != ELF_MAGIC || size != sizeof(elf32_header)) {
        goutf("It is not an application: '%s'\n", name);
        return false;
    }
    if (ehdr->common.version != 1 || ehdr->common.version2 != 1) {
        goutf("%s '%s' version: %d:%ld\n", s, name, ehdr->common.version, ehdr->common.version2);
        return false;
    }
    if (ehdr->common.arch_class != 1 || ehdr->common.endianness != 1) {
        goutf("%s '%s' class: %d; endian: %d\n", s, name, ehdr->common.arch_class, ehdr->common.endianness);
        return false;
    }
    if (ehdr->common.machine != EM_ARM) {
        goutf("%s '%s' machine type: %d; expected: %d\n", s, name, ehdr->common.machine, EM_ARM);
        return false;
    }
    if (ehdr->common.type != ET_REL || ehdr->sh_entry_size != sizeof(elf32_shdr)) {
        goutf("%s '%s' type: %d; expected: %d (relocatable)\n", s, name, ehdr->common.type, ET_REL);
        return false;
    }
    if (ehdr->common.abi != 0) {
        goutf("%s '%s' ABI type: %d; expected: %d\n", s, name, ehdr->common.abi, 0);
        return false;
    }
    if (ehdr->flags & EF_ARM_ABI_FLOAT_HARD) {
        goutf("%s '%s' EF_ARM_ABI_FLOAT_HARD: %04lXh\n", s, name, ehdr->flags);
        return false;
    }
    return true;
}

bool __in_hfa() is_new_app(cmd_ctx_t* ctx) {
    if (!ctx->orig_cmd) {
        gouta("Unable to open file: NULL\n");
        return false;
    }
    FIL* f = (FIL*)pvPortMalloc(sizeof(FIL));
    if (!f || f_open(f, ctx->orig_cmd, FA_READ) != FR_OK) {
        vPortFree(f);
        goutf("Unable to open file: '%s'\n", ctx->orig_cmd);
        return false;
    }
    union {
        uint32_t magic;
        elf32_header elf;
    } h = { 0 };
    UINT rb;
    const bool ok = f_read(f, &h, sizeof(h), &rb) == FR_OK && rb >= sizeof(h.magic);
    f_close(f);
    vPortFree(f);
    if (!ok) {
        goutf("Unable to read a header: '%s'\n", ctx->orig_cmd);
        return false;
    }
    if (h.magic != MEZ_MAGIC) { // the header is checked on a load of the application
        if (!is_elf_app(&h.elf, rb, ctx->orig_cmd)) {
            return false;
        }
    }
    ctx->stage = VALID;
    if (ctx->next) {
        if (!is_new_app(ctx->next)) return false;
    }
    return true;
}

void __in_hfa() cleanup_bootb_ctx(cmd_ctx_t* ctx) {
    // goutf("cleanup_bootb_ctx [%p]\n", ctx);
    bootb_ctx_t* bootb_ctx = ctx->pboot_ctx;
    if (!bootb_ctx) return;
    if (bootb_ctx->sections) {
        if (flash_list) {
            // [min_addr, max_addr) - range of flash, used by the application
            uint32_t min_addr = 0xFFFFFFFF;
            uint32_t max_addr = 0;
            for (node_t* n = bootb_ctx->sections->first; n; n = n->next) {
                sect_entry_t* se = (sect_entry_t*)n->data;
                uint32_t prg_addr = (uint32_t)se->prg_addr;
                if (!se->del_addr) { // not in SRAM or PSRAM
                    if ( min_addr > prg_addr ) min_addr = prg_addr;
                    if ( max_addr < prg_addr + se->size ) max_addr = prg_addr + se->size;
                }
            }
            min_addr &= ~(FLASH_SECTOR_SIZE - 1);
            flash_addr = M_OS_APP_TABLE_BASE;
            node_t* fn = flash_list->first;
            while (fn) {
                node_t* nn = fn->next;
                to_flash_rec_t* fse = (to_flash_rec_t*)fn->data;
                uint32_t faddr = fse->offset + XIP_BASE;
                if (faddr >= min_addr && faddr < max_addr) {
                    list_erase_node(flash_list, fn);
                }
                else {
                    faddr += fse->size;
                    if (flash_addr < faddr) {
                        flash_addr = faddr;
                    }
                }
                fn = nn;
            }
        }
        delete_list(bootb_ctx->sections);
        bootb_ctx->sections = 0;
    }
    vPortFree(bootb_ctx);
    ctx->pboot_ctx = 0;
    // gouta("cleanup_bootb_ctx <<\n");
}

bool __in_hfa() run_new_app(cmd_ctx_t* ctx) {
    // todo:
    gouta("tba\n");
    return false;
}

void* pvPortMallocPsram(size_t); // heap_4_psram.c
size_t get_heap_total(void); // cmd.c

// Loader of .elf applications.
// The sections are not loaded recursively: an address is assigned to the section on the first link to it (or to one
// of the functions below), and the section is placed to the end of the list. So the list grows, while it is processed.
// In case of flash is used, only one section is kept in RAM, till it is written to the temporary file.
// SRAM and PSRAM are too far from each other for BL and B.W, so if the code does not fit to SRAM, all of it goes to PSRAM.
static const char* const app_fns[] = { "__required_m_api_verion", "_init", "main", "_fini", "signal" };
#define APP_FNS_COUNT (sizeof(app_fns) / sizeof(app_fns[0]))
#define APP_FN_INIT 1
#define APP_FN_MAIN 2
#define APP_FN_FINI 3
#define RELS_COUNT 32

typedef struct {
    FIL f; // file of the application
    FIL* ftmp; // image of the flash, 0 - only RAM is used
    size_t flash_base; // address of the image
    size_t flash_end; // next free address in the image
    list_t* /*sect_entry_t*/ sections;
    uint32_t sh_offset;
    uint32_t sh_num;
    uint32_t sym_offset;
    uint32_t sym_num;
    uint32_t str_offset;
    bool psram; // only PSRAM is used for the code
    bool too_far; // BL or B.W is not able to reach the target
    elf32_rel rels[RELS_COUNT];
} load_ctx_t;

static bool __in_hfa() load_bytes(load_ctx_t* c, uint32_t offset, void* p, UINT sz) {
    UINT br;
    return f_lseek(&c->f, offset) == FR_OK && f_read(&c->f, p, sz, &br) == FR_OK && br == sz;
}

static bool __in_hfa() load_shdr(load_ctx_t* c, uint32_t sec_num, elf32_shdr* psh) {
    if (sec_num < c->sh_num && load_bytes(c, c->sh_offset + sec_num * sizeof(elf32_shdr), psh, sizeof(elf32_shdr))) {
        return true;
    }
    goutf("Unable to read section #%lu info\n", sec_num);
    return false;
}

// extra - additional bytes for alignment
static void* __in_hfa() load_malloc(uint32_t sz, uint32_t extra, bool psram) {
    void* res = 0;
    if (sz < get_heap_total() && sz + extra + RESERVED_RAM <= xPortGetFreeHeapSize()) {
        const uint32_t sz2 = sz ? sz + extra : 1;
        res = psram ? pvPortMallocPsram(sz2) : pvPortMalloc(sz2);
    }
    if (!res) {
        goutf("Not enough RAM (%lu bytes are required)\n", sz);
    }
    return res;
}

static size_t __in_hfa() next_app_flash(void) {
    return (flash_addr + FLASH_SECTOR_SIZE - 1) & ~(FLASH_SECTOR_SIZE - 1);
}

static bool __in_hfa() is_app_flash_enough(uint32_t addr, uint32_t size) {
    const uint32_t limit = XIP_BASE + flash_size - OS_FLASH_SIZE;
    if (addr < limit && size <= limit - addr) {
        return true;
    }
    gouta("Not enough flash\n");
    return false;
}

static void __in_hfa() show_flash_range(uint32_t base, uint32_t end) {
    goutf("Going to flash: [%lXh]-[%lXh] %luK\n", base, end, 1 + ((end - base) >> 10));
}

// buffer for a sector of flash
static uint8_t* __in_hfa() flash_malloc(void) {
    uint8_t* buffer = (uint8_t*)load_malloc(FLASH_SECTOR_SIZE, 0, false);
    if (buffer && (size_t)buffer < SRAM_BASE) { // PSRAM is not accessible, while flash is being written
        gouta("Not enough SRAM\n");
        vPortFree(buffer);
        return 0;
    }
    return buffer;
}

static bool __in_hfa() load_to_flash(uint8_t* buffer, uint32_t addr) {
    goutf("Erase and write to flash, offset: %lXh\n", addr - XIP_BASE);
    flash_block(buffer, addr - XIP_BASE);
    if (memcmp((const void*)addr, buffer, FLASH_SECTOR_SIZE) == 0) {
        return true;
    }
    gouta("Failed\n");
    return false;
}

static bool __in_hfa() add_section(list_t* sections, char* del_addr, uint32_t prg_addr, uint32_t num, uint32_t size) {
    sect_entry_t* se = (sect_entry_t*)pvPortMalloc(sizeof(sect_entry_t));
    if (!se) {
        vPortFree(del_addr);
        return false;
    }
    se->del_addr = del_addr;
    se->prg_addr = (char*)prg_addr;
    se->sec_num = num;
    se->size = size;
    list_push_back(sections, se);
    return true;
}

// Address of the section in the loaded application, 0 - in case of error
static uint32_t __in_hfa() sec_prg_addr(load_ctx_t* c, uint32_t sec_num) {
    for (node_t* n = c->sections->first; n; n = n->next) {
        sect_entry_t* se = (sect_entry_t*)n->data;
        if (se->sec_num == sec_num) {
            return (uint32_t)se->prg_addr;
        }
    }
    elf32_shdr sh;
    if (!load_shdr(c, sec_num, &sh)) {
        return 0;
    }
    const uint32_t mask = sh.sh_addralign ? sh.sh_addralign - 1 : 0;
    if (!(sh.sh_flags & SHF_ALLOC) || (mask & sh.sh_addralign) || mask >= FLASH_SECTOR_SIZE) {
        goutf("Unsupported section #%lu\n", sec_num);
        return 0;
    }
    char* del_addr = 0;
    uint32_t prg_addr;
    if (c->ftmp && !(sh.sh_flags & SHF_WRITE)) {
        prg_addr = (c->flash_end + mask) & ~mask;
        if (!is_app_flash_enough(prg_addr, sh.sh_size)) {
            return 0;
        }
        c->flash_end = prg_addr + sh.sh_size;
    } else {
        del_addr = (char*)load_malloc(sh.sh_size, mask >= portBYTE_ALIGNMENT ? mask : 0, c->psram && (sh.sh_flags & SHF_EXECINSTR));
        if (!del_addr) {
            return 0;
        }
        prg_addr = ((uint32_t)del_addr + mask) & ~mask;
    }
    if (!add_section(c->sections, del_addr, prg_addr, sec_num, sh.sh_size)) {
        return 0;
    }
    #if DEBUG_APP_LOAD
    goutf("Section #%lu (%lu bytes) -> %lXh\n", sec_num, sh.sh_size, prg_addr);
    #endif
    return prg_addr;
}

// BL and B.W, p - instruction to be fixed, pc - its address in the loaded application
static bool __in_hfa() link_thm_branch(uint16_t* p, uint32_t pc, uint32_t target) {
    // offset is S:I1:I2:imm10:imm11:0, where I1 = !(J1 ^ S); I2 = !(J2 ^ S)
    uint32_t s = (p[0] >> 10) & 1;
    uint32_t offset = (0 - s) << 24;
    offset |= (((p[1] >> 13) ^ s ^ 1) & 1) << 23;
    offset |= (((p[1] >> 11) ^ s ^ 1) & 1) << 22;
    offset |= (p[0] & 0x03FF) << 12;
    offset |= (p[1] & 0x07FF) << 1;
    offset += target - pc;
    if (offset + (1u << 24) >= (1u << 25)) { // +/- 16 MB
        return false;
    }
    s = offset >> 31;
    p[0] = 0xF000 | (s << 10) | ((offset >> 12) & 0x03FF);
    p[1] = (p[1] & 0xD000) | ((((offset >> 23) ^ s ^ 1) & 1) << 13) | ((((offset >> 22) ^ s ^ 1) & 1) << 11) | ((offset >> 1) & 0x07FF);
    return true;
}

// MOVW and MOVT, imm16 is imm4:i:imm3:imm8
static void __in_hfa() link_thm_mov(uint16_t* p, uint32_t target, bool high) {
    const uint32_t imm = ((p[0] & 0x000F) << 12) | ((p[0] & 0x0400) << 1) | ((p[1] & 0x7000) >> 4) | (p[1] & 0x00FF);
    target += (int16_t)imm;
    if (high) target >>= 16;
    p[0] = (p[0] & 0xFBF0) | ((target >> 12) & 0x000F) | ((target >> 1) & 0x0400);
    p[1] = (p[1] & 0x8F00) | ((target << 4) & 0x7000) | (target & 0x00FF);
}

// p - the link in RAM, pc - its address in the loaded application
static bool __in_hfa() link_rel(load_ctx_t* c, uint32_t type, uint8_t* p, uint32_t pc, uint32_t target) {
    uint16_t* p16 = (uint16_t*)p;
    switch (type) {
        case R_ARM_ABS32:
        case R_ARM_TARGET1:
        case R_ARM_REL32: {
            uint32_t v; // the link may be not aligned
            memcpy(&v, p, 4);
            v += target;
            if (type == R_ARM_REL32) v -= pc;
            memcpy(p, &v, 4);
            return true;
        }
        case R_ARM_THM_CALL:
        case R_ARM_THM_JUMP24:
            if ((pc & 1) || (p16[0] & 0xF800) != 0xF000 || (p16[1] & 0xD000) != (type == R_ARM_THM_CALL ? 0xD000 : 0x9000)) {
                return false;
            }
            c->too_far = !link_thm_branch(p16, pc, target);
            return !c->too_far;
        case R_ARM_THM_MOVW_ABS_NC:
        case R_ARM_THM_MOVT_ABS:
            if ((pc & 1) || (p16[0] & 0xFB70) != 0xF240 || (p16[1] & 0x8000)) {
                return false;
            }
            link_thm_mov(p16, target, type == R_ARM_THM_MOVT_ABS);
            return true;
    }
    return false;
}

static bool __in_hfa() link_section(load_ctx_t* c, const sect_entry_t* se, uint8_t* ram, const elf32_shdr* prel) {
    const uint32_t num = prel->sh_size / sizeof(elf32_rel);
    for (uint32_t i = 0; i < num; ++i) {
        const uint32_t n = i % RELS_COUNT;
        if (!n) {
            const uint32_t cnt = num - i < RELS_COUNT ? num - i : RELS_COUNT;
            if (!load_bytes(c, prel->sh_offset + i * sizeof(elf32_rel), c->rels, cnt * sizeof(elf32_rel))) {
                goutf("Unable to read REL record #%lu of section #%d\n", i, se->sec_num);
                return false;
            }
        }
        const uint32_t offset = c->rels[n].rel_offset;
        const uint32_t sym_num = c->rels[n].rel_info >> 8;
        const uint32_t type = c->rels[n].rel_info & 0xFF;
        elf32_sym sym;
        if (sym_num >= c->sym_num || !load_bytes(c, c->sym_offset + sym_num * sizeof(sym), &sym, sizeof(sym))) {
            goutf("Unable to read .symtab record #%lu\n", sym_num);
            return false;
        }
        if (sym.st_shndx == SHN_UNDEF || sym.st_shndx >= SHN_LORESERVE) {
            char name[40] = { 0 };
            load_bytes(c, c->str_offset + sym.st_name, name, sizeof(name) - 1); // it may be shorter, than requested
            goutf("Undefined (%Xh) symbol: '%s'\n", sym.st_shndx, name);
            return false;
        }
        const uint32_t target = sec_prg_addr(c, sym.st_shndx);
        if (!target) {
            return false;
        }
        if (se->size < 4 || offset > se->size - 4 ||
            !link_rel(c, type, ram + offset, (uint32_t)se->prg_addr + offset, target + sym.st_value)
        ) {
            goutf(c->too_far ? "Too long jump (%lu), section #%d + %lXh\n" : "Unsupported REL type: %lu, section #%d + %lXh\n", type, se->sec_num, offset);
            return false;
        }
    }
    return true;
}

static bool __in_hfa() load_section(load_ctx_t* c, const sect_entry_t* se) {
    elf32_shdr sh;
    if (!load_shdr(c, se->sec_num, &sh)) {
        return false;
    }
    uint8_t* ram = (uint8_t*)(se->del_addr ? se->prg_addr : load_malloc(se->size, 0, false));
    if (!ram) {
        return false;
    }
    bool ok = true;
    if (sh.sh_type == SHT_NOBITS) {
        memset(ram, 0, se->size);
    } else if (!load_bytes(c, sh.sh_offset, ram, se->size)) {
        goutf("Unable to read section #%d\n", se->sec_num);
        ok = false;
    }
    for (uint32_t i = 1; ok && i < c->sh_num; ++i) {
        ok = load_shdr(c, i, &sh);
        if (!ok || sh.sh_info != se->sec_num) continue;
        if (sh.sh_type == SHT_REL) {
            ok = link_section(c, se, ram, &sh);
        } else if (sh.sh_type == SHT_RELA) {
            goutf("Unsupported RELA section #%lu\n", i);
            ok = false;
        }
    }
    if (!se->del_addr) {
        if (ok) {
            UINT bw;
            ok = f_lseek(c->ftmp, (size_t)se->prg_addr - c->flash_base) == FR_OK &&
                 f_write(c->ftmp, ram, se->size, &bw) == FR_OK && bw == se->size;
            if (!ok) {
                goutf("Unable to write %lu bytes to '%s'\n", se->size, _flash_me);
            }
        }
        vPortFree(ram);
    }
    return ok;
}

static void __in_hfa() set_app_fns(bootb_ctx_t* bootb_ctx, const uint32_t* addrs) {
    bootb_ctx->req_ver_fn = (bootb_req_ver_ptr_t)addrs[0];
    bootb_ctx->_init_fn = (bootb_init_ptr_t)addrs[APP_FN_INIT];
    bootb_ctx->main_fn = (bootb_main_ptr_t)addrs[APP_FN_MAIN];
    bootb_ctx->_fini_fn = (bootb_fini_ptr_t)addrs[APP_FN_FINI];
    bootb_ctx->sig_fn = (bootb_sig_ptr_t)addrs[4];
}

static bool __in_hfa() load_sections(load_ctx_t* c, bootb_ctx_t* bootb_ctx) {
    elf32_header ehdr;
    if (!load_bytes(c, 0, &ehdr, sizeof(ehdr))) {
        gouta("Unable to read an ELF file header\n");
        return false;
    }
    c->sh_offset = ehdr.sh_offset;
    c->sh_num = ehdr.sh_num;
    elf32_shdr sh;
    uint32_t str_num = 0;
    for (uint32_t i = 1; i < c->sh_num; ++i) {
        if (!load_shdr(c, i, &sh)) {
            return false;
        }
        if (sh.sh_type == SHT_SYMTAB) {
            c->sym_offset = sh.sh_offset;
            c->sym_num = sh.sh_size / sizeof(elf32_sym);
            str_num = sh.sh_link;
        }
    }
    if (!str_num) {
        gouta("Unable to find .symtab section\n");
        return false;
    }
    if (!load_shdr(c, str_num, &sh)) {
        return false;
    }
    c->str_offset = sh.sh_offset;
    // lookup for the functions to be called by M-OS
    struct {
        uint32_t sec_num;
        uint32_t value;
    } fns[APP_FNS_COUNT] = { 0 };
    char* strtab = (char*)load_malloc(sh.sh_size, 0, false);
    if (!strtab) {
        return false;
    }
    bool ok = sh.sh_size && load_bytes(c, sh.sh_offset, strtab, sh.sh_size) && !strtab[sh.sh_size - 1];
    for (uint32_t i = 0; ok && i < c->sym_num; ++i) {
        elf32_sym sym;
        ok = load_bytes(c, c->sym_offset + i * sizeof(sym), &sym, sizeof(sym)) && sym.st_name < sh.sh_size;
        if (!ok || sym.st_shndx >= SHN_LORESERVE) continue;
        const bool weak = sym.st_info == STR_TAB_WEAK_FUNC;
        if (!weak && sym.st_info != STR_TAB_GLOBAL_FUNC) continue;
        for (uint32_t j = 0; j < APP_FNS_COUNT; ++j) {
            if (weak && (fns[j].sec_num || (j != APP_FN_INIT && j != APP_FN_FINI))) continue;
            if (strcmp(app_fns[j], strtab + sym.st_name) == 0) {
                fns[j].sec_num = sym.st_shndx;
                fns[j].value = sym.st_value;
            }
        }
    }
    vPortFree(strtab);
    if (!ok) {
        gouta("Unable to read .symtab/.strtab sections\n");
        return false;
    }
    if (!fns[APP_FN_MAIN].sec_num) {
        gouta("'main' global function is not found\n");
        return false;
    }
    uint32_t addrs[APP_FNS_COUNT] = { 0 };
    for (uint32_t j = 0; j < APP_FNS_COUNT; ++j) {
        if (!fns[j].sec_num) continue;
        addrs[j] = sec_prg_addr(c, fns[j].sec_num);
        if (!addrs[j]) {
            return false;
        }
        addrs[j] += fns[j].value;
    }
    set_app_fns(bootb_ctx, addrs);
    for (node_t* n = c->sections->first; n; n = n->next) {
        if (!load_section(c, (const sect_entry_t*)n->data)) {
            return false;
        }
    }
    return true;
}

static bool __in_hfa() flash_image(load_ctx_t* c) {
    if (c->flash_end == c->flash_base) {
        return true;
    }
    show_flash_range(c->flash_base, c->flash_end);
    uint8_t* buffer = flash_malloc();
    bool ok = buffer && f_lseek(c->ftmp, 0) == FR_OK;
    for (size_t addr = c->flash_base; ok && addr < c->flash_end; addr += FLASH_SECTOR_SIZE) {
        UINT br;
        memset(buffer, 0xFF, FLASH_SECTOR_SIZE);
        ok = f_read(c->ftmp, buffer, FLASH_SECTOR_SIZE, &br) == FR_OK && br && load_to_flash(buffer, addr);
    }
    vPortFree(buffer);
    return ok;
}

static bool __in_hfa() open_flash_image(load_ctx_t* c) {
    char* tmp = get_ctx_var(get_cmd_startup_ctx(), TEMP);
    char* flash_me_file = concat(tmp ? tmp : "", _flash_me);
    c->ftmp = (FIL*)pvPortMalloc(sizeof(FIL));
    bool ok = c->ftmp && f_open(c->ftmp, flash_me_file, FA_READ | FA_WRITE | FA_CREATE_ALWAYS) == FR_OK;
    if (!ok) {
        goutf("Unable to open file '%s'\n", flash_me_file);
        vPortFree(c->ftmp);
        c->ftmp = 0;
    }
    vPortFree(flash_me_file);
    c->flash_base = c->flash_end = next_app_flash();
    return ok;
}

// memory for text (num = 0) or ram (num = 1), returns address of it, 0 - in case of error
static uint32_t __in_hfa() alloc_mez_segment(load_ctx_t* c, uint32_t num, uint32_t size, uint32_t align) {
    const uint32_t mask = (1u << align) - 1;
    char* p = (char*)load_malloc(size, mask >= portBYTE_ALIGNMENT ? mask : 0, false);
    const uint32_t addr = ((uint32_t)p + mask) & ~mask;
    return p && add_section(c->sections, p, addr, num, size) ? addr : 0;
}

typedef struct {
    const uint8_t* p; // next relocation
    const uint8_t* end;
    uint32_t base[2]; // address of text and ram
    uint32_t pos; // offset of the word to be changed in the image
    uint32_t value; // to be added to the word (ABS32) or to be placed to the instruction (MOVW, MOVT)
    uint8_t type; // MEZ_REL_*
    bool pending; // the relocation is read, but it is not applied yet
    bool mov; // MEZ_FLAG_MOV
} mez_rels_t;

static uint32_t __in_hfa() mez_number(mez_rels_t* r) {
    uint32_t v = 0;
    for (uint32_t shift = 0; r->p < r->end; shift += 7) {
        const uint8_t b = *r->p++;
        v |= (uint32_t)(b & 0x7F) << shift;
        if (!(b & 0x80) || shift >= 28) break;
    }
    return v;
}

static bool __in_hfa() next_mez_rel(mez_rels_t* r) {
    const uint32_t v = mez_number(r);
    r->value = r->base[v & 1];
    r->pos += v >> (r->mov ? 3 : 1);
    r->type = r->mov ? (v >> 1) & 3 : MEZ_REL_ABS32;
    r->pending = true;
    if (!r->value || r->type > MEZ_REL_MOVT) return false;
    if (r->type != MEZ_REL_ABS32) {
        if (r->p == r->end || (r->pos & 1)) return false;
        r->value += mez_number(r);
        if (r->type == MEZ_REL_MOVT) r->value >>= 16;
    }
    return true;
}

// p - part of the image: [off, off + n)
static bool __in_hfa() link_mez(mez_rels_t* r, uint8_t* p, uint32_t off, uint32_t n) {
    for (;;) {
        if (!r->pending) {
            if (r->p == r->end) return true;
            if (!next_mez_rel(r)) return false;
        }
        if (r->pos >= off + n) return true; // it is not for this part
        const uint32_t i = r->pos - off; // may be -2 for the second half of the instruction
        if (r->type == MEZ_REL_ABS32) {
            if (r->pos < off || r->pos + 4 > off + n) return false;
            uint32_t v; // it may be not aligned
            memcpy(&v, p + i, 4);
            v += r->value;
            memcpy(p + i, &v, 4);
        } else {
            // imm16 is imm4:i:imm3:imm8
            const uint32_t v = r->value;
            if (r->pos + 2 < off || r->pos + 2 > off + n) return false;
            if (r->pos >= off) {
                uint16_t* p16 = (uint16_t*)(p + i);
                *p16 = (*p16 & 0xFBF0) | ((v >> 12) & 0x000F) | ((v >> 1) & 0x0400);
            }
            if (r->pos + 4 > off + n) return true; // the rest is in the next part
            uint16_t* p16 = (uint16_t*)(p + i + 2);
            *p16 = (*p16 & 0x8F00) | ((v << 4) & 0x7000) | (v & 0x00FF);
        }
        r->pending = false;
    }
}

// The kernel is built for Cortex-M33, so ARMv6-M, ARMv7-M, ARMv7E-M and ARMv8-M are suitable, see Tag_CPU_arch
static bool __in_hfa() is_mez_cpu_supported(uint32_t cpu) {
    return !cpu || (cpu >= 10 && cpu <= 13) || cpu == 16 || cpu == 17;
}

// Loader of .mez applications, see mez.h
static bool __in_hfa() load_mez(load_ctx_t* c, bootb_ctx_t* bootb_ctx, bool use_flash) {
    mez_header_t h;
    uint32_t rest = f_size(&c->f) - sizeof(h);
    bool ok = load_bytes(c, 0, &h, sizeof(h)) && h.text_align <= 12 && h.ram_align <= 12 && !(h.flags & ~MEZ_FLAG_MOV) && h.text_size;
    const uint32_t sizes[] = { h.rels_size, h.text_size, h.data_size };
    for (uint32_t i = 0; ok && i < 3; ++i) {
        ok = sizes[i] <= rest;
        rest -= sizes[i];
    }
    ok = ok && !rest && h.bss_size < SRAM_BASE && h.fns[APP_FN_MAIN];
    for (uint32_t i = 0; ok && i < MEZ_FNS_COUNT; ++i) {
        ok = h.fns[i] < h.text_size && (!h.fns[i] || (h.fns[i] & 1));
    }
    if (!ok) {
        gouta("Wrong MEZ header\n");
        return false;
    }
    if (!is_mez_cpu_supported(h.cpu)) {
        goutf("Unsupported CPU architecture: %d, the application is not for Cortex-M33\n", h.cpu);
        return false;
    }
    const uint32_t ram_size = h.data_size + h.bss_size;
    if (!use_flash) {
        HeapStats_t stat;
        vPortGetHeapStats(&stat);
        if ((stat.xAvailableHeapSpaceInBytes >> 1) < h.text_size + ram_size ||
            stat.xSizeOfLargestFreeBlockInBytes < h.text_size + (1u << h.text_align) + 64
        ) {
            use_flash = true;
            gouta("Attempt to use flash (by size)\n");
        }
    }
    mez_rels_t r = { 0 };
    if (use_flash) {
        r.base[0] = next_app_flash();
        if (!is_app_flash_enough(r.base[0], h.text_size) || !add_section(c->sections, 0, r.base[0], 0, h.text_size)) {
            return false;
        }
        show_flash_range(r.base[0], r.base[0] + h.text_size);
    } else {
        r.base[0] = alloc_mez_segment(c, 0, h.text_size, h.text_align);
    }
    if (ram_size) {
        r.base[1] = alloc_mez_segment(c, 1, ram_size, h.ram_align);
    }
    if (!r.base[0] || (ram_size && !r.base[1])) {
        return false;
    }
    uint8_t* const buffer = use_flash ? flash_malloc() : 0;
    uint8_t* const rels = (uint8_t*)load_malloc(h.rels_size, 0, false);
    ok = rels && (buffer || !use_flash) && load_bytes(c, sizeof(h), rels, h.rels_size);
    r.p = rels;
    r.end = rels + h.rels_size;
    r.mov = h.flags & MEZ_FLAG_MOV;
    const uint32_t image_size = h.text_size + h.data_size;
    for (uint32_t off = 0; ok && off < image_size; ) {
        uint8_t* p = (uint8_t*)r.base[0];
        uint32_t n = h.text_size;
        if (off >= h.text_size) {
            p = (uint8_t*)r.base[1];
            n = h.data_size;
        } else if (use_flash) {
            p = buffer;
            n = h.text_size - off;
            if (n > FLASH_SECTOR_SIZE) n = FLASH_SECTOR_SIZE;
            memset(buffer, 0xFF, FLASH_SECTOR_SIZE);
        }
        ok = load_bytes(c, sizeof(h) + h.rels_size + off, p, n) && link_mez(&r, p, off, n) &&
             (p != buffer || load_to_flash(buffer, r.base[0] + off));
        off += n;
    }
    ok = ok && !r.pending && r.p == r.end;
    vPortFree(rels);
    vPortFree(buffer);
    if (!ok) {
        gouta("Unable to load MEZ image\n");
        return false;
    }
    if (ram_size) {
        memset((void*)(r.base[1] + h.data_size), 0, h.bss_size);
    }
    uint32_t addrs[APP_FNS_COUNT];
    for (uint32_t i = 0; i < APP_FNS_COUNT; ++i) {
        addrs[i] = h.fns[i] ? r.base[0] + h.fns[i] : 0;
    }
    set_app_fns(bootb_ctx, addrs);
    return true;
}

static bool __in_hfa() load_image(cmd_ctx_t* ctx, load_ctx_t* c, bool try_to_use_flash, bool is_mez) {
    bootb_ctx_t* bootb_ctx = (bootb_ctx_t*)pvPortCalloc(1, sizeof(bootb_ctx_t));
    if (!bootb_ctx) {
        gouta("Not enough RAM\n");
        return false;
    }
    ctx->pboot_ctx = bootb_ctx;
    c->sections = bootb_ctx->sections = new_list_v(0, (dealloc_fn_ptr_t)sect_entry_deallocator, 0);
    bool ok = is_mez ? load_mez(c, bootb_ctx, try_to_use_flash) :
        (!try_to_use_flash || open_flash_image(c)) && load_sections(c, bootb_ctx) && (!c->ftmp || flash_image(c));
    if (c->ftmp) {
        f_close(c->ftmp);
        vPortFree(c->ftmp);
        c->ftmp = 0;
    }
    if (!ok) {
        cleanup_bootb_ctx(ctx);
    }
    return ok;
}

bool __in_hfa() load_app(cmd_ctx_t* ctx) {
    if (!ctx->orig_cmd) {
        gouta("Unable to load file: NULL\n");
        return false;
    }
    cleanup_bootb_ctx(ctx);
    bool ok = false;
    load_ctx_t* c = 0;
    const size_t free_sz = xPortGetFreeHeapSize();
    if (free_sz > sizeof(load_ctx_t) + 2048) { // + some reserve for the list of sections
        c = (load_ctx_t*)pvPortCalloc(1, sizeof(load_ctx_t));
    }
    if (!c) {
        gouta("Not enough RAM\n");
    } else if (f_open(&c->f, ctx->orig_cmd, FA_READ) != FR_OK) {
        goutf("Unable to open file: '%s'\n", ctx->orig_cmd);
    } else {
        uint32_t magic = 0;
        const bool is_mez = load_bytes(c, 0, &magic, sizeof(magic)) && magic == MEZ_MAGIC;
        bool try_to_use_flash = ctx->force_flash;
        if (try_to_use_flash) {
            gouta("Attempt to use flash (Alt+Enter)\n");
        } else if (!is_mez && free_sz < (f_size(&c->f) >> 1)) {
            try_to_use_flash = true;
            gouta("Attempt to use flash (by size)\n");
            goutf("     free: %d\n", free_sz);
            goutf(" required: %dK\n", (size_t)(f_size(&c->f) >> 11));
        }
        ok = load_image(ctx, c, try_to_use_flash, is_mez);
        if (!ok && c->too_far && !try_to_use_flash && butter_psram_size) {
            gouta("Attempt to use PSRAM\n");
            c->psram = true;
            c->too_far = false;
            ok = load_image(ctx, c, false, false);
        }
        f_close(&c->f);
    }
    vPortFree(c);
    if (!ok) {
        goutf("Failed to load '%s'\n", ctx->orig_cmd);
        ctx->ret_code = -1;
        return false;
    }
    #if DEBUG_APP_LOAD
    goutf("[%p][%p][%p][%p]\n", ctx->pboot_ctx->req_ver_fn, ctx->pboot_ctx->_init_fn, ctx->pboot_ctx->main_fn, ctx->pboot_ctx->_fini_fn);
    #endif
    ctx->stage = LOAD;
    return !ctx->next || load_app(ctx->next);
}

// Video driver: an application, `main` of it installs the driver and returns 0, and it stays in RAM till reboot.
// It is executed before start of COMSPEC, there is no context of the process
bool __in_hfa() load_driver(const char* pathname) {
    cmd_ctx_t* ctx = (cmd_ctx_t*)pvPortCalloc(1, sizeof(cmd_ctx_t));
    if (!ctx) return false;
    ctx->orig_cmd = copy_str(pathname);
    if (load_app(ctx)) {
        const bootb_ctx_t* const fns = ctx->pboot_ctx;
        const int rav = fns->req_ver_fn ? fns->req_ver_fn() : MIN_API_VERSION;
        if (rav > M_API_VERSION || rav < DRV_API_VERSION) {
            goutf("'%s' uses M-API v.%d, provided: %d\n", pathname, rav, M_API_VERSION);
        } else if ((uint32_t)fns->main_fn < SRAM_BASE) {
            goutf("Not enough SRAM for '%s'\n", pathname); // the code is executed while flash is written
        } else {
            if (fns->_init_fn) fns->_init_fn();
            const graphics_driver_t* prev = get_graphics_driver();
            if (fns->main_fn(0, 0) == 0 && get_graphics_driver() != prev && graphics_set_mode(graphics_get_default_mode())) {
                return true;
            }
            graphics_install_driver(0, 0, 0);
            graphics_set_mode(graphics_get_default_mode());
            goutf("'%s' is not started\n", pathname);
        }
    }
    remove_ctx(ctx);
    return false;
}

volatile bootb_sig_ptr_t bootb_sync_signal = NULL;
#if DEBUG_HEAP_SIZE
void vShowAlloc( void );
#endif

void __stdio_exit(void); // musl/__stdio_exit.c

void __in_hfa() exec_sync(cmd_ctx_t* ctx) {
    #if DEBUG_APP_LOAD
         goutf("orig_cmd: [%p] %s, pipe: [%p] ", ctx, ctx->orig_cmd, ctx->next);
         if (ctx->argc) {
            goutf("%d argc [", ctx->argc);
            for(int i = 0; i < ctx->argc; i++) {
                goutf("%s ", ctx->argv[i]);
            }
            goutf("]\n");
         } else {
            goutf("0 argc\n");
         }
    #endif
    const TaskHandle_t th = xTaskGetCurrentTaskHandle();
    vTaskSetThreadLocalStoragePointer(th, 0, ctx);

    bootb_ctx_t* bootb_ctx = ctx->pboot_ctx;
    #if DEBUG_APP_LOAD
    goutf("__required_m_api_verion: [%p]\n", bootb_ctx->req_ver_fn);
    #endif
    // Applications, which are written for the system API (they provide the version), may leave something for the kernel
    // (a font, for example), so in foreground only memory of libc applications is freed by the system
    if (ctx == get_cmd_startup_ctx()) ctx->own_allocs = !bootb_ctx->req_ver_fn;
    int rav = bootb_ctx->req_ver_fn ? bootb_ctx->req_ver_fn() : MIN_API_VERSION;
    #if DEBUG_APP_LOAD
    goutf("rav: %d\n", rav);
    #endif
    if (rav > M_API_VERSION) {
        goutf("Required by application '%s' M-API version %d is grater than provided (%d)\n",  ctx->argv[0], rav, M_API_VERSION);
        ctx->ret_code = -2;
        return;
    }
    if (rav < MIN_API_VERSION) { // unsupported earliest versions
        goutf("Application '%s' uses M-API version %d, that less than minimal required version: %d\n", ctx->argv[0], rav, MIN_API_VERSION);
        ctx->ret_code = -3;
        return;
    }
    bootb_ctx->_fini_ctx = 0;
    if (bootb_ctx->_init_fn) {
        bootb_ctx->_fini_ctx = bootb_ctx->_init_fn();
        #if DEBUG_APP_LOAD
        goutf("_init done: %p\n", bootb_ctx->_fini_ctx);
        #endif
    }
    #if DEBUG_APP_LOAD
    goutf("EXEC main: [%p]\n", bootb_ctx->main_fn);
    goutf("EXEC signal: [%p]\n", bootb_sync_signal);
    goutf("EXEC ctx->argc: %d\n", ctx->argc);
    #endif
    bootb_sync_signal = bootb_ctx->sig_fn;
    int res = bootb_ctx->main_fn ? bootb_ctx->main_fn(ctx->argc, ctx->argv) : -3;
    if (bootb_sync_signal == bootb_ctx->sig_fn) bootb_sync_signal = NULL; // it may belong to other application already
    #if DEBUG_APP_LOAD
    goutf("EXEC RET_CODE: %d -> _fini: %p(%p)\n", res, bootb_ctx->_fini_fn, bootb_ctx->_fini_ctx);
    #endif
    if (bootb_ctx->_fini_fn) {
        bootb_ctx->_fini_fn(bootb_ctx->_fini_ctx);
        #if DEBUG_APP_LOAD
        gouta("_fini done\n");
        #endif
    }
    __stdio_exit();
    ctx->ret_code = res;
}

// Handlers in the code of the application can't be called after its end
static bool __in_hfa() is_app_fn(const cmd_ctx_t* ctx, const void* fn) {
    if (!fn || !ctx->pboot_ctx || !ctx->pboot_ctx->sections) return false;
    for (node_t* n = ctx->pboot_ctx->sections->first; n; n = n->next) {
        const sect_entry_t* se = (const sect_entry_t*)n->data;
        if ((uint32_t)fn - (uint32_t)se->prg_addr < se->size) return true;
    }
    return false;
}

// The end of the current process. Its context is removed by the parent (or by exec), but if there is no parent, nobody
// can do it, except the process itself
void __in_hfa() finish_process(cmd_ctx_t* ctx) {
    if (is_app_fn(ctx, get_usb_detached_handler())) set_usb_detached_handler(0);
    if (is_app_fn(ctx, get_scancode_handler())) set_scancode_handler(0);
    if (is_app_fn(ctx, get_cp866_handler())) set_cp866_handler(0);
    if (is_app_fn(ctx, bootb_sync_signal)) bootb_sync_signal = NULL;
    const TaskHandle_t th = xTaskGetCurrentTaskHandle();
    for (size_t i = 1; i < pids->size; ++i) { // children, which are not waited, have no parent anymore
        vTaskSuspendAll();
        cmd_ctx_t* c = (cmd_ctx_t*)pids->p[i];
        bool zombie = false;
        if (c && c->parent_task == th) {
            c->parent_task = 0;
            c->ppid = 1; // assign to init proc
            zombie = c->stage == ZOMBIE;
        }
        xTaskResumeAll();
        if (zombie) remove_ctx(c);
    }
    vTaskSuspendAll();
    const TaskHandle_t parent = ctx->parent_task;
    if (parent) { // the context may be removed just after it
        ctx->task = 0;
        if (ctx->stage != PREPARED) ctx->stage = ZOMBIE; // waitpid() looks for it
        vTaskSetThreadLocalStoragePointer(th, 0, 0);
        xTaskNotifyGive(parent);
    }
    xTaskResumeAll();
    if (!parent) {
        remove_ctx(ctx);
        vTaskSetThreadLocalStoragePointer(th, 0, 0);
    }
    vTaskDelete( NULL );
    __unreachable();
}

void __in_hfa() assign_pid(cmd_ctx_t* ctx) {
    vTaskSuspendAll();
    size_t i = 2; // 0 - not a process, 1 - init, it may be temporary empty
    while (i < pids->size && pids->p[i]) ++i;
    if (i < pids->size) pids->p[i] = ctx;
    else i = array_push_back(pids, ctx);
    ctx->pid = i;
    xTaskResumeAll();
}

static void __in_hfa() vAppDetachedTask(void *pv) {
    cmd_ctx_t* ctx = (cmd_ctx_t*)pv;
    const TaskHandle_t th = xTaskGetCurrentTaskHandle();
    ctx->task = th;
    vTaskSetThreadLocalStoragePointer(th, 0, ctx); // __setsid() uses it
    assign_pid(ctx);
    ctx->pgid = 1; // like init is owner for detached tasks
    __setsid(); // ensure detached
    #if DEBUG_APP_LOAD
    goutf("vAppDetachedTask: %s [%p]\n", ctx->orig_cmd, ctx);
    #endif
    exec_sync(ctx);
    #if DEBUG_APP_LOAD
    goutf("vAppDetachedTask: [%p] <<<\n", ctx);
    #endif
    finish_process(ctx);
}

static void __in_hfa() vAppAttachedTask(void *pv) {
    cmd_ctx_t* ctx = (cmd_ctx_t*)pv;
    #if DEBUG_APP_LOAD
    goutf("vAppAttachedTask: %s [%p]\n", ctx->orig_cmd, ctx);
    #endif
    const TaskHandle_t th = xTaskGetCurrentTaskHandle();
    ctx->task = th;
    vTaskSetThreadLocalStoragePointer(th, 0, ctx);
    exec_sync(ctx);
    #if DEBUG_APP_LOAD
    goutf("vAppAttachedTask: [%p]->[%p] <<<\n", ctx, ctx->parent_task);
    #endif
    finish_process(ctx);
}

void __in_hfa() __exit(int status) {
    const TaskHandle_t th = xTaskGetCurrentTaskHandle();
    cmd_ctx_t* ctx = (cmd_ctx_t*)pvTaskGetThreadLocalStoragePointer(th, 0);
    if (ctx) {
        bootb_ctx_t* bootb_ctx = ctx->pboot_ctx;
        #if DEBUG_APP_LOAD
        goutf("EXEC RET_CODE: %d -> _fini: %p\n", status, bootb_ctx->_fini_ctx);
        #endif
        if (bootb_ctx->_fini_fn) {
            bootb_ctx->_fini_fn(bootb_ctx->_fini_ctx);
            #if DEBUG_APP_LOAD
            gouta("_fini done\n");
            #endif
        }
        __stdio_exit();
        ctx->ret_code = status;
        finish_process(ctx);
    }
    vTaskDelete( NULL );
    __unreachable();
}

void __in_hfa() exec(cmd_ctx_t* ctx) { // like init proc flow
    cmd_ctx_t* const first = ctx;
    do {
        pids->p[1] = ctx;
        cmd_ctx_t* pipe_ctx = ctx->next;
        #if DEBUG_APP_LOAD
        goutf("EXEC [%p]->[%p]\n", ctx, pipe_ctx);
        #endif
        if (ctx->detached) {
            cmd_ctx_t* ctxi = clone_ctx(ctx);
            ctxi->parent_task = 0;
            ctxi->ppid = 1; // like init
            #if DEBUG_APP_LOAD
            goutf("Clone ctx [%p]->[%p]\n", ctx, ctxi);
            #endif
            if (pdPASS != xTaskCreate(vAppDetachedTask, ctxi->argv[0], 1024/*x 4 = 4096*/, ctxi, configMAX_PRIORITIES - 1, NULL)) {
                goutf("Unable to start '%s'\n", ctxi->orig_cmd);
                remove_ctx(ctxi); // closes the pipe also
            }
            cleanup_ctx(ctx);
        } else {
            #if DEBUG_APP_LOAD
            goutf("ctx [%p]\n", ctx);
            #endif
            ctx->parent_task = xTaskGetCurrentTaskHandle();
            kbd_set_stdin_owner(ctx->pid);
            if (pdPASS == xTaskCreate(vAppAttachedTask, ctx->argv[0], 1024/*x 4 = 4096*/, ctx, configMAX_PRIORITIES - 1, NULL)) {
                #if DEBUG_APP_LOAD
                goutf("ctx [%p], ulTaskNotifyTake[%p]\n", ctx, ctx->parent_task);
                #endif
                ulTaskNotifyTake(pdTRUE, portMAX_DELAY); // the application delivers its signals itself, there they can finish this task only
            } else { // nobody will notify this task
                goutf("Unable to start '%s'\n", ctx->orig_cmd);
                ctx->stage = INVALIDATED;
            }
            #if DEBUG_APP_LOAD
            goutf("ctx [%p], ulTaskNotifyTake passed\n", ctx);
            #endif
            cleanup_bootb_ctx(ctx);
            // === child finished: cleanup global handlers (W/A safety net) ===
            set_usb_detached_handler(0);
            set_scancode_handler(0);
            set_cp866_handler(0);

            // === foreground stdin back to init/shell ===
            kbd_set_stdin_owner(1);
            /* ================================== */
            if (ctx->stage != PREPARED) { // it is expected cmd/cmd0 will prepare ctx for next run for application, in other case - cleanup ctx
                cleanup_ctx(ctx);
            }
            #if DEBUG_HEAP_SIZE
            {
                vShowAlloc();
                size_t free_sz = xPortGetFreeHeapSize();
                goutf(" free_sz: %d\n", free_sz);
            }
            #endif
            #if DEBUG_APP_LOAD
            goutf("EXEC [%p] <<\n", ctx);
            #endif
        }
        if (ctx != first) { // was created for the pipe
            pids->p[1] = first;
            remove_ctx(ctx);
        }
        ctx = pipe_ctx;
    } while(ctx);
}

void __in_hfa() mallocFailedHandler(size_t sz) {
    gouta("WARN: malloc failed\n");
    {
        HeapStats_t stat;
        vPortGetHeapStats(&stat);
        goutf(
            "Requested: %d (%dK)\n"
            "Heap memory: %d (%dK)\n"
            " available bytes total: %d (%dK)\n"
            "         largets block: %d (%dK)\n",
            sz, sz >> 10,
            configTOTAL_HEAP_SIZE + butter_psram_size, (configTOTAL_HEAP_SIZE + butter_psram_size) >> 10,
            stat.xAvailableHeapSpaceInBytes, stat.xAvailableHeapSpaceInBytes >> 10,
            stat.xSizeOfLargestFreeBlockInBytes, stat.xSizeOfLargestFreeBlockInBytes >> 10
        );
        goutf(
            "        smallest block: %d (%dK)\n"
            "           free blocks: %d\n"
            "    min free remaining: %d (%dK)\n"
            "           allocations: %d\n"
            "                 frees: %d\n",
            stat.xSizeOfSmallestFreeBlockInBytes, stat.xSizeOfSmallestFreeBlockInBytes >> 10,
            stat.xNumberOfFreeBlocks,
            stat.xMinimumEverFreeBytesRemaining, stat.xMinimumEverFreeBytesRemaining >> 10,
            stat.xNumberOfSuccessfulAllocations, stat.xNumberOfSuccessfulFrees
        );
    }
}

void __in_hfa() overflowHook( TaskHandle_t pxTask, char *pcTaskName ) {
    goutf("WARN: stack overflow on task: '%s'\n", pcTaskName);
}

#if MURM2
#define MOS_UF2_EXT ".m2p2"
#elif PICO_PC
#define MOS_UF2_EXT ".PCp2"
#elif PICO_DV
#define MOS_UF2_EXT ".DVp2"
#elif ZERO2
#define MOS_UF2_EXT ".z0p2"
#else
#define MOS_UF2_EXT ".m1p2"
#endif

array_t* /*of cmd_ctx_t*/ pids = 0;

void __in_hfa() vCmdTask(void *pv) {
    const TaskHandle_t th = xTaskGetCurrentTaskHandle();
    cmd_ctx_t* ctx = get_cmd_startup_ctx();
    ctx->ppid = 0;
    ctx->pid = 1; // like init proc
    ctx->pgid = 1;
    ctx->sid = 1;
    ctx->egid = 1;
    ctx->task = th;
    if (!pids) {
        pids = new_array_v(0, 0, 0);
        array_push_back(pids, 0); // pid == 0 has no ctx
        array_push_back(pids, ctx); // pid == 1 this ctx (init)
    }
    vTaskSetThreadLocalStoragePointer(th, 0, ctx);
    while(1) {
#if DEBUG_HEAP_SIZE
    {
        vShowAlloc();
        size_t free_sz = xPortGetFreeHeapSize();
        goutf(" free_sz: %d (before)\n", free_sz);
    }
#endif
        if (!ctx->argc && !ctx->argv) {
            ctx->argc = 1;
            ctx->argv = (char**)pvPortCalloc(2, sizeof(char*));
            char* comspec = get_ctx_var(ctx, "COMSPEC");
            ctx->argv[0] = copy_str(comspec);
            if(ctx->orig_cmd) vPortFree(ctx->orig_cmd);
            ctx->orig_cmd = copy_str(comspec);
        }
        // goutf("Lookup for: %s\n", ctx->orig_cmd);
        // goutf("be [%p]\n", xPortGetFreeHeapSize());
        bool b_exists = exists(ctx);
        // goutf("ae [%p]\n", xPortGetFreeHeapSize());
        if (b_exists) {
            size_t len = strlen(ctx->orig_cmd); // TODO: more than one?
            // goutf("Command found: %s\n", ctx->orig_cmd);
            if (len > 4 && 
                (strcmp(ctx->orig_cmd + len - 5, MOS_UF2_EXT) == 0 ||
                 strcmp(ctx->orig_cmd + len - 4, ".UF2") == 0 ||
                 strcmp(ctx->orig_cmd + len - 4, ".uf2") == 0
                )
            ) {
                if(load_firmware(ctx->orig_cmd)) { // TODO: by ctx
                    ctx->stage = LOAD;
                    vTaskSetThreadLocalStoragePointer(th, 0, ctx);
                    //run_app(ctx->orig_cmd);
                    int res = ((boota_ptr_t)M_OS_APP_TABLE_BASE)(ctx->orig_cmd); // TODO: 0 - 2nd page, what exactly page used by app?
                    // goutf("RET_CODE: %d\n", res);
                    ctx->stage = EXECUTED;
                    cleanup_ctx(ctx);
                } else {
                    goutf("Unable to execute command: '%s' (failed to load it)\n", ctx->orig_cmd);
                    ctx->stage = INVALIDATED;
                    goto e;
                }
            } else if(is_new_app(ctx)) {
                // gouta("Command has appropriate format\n");
                if (load_app(ctx)) {
                    // goutf("Load passed for: %s\n", ctx->orig_cmd);
                    exec(ctx);
                   // while(!__getch());
                    // goutf("Exec passed for: %s\n", ctx->orig_cmd);
                } else {
                    vTaskDelay(3000); // the screen may be redrawn by COMSPEC
                    ctx->stage = INVALIDATED;
                    goto e;
                }
            } else {
                goutf("Unable to execute command: '%s' (unknown format)\n", ctx->orig_cmd);
                ctx->stage = INVALIDATED;
                goto e;
            }
        } else {
            goutf("Illegal command: '%s'\n", ctx->orig_cmd);
            ctx->stage = INVALIDATED;
            goto e;
        }
        // repair system context
        ctx = get_cmd_startup_ctx();
        vTaskSetThreadLocalStoragePointer(th, 0, ctx);
        pids->p[1] = ctx;
        continue;
e:
        /* === RESET GLOBAL INPUT HANDLERS === */
        set_usb_detached_handler(0);
        set_scancode_handler(0);
        set_cp866_handler(0);
        /* ================================== */
        if (ctx->stage != PREPARED) { // it is expected cmd/cmd0 will prepare ctx for next run for application, in other case - cleanup ctx
            remove_pipe(ctx);
            cleanup_bootb_ctx(ctx);
            cleanup_ctx(ctx);
        }
    }
    vTaskDelete( NULL );
}

// support sygnal for current "sync_ctx" context only for now
void __in_hfa() app_signal(void) {
    if (bootb_sync_signal) bootb_sync_signal(15);
}

int __in_hfa() kill(uint32_t task_number) {
    configRUN_TIME_COUNTER_TYPE ulTotalRunTime, ulStatsAsPercentage;
    volatile UBaseType_t uxArraySize = uxTaskGetNumberOfTasks();
    TaskStatus_t *pxTaskStatusArray = pvPortMalloc( uxArraySize * sizeof( TaskStatus_t ) );
    uxArraySize = uxTaskGetSystemState( pxTaskStatusArray, uxArraySize, &ulTotalRunTime );
    int res = 0;
    for ( UBaseType_t x = 0; x < uxArraySize; x++ ) {
        if (pxTaskStatusArray[ x ].xTaskNumber == task_number) {
            res = 1;
            cmd_ctx_t* ctx = (cmd_ctx_t*) pvTaskGetThreadLocalStoragePointer(pxTaskStatusArray[ x ].xHandle, 0);
            if (ctx) {
                ctx->stage = SIGTERM_ST;
                if (ctx->pboot_ctx && ctx->pboot_ctx->sig_fn) {
                    ctx->pboot_ctx->sig_fn(15); // signal SIGTERM
                    res = 2;
                }
            } else {
                res = 3;
            }
            break;
        }
    }
    vPortFree( pxTaskStatusArray );
    return res;
}

void __not_in_flash_func(reboot_me)(void) {
    reboot_is_requested = true;
}

// initial state of resources already used by OS
static hardware_request_t zero_request = { 
    .watchdog = 1
     // TODO: fullfill other fields
};

bool register_driver(driver_api_t* da, hardware_request_t* hr) {
    if (hr->adcs & zero_request.adcs) return false;
    if (hr->alarms & zero_request.alarms) return false;
    if (hr->crypto && zero_request.crypto) return false;
    if (hr->dmas & zero_request.dmas) return false;
    if (hr->i2cs & zero_request.i2cs) return false;
    if (hr->irqs & zero_request.irqs) return false;
    if (hr->pios & zero_request.pios) return false;
    if (hr->pwms & zero_request.pwms) return false;
    if (hr->rng && zero_request.rng) return false;
    if (hr->rtc && zero_request.rtc) return false;
    if (hr->sms & zero_request.sms) return false;
    if (hr->spis & zero_request.spis) return false;
    if (hr->uarts & zero_request.uarts) return false;
    if (hr->usb && zero_request.usb) return false;
    if (hr->watchdog && zero_request.watchdog) return false;

    zero_request.adcs |= hr->adcs;
    zero_request.alarms |= hr->alarms;
    zero_request.crypto |= hr->crypto;
    zero_request.dmas |= hr->dmas;
    zero_request.i2cs |= hr->i2cs;
    zero_request.irqs |= hr->irqs;
    zero_request.pios |= hr->pios;
    zero_request.pwms |= hr->pwms;
    zero_request.rng |= hr->rng;
    zero_request.rtc |= hr->rtc;
    zero_request.sms |= hr->sms;
    zero_request.spis |= hr->spis;
    zero_request.uarts |= hr->uarts;
    zero_request.usb |= hr->usb;
    zero_request.watchdog |= hr->watchdog;

    if (hr->relative_pios) {
        // TODO: remap pins
    }

    // TODO:
    return true;
}

const hardware_request_t* drivers_info(void) {
    return &zero_request;
}
