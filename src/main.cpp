#include <cstdlib>
#include <cstring>
#include <pico.h>
#include <hardware/vreg.h>
#include <hardware/pwm.h>
#include <hardware/clocks.h>
#include <hardware/watchdog.h>
#include <hardware/structs/qmi.h>
#include <hardware/regs/sysinfo.h>
#include <pico/bootrom.h>
#include <pico/multicore.h>
#include <pico/stdlib.h>

#include "psram_spi.h"

#include "graphics.h"

extern "C" {
#include "ps2.h"
#include "ff.h"
#include "f_util.h"
#include "usb.h"
#include "FreeRTOS.h"
#include "task.h"
#include "hooks.h"

#include "tests.h"
#include "sys_table.h"
#include "portable.h"

#include "keyboard.h"
#include "cmd.h"
#include "hardfault.h"
#include "hardware/exception.h"
#include "ram_page.h"
#include "overclock.h"
#include "app.h"
#include "sound.h"
}

#include "nespad.h"

extern "C" uint32_t flash_size;;

/* Boot stage tracker: the reset button resets the MCU but keeps SRAM, so the stage the previous
   start reached survives in a no-init word and is reported on the next successful start. */
#define BOOT_STAGE_SIGN 0xB0070000u
enum boot_stage_t {
    BS_BEFORE_MAIN = 1, BS_VREG, BS_CLOCK, BS_PSRAM_QMI, BS_KEYBOARD, BS_NESPAD, BS_PSRAM_SPI,
    BS_SCHEDULER, BS_POST_INIT, BS_INPUT, BS_KBD_RESET, BS_MOUNT, BS_FIRMWARE, BS_CONFIG,
    BS_VIDEO_PINS, BS_VIDEO_CORE1, BS_VIDEO_READY, BS_CONFIG_CLOCK, BS_SOUND, BS_INFO, BS_DONE
};
static const char* const boot_stage_names[] = {
    "?", "before main", "vreg", "clock/flash timings", "QSPI PSRAM init", "keyboard init",
    "gamepad init", "SPI PSRAM init", "scheduler start", "post init", "boot keys", "keyboard reset",
    "SD mount", "firmware check", "config.sys", "video pins test", "video core1 start", "video ready",
    "config.sys CPU/VREG", "sound init", "info screen", "done"
};
// next to the boot magics at the end of RAM (0x2007FFF8/FC), the area known to survive a reset
#define boot_stage (*(volatile uint32_t*)(0x20000000 + (512 << 10) - 12))
static uint32_t prev_boot_stage = 0; // stage the previous start stopped at (0 - unknown / power on)
#define BOOT_STAGE(s) (boot_stage = BOOT_STAGE_SIGN | (s))
int flash_mhz = FLASH_FREQ_MHZ;
int psram_mhz = PSRAM_FREQ_MHZ;
uint new_flash_timings = 0;
uint new_psram_timings = 0;
extern "C" { extern uint default_stack; }
uint default_stack = 1024; // in 32-bit words

#include <hardware/structs/qmi.h>
#include <hardware/structs/xip.h>
extern "C" uint32_t butter_psram_size;
extern "C" { extern uint32_t BUTTER_PSRAM_GPIO; extern bool rp2350a; }
uint32_t BUTTER_PSRAM_GPIO = 0;
bool rp2350a = true;
#define MB16 (16ul << 20)
#define MB8 (8ul << 20)
#define MB4 (4ul << 20)
#define MB1 (1ul << 20)
volatile uint8_t* PSRAM_DATA = (uint8_t*)0x11000000;
inline static uint32_t __not_in_flash_func(_butter_psram_size)() {
    for(int i = MB8; i < MB16; ++i)
        PSRAM_DATA[i] = 16;
    for(int i = MB4; i < MB8; ++i)
        PSRAM_DATA[i] = 8;
    for(int i = MB1; i < MB4; ++i)
        PSRAM_DATA[i] = 4;
    for(int i = 0; i < MB1; ++i)
        PSRAM_DATA[i] = 1;
    uint32_t res = PSRAM_DATA[MB16 - 1];
    for (int i = MB16 - MB1; i < MB16; ++i) {
        if (res != PSRAM_DATA[i])
            return 0;
    }
    return res << 20;
}
// full QMI M1 (PSRAM) timing for the system clock: all fields depend on it (CLKDIV, RXDELAY and
// MAX_SELECT / MIN_DESELECT counted in system clocks), so it is recomputed on each clock change
static uint32_t __not_in_flash_func(psram_m1_timing)(int clock_hz) {
    // Using an rxdelay equal to the divisor isn't enough when running the APS6404 close to 133MHz.
    // So: don't allow running at divisor 1 above 100MHz (because delay of 2 would be too late),
    // and add an extra 1 to the rxdelay if the divided clock is > 100MHz (i.e. sys clock > 200MHz).
    const int max_psram_freq = psram_mhz * 1000000;
    int divisor = (clock_hz + max_psram_freq - 1) / max_psram_freq;
    if (divisor == 1 && clock_hz > 100000000) {
        divisor = 2;
    }
    int rxdelay = divisor;
    if (clock_hz / divisor > 100000000) {
        rxdelay += 1;
    }
    // - Max select must be <= 8us.  The value is given in multiples of 64 system clocks.
    // - Min deselect must be >= 18ns.  The value is given in system clock cycles - ceil(divisor / 2).
    const int clock_period_fs = 1000000000000000ll / clock_hz;
    const int max_select = (125 * 1000000) / clock_period_fs;  // 125 = 8000ns / 64
    const int min_deselect = (18 * 1000000 + (clock_period_fs - 1)) / clock_period_fs - (divisor + 1) / 2;
    return 1 << QMI_M1_TIMING_COOLDOWN_LSB |
           QMI_M1_TIMING_PAGEBREAK_VALUE_1024 << QMI_M1_TIMING_PAGEBREAK_LSB |
           max_select << QMI_M1_TIMING_MAX_SELECT_LSB |
           min_deselect << QMI_M1_TIMING_MIN_DESELECT_LSB |
           rxdelay << QMI_M1_TIMING_RXDELAY_LSB |
           divisor << QMI_M1_TIMING_CLKDIV_LSB;
}

void __no_inline_not_in_flash_func(psram_init)(uint cs_pin) {
    // Everything that lives in flash (clock_get_hz, 64-bit division) is done before the
    // direct mode: memory-mapped (XIP) accesses generate bus errors while it is enabled,
    // which used to hang the start randomly (depending on the XIP cache state and IRQs).

    const uint32_t m1_timing = psram_m1_timing(clock_get_hz(clk_sys));

    gpio_set_function(cs_pin, GPIO_FUNC_XIP_CS1);

    uint32_t irq = save_and_disable_interrupts(); // no IRQ handlers from flash in direct mode
    // Enable direct mode, PSRAM CS, clkdiv of 10.
    qmi_hw->direct_csr = 10 << QMI_DIRECT_CSR_CLKDIV_LSB | \
                               QMI_DIRECT_CSR_EN_BITS | \
                               QMI_DIRECT_CSR_AUTO_CS1N_BITS;
    while (qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS)
        ;

    // Enable QPI mode on the PSRAM
    const uint CMD_QPI_EN = 0x35;
    qmi_hw->direct_tx = QMI_DIRECT_TX_NOPUSH_BITS | CMD_QPI_EN;

    while (qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS)
        ;

    qmi_hw->m[1].timing = m1_timing;

    // Set PSRAM commands and formats
    qmi_hw->m[1].rfmt =
        QMI_M0_RFMT_PREFIX_WIDTH_VALUE_Q << QMI_M0_RFMT_PREFIX_WIDTH_LSB |\
        QMI_M0_RFMT_ADDR_WIDTH_VALUE_Q   << QMI_M0_RFMT_ADDR_WIDTH_LSB |\
        QMI_M0_RFMT_SUFFIX_WIDTH_VALUE_Q << QMI_M0_RFMT_SUFFIX_WIDTH_LSB |\
        QMI_M0_RFMT_DUMMY_WIDTH_VALUE_Q  << QMI_M0_RFMT_DUMMY_WIDTH_LSB |\
        QMI_M0_RFMT_DATA_WIDTH_VALUE_Q   << QMI_M0_RFMT_DATA_WIDTH_LSB |\
        QMI_M0_RFMT_PREFIX_LEN_VALUE_8   << QMI_M0_RFMT_PREFIX_LEN_LSB |\
        6                                << QMI_M0_RFMT_DUMMY_LEN_LSB;

    qmi_hw->m[1].rcmd = 0xEB;

    qmi_hw->m[1].wfmt =
        QMI_M0_WFMT_PREFIX_WIDTH_VALUE_Q << QMI_M0_WFMT_PREFIX_WIDTH_LSB |\
        QMI_M0_WFMT_ADDR_WIDTH_VALUE_Q   << QMI_M0_WFMT_ADDR_WIDTH_LSB |\
        QMI_M0_WFMT_SUFFIX_WIDTH_VALUE_Q << QMI_M0_WFMT_SUFFIX_WIDTH_LSB |\
        QMI_M0_WFMT_DUMMY_WIDTH_VALUE_Q  << QMI_M0_WFMT_DUMMY_WIDTH_LSB |\
        QMI_M0_WFMT_DATA_WIDTH_VALUE_Q   << QMI_M0_WFMT_DATA_WIDTH_LSB |\
        QMI_M0_WFMT_PREFIX_LEN_VALUE_8   << QMI_M0_WFMT_PREFIX_LEN_LSB;

    qmi_hw->m[1].wcmd = 0x38;

    // Disable direct mode
    qmi_hw->direct_csr = 0;
    restore_interrupts(irq);

    // Enable writes to PSRAM
    hw_set_bits(&xip_ctrl_hw->ctrl, XIP_CTRL_WRITABLE_M1_BITS);

    // detect a chip size
    butter_psram_size = _butter_psram_size();
}

// QMI timings for the given system clock (overclocking() sets them for the target one)
extern "C" void __not_in_flash() flash_timings_for(uint32_t khz) {
    if (!new_flash_timings) {
        const int max_flash_freq = flash_mhz * MHZ;
        const int clock_hz = khz * 1000;
        int divisor = (clock_hz + max_flash_freq - 1) / max_flash_freq;
        if (divisor == 1 && clock_hz > 100000000) {
            divisor = 2;
        }
        int rxdelay = divisor;
        if (clock_hz / divisor > 100000000) {
            rxdelay += 1;
        }
        qmi_hw->m[0].timing = 0x60007000 |
                            rxdelay << QMI_M0_TIMING_RXDELAY_LSB |
                            divisor << QMI_M0_TIMING_CLKDIV_LSB;
    } else {
        qmi_hw->m[0].timing = new_flash_timings;
    }
}

extern "C" void __not_in_flash() psram_timings_for(uint32_t khz) {
    if (new_psram_timings) {
        qmi_hw->m[1].timing = new_psram_timings;
    } else if (butter_psram_size) {
        qmi_hw->m[1].timing = psram_m1_timing(khz * 1000);
    }
}

// for the current system clock
void __not_in_flash() flash_timings() {
    flash_timings_for(get_overclocking_khz());
}

void __not_in_flash() psram_timings() {
    psram_timings_for(get_overclocking_khz());
}

void __no_inline_not_in_flash_func(psram_deinit)(uint cs_pin) {
    hw_clear_bits(&xip_ctrl_hw->ctrl, XIP_CTRL_WRITABLE_M1_BITS);
    qmi_hw->m[1].timing = 0;
    qmi_hw->m[1].rfmt   = 0;
    qmi_hw->m[1].rcmd   = 0;
    qmi_hw->m[1].wfmt   = 0;
    qmi_hw->m[1].wcmd   = 0;
    qmi_hw->direct_csr = 0;
    if (gpio_get_function(cs_pin) == GPIO_FUNC_XIP_CS1) {
        gpio_set_function(cs_pin, GPIO_FUNC_SIO);
    }
    butter_psram_size = 0;
}

static FATFS fs;
extern "C" FATFS* get_mount_fs() { // only one FS is supported for now
    return &fs;
}
static uint8_t link6 = 0xFF;
static int override_drv = -1;
static bool boot_drv_override = false; // by a key, DRIVER from config.sys is not used in this case
static bool drv_builtin_only = false; // [F8]: do not load a driver from the SD card
static int drv = DEFAULT_VIDEO_DRIVER;
extern "C" volatile bool reboot_is_requested;

void __time_critical_func(render_core)() {
    multicore_lockout_victim_init();
    // the interrupt of the video output is processed there, handler and channels are managed by the drivers on core#0
    irq_set_priority(DMA_IRQ_0, 0);
    irq_set_enabled(DMA_IRQ_0, true);
    while(!reboot_is_requested) {
        pcm_call();
        tight_loop_contents();
    }
    mos_prepare_reset();
    watchdog_enable(1, true);
    while(true) ;
    __unreachable();
}

static const char SD[] = "SD";
static const char CD[] = "CD"; // current directory 
static const char BASE[] = "BASE"; 
static const char MOS[] = "MOS2"; 
static const char TEMP[] = "TEMP"; 
static const char PATH[] = "PATH"; 
static const char SWAP[] = "SWAP"; 
static const char COMSPEC[] = "COMSPEC"; 
static const char ctmp[] = "/tmp"; 
static const char ccmd[] = "/mos2/cmd";

static bool skip_firmware = false;
static int gmode = -1; // GMODE= from config.sys, it is set after the start of the video; -1 - the default mode of the driver
static FRESULT swap_res = FR_OK; // it is shown by info()
static char* config_buff = 0; // content of config.sys, these values point to it, they are used after the start of the video:
static const char* swap_cfg = 0;
static const char* driver_file = 0;

static void __always_inline check_firmware() {
    if (skip_firmware
//    || (
//         ((uint32_t*)ZERO_BLOCK_ADDRESS)[1023] != 0x3836d91a &&
//         ((uint32_t*)ZERO_BLOCK_ADDRESS)[1023] != 0x3836d91b
//       )
    ) return;
    FIL f;
    if(f_open(&f, FIRMWARE_MARKER_FN, FA_READ) == FR_OK) {
        f_close(&f);
        f_unmount(SD);
        *(uint32_t*)(0x20000000 + (512 << 10) - 8) = 0x383da910; // magic 3
        mos_prepare_reset();
        watchdog_enable(100, false);
        while(1);
        __unreachable();
    }
}

inline static void unlink_firmware() {
    f_unlink(FIRMWARE_MARKER_FN);
}

static cmd_ctx_t* set_default_vars() {
    cmd_ctx_t* ctx = get_cmd_startup_ctx();
    set_ctx_var(ctx, BASE, MOS);
    set_ctx_var(ctx, TEMP, ctmp);
    set_ctx_var(ctx, COMSPEC, ccmd);
    return ctx;
}

static char* open_config(UINT* pbr) {
    FILINFO* pfileinfo = (FILINFO*)pvPortMalloc(sizeof(FILINFO));
    size_t file_size = 0;
    const char* cfn = "/config.sys";
    if (f_stat(cfn, pfileinfo) != FR_OK || (pfileinfo->fattrib & AM_DIR)) {
        cfn = "/mos2/config.sys";
        if (f_stat(cfn, pfileinfo) != FR_OK || (pfileinfo->fattrib & AM_DIR)) {
            vPortFree(pfileinfo);
            return 0;
        } else {
            file_size = (size_t)pfileinfo->fsize & 0xFFFFFFFF;
        }
    } else {
        file_size = (size_t)pfileinfo->fsize & 0xFFFFFFFF;
    }
    vPortFree(pfileinfo);

    FIL* pf = (FIL*)pvPortMalloc(sizeof(FIL));
    if(f_open(pf, cfn, FA_READ) != FR_OK) {
        vPortFree(pf);
        return 0;
    }
    char* buff = (char*)pvPortCalloc(file_size + 1, 1);
    if (f_read(pf, buff, file_size, pbr) != FR_OK) {
        goutf("Failed to read config.sys\n");
        vPortFree(buff);
        buff = 0;
    }
    f_close(pf);
    vPortFree(pf);
    return buff;
}

static void load_config_sys() {
    cmd_ctx_t* ctx = set_default_vars();
    swap_cfg = "/tmp/pagefile.sys";
    bool b_base = false;
    bool b_temp = false;
    const char* cd = MOS; // to be set at the end, all of directories in the config.sys are counted from the root
    UINT br;
    char* buff = config_buff = open_config(&br);
    if (buff) {
        const char* end = buff + br;
        for (char *t = buff, *next; t < end; t = next) { // KEY=value
            for (next = t; *next && *next != '\r' && *next != '\n'; ++next);
            *next++ = 0;
            char* v = strchr(t, '=');
            if (!v || !v[1]) continue;
            *v++ = 0;
            if (strcmp(t, PATH) == 0) {
                set_ctx_var(ctx, PATH, v);
            } else if (strcmp(t, TEMP) == 0) {
                set_ctx_var(ctx, TEMP, v);
                f_mkdir(v);
                b_temp = true;
            } else if (strcmp(t, COMSPEC) == 0) {
                set_ctx_var(ctx, COMSPEC, v);
            } else if (strcmp(t, SWAP) == 0) {
                swap_cfg = v;
            } else if (strcmp(t, "GMODE") == 0) { // TODO: FONT
                if (*v >= '0' && *v <= '9') gmode = atoi(v);
            } else if (strcmp(t, "DRIVER") == 0) {
                // name of the output or a file
                static const struct { const char* name; int drv; } outputs[] = {
                    { "VGA", VGA_DRV }, { "HDMI", HDMI_DRV }, { "RGB", RGB_DRV }, { "SOFTTV", SOFTTV_DRV }, { "TFT", TFT_DRV }
                };
                int output = 0;
                for (const auto& o: outputs) {
                    if (strcmp(v, o.name) == 0) output = o.drv;
                }
                if (!output) driver_file = v;
                else if (!boot_drv_override) override_drv = output;
            } else if (strcmp(t, "TV") == 0) { // system of the software composite
                if (strcmp(v, "PAL") == 0) tv_set_pal(true);
            } else if (strcmp(t, "CPU") == 0) {
                int cpu = atoi(v);
                if (cpu > 123 && cpu < 1000) {
                    set_overclocking(cpu * 1000); // target, applied with the voltage at the end
                }
            } else if (strcmp(t, "VREG") == 0) {
                // core voltage: "1.60" (V), "1600" (mV), "AUTO" or an old style vreg_voltage index
                set_vreg_mv(parse_vreg_mv(v));
            } else if (!new_flash_timings && strcmp(t, "FLASH") == 0) {
                int new_flash_mhz = atoi(v);
                if (flash_mhz != new_flash_mhz) {
                    flash_mhz = new_flash_mhz;
                    flash_timings();
                }
            } else if (strcmp(t, "FLASH_T") == 0) {
                char *endptr;
                new_flash_timings = (uint)strtol(v, &endptr, 16);
                if (*endptr == 0 && qmi_hw->m[0].timing != new_flash_timings) {
                    flash_timings();
                }
            } else if (!new_psram_timings && strcmp(t, "PSRAM") == 0) {
                int new_psram_mhz = atoi(v);
                if (psram_mhz != new_psram_mhz) {
                    psram_mhz = new_psram_mhz;
                    psram_timings();
                }
            } else if (strcmp(t, "PSRAM_T") == 0) {
                char *endptr;
                new_psram_timings = (uint)strtol(v, &endptr, 16);
                if (*endptr == 0 && qmi_hw->m[1].timing != new_psram_timings) {
                    psram_timings();
                }
            } else if (strcmp(t, "STACK") == 0) {
                set_ctx_var(ctx, "STACK", v);
                default_stack = atoi(v) >> 2;
            } else if (strcmp(t, BASE) == 0) {
                set_ctx_var(ctx, BASE, v);
                f_mkdir(v);
                b_base = true;
            } else if (strcmp(t, CD) == 0) {
                cd = v;
                f_mkdir(v);
            } else {
                set_ctx_var(ctx, t, v);
            }
        }
    }
    set_ctx_var(ctx, CD, cd);
    if (!b_temp) f_mkdir(ctmp);
    if (!b_base) f_mkdir(MOS);
    // CPU= / VREG= are applied by vPostInit after the video is started (see there)
}

const char mRP2350[] = "Murmulator (RP2350";
const char mOSV[] = ") OS v." MOS_VERSION_STR;

#ifdef DEBUG_VGA
extern "C" char vga_dbg_msg[1024];
#endif

extern "C" void show_logo(bool with_top) {
    uint32_t w = get_console_width();
    uint32_t y = get_console_height() - 1;
    uint32_t sz = sizeof(mRP2350) + sizeof(mOSV) - 1;
    uint32_t sps = (w - sz) / 2;

    for(uint32_t x = 0; x < w; ++x) {
        if(with_top) draw_text(" ", x, 0, 13, 1);
        draw_text(" ", x, y, 13, 1);
    }
    if(with_top) {
        draw_text(mRP2350, sps, 0, 13, 1);
        draw_text(rp2350a ? "A" : "B", sps + sizeof(mRP2350) - 1, 0, 13, 1);
        draw_text(mOSV, sps + sizeof(mRP2350), 0, 13, 1);
    }
    draw_text(mRP2350, sps, y, 13, 1);
    draw_text(rp2350a ? "A" : "B", sps + sizeof(mRP2350) - 1, y, 13, 1);
    draw_text(mOSV, sps + sizeof(mRP2350), y, 13, 1);
    graphics_set_con_color(7, 0); // TODO: config
}


// connection is possible 00->00 (external pull down)
static int __in_hfa() test_0000_case(uint32_t pin0, uint32_t pin1, int res) {
    gpio_init(pin0);
    gpio_set_dir(pin0, GPIO_OUT);
    sleep_ms(33);
    gpio_put(pin0, 1);

    gpio_init(pin1);
    gpio_set_dir(pin1, GPIO_IN);
    gpio_pull_down(pin1); /// external pulled down (so, just to ensure)
    sleep_ms(33);
    if ( gpio_get(pin1) ) { // 1 -> 1, looks really connected
        res |= (1 << 5) | 1;
    }
    gpio_deinit(pin0);
    gpio_deinit(pin1);
    return res;
}

// connection is possible 01->01 (no external pull up/down)
static int __in_hfa() test_0101_case(uint32_t pin0, uint32_t pin1, int res) {
    gpio_init(pin0);
    gpio_set_dir(pin0, GPIO_OUT);
    sleep_ms(33);
    gpio_put(pin0, 1);

    gpio_init(pin1);
    gpio_set_dir(pin1, GPIO_IN);
    gpio_pull_down(pin1);
    sleep_ms(33);
    if ( gpio_get(pin1) ) { // 1 -> 1, looks really connected
        res |= (1 << 5) | 1;
    }
    gpio_deinit(pin0);
    gpio_deinit(pin1);
    return res;
}

// connection is possible 11->11 (externally pulled up)
static int __in_hfa() test_1111_case(uint32_t pin0, uint32_t pin1, int res) {
    gpio_init(pin0);
    gpio_set_dir(pin0, GPIO_OUT);
    sleep_ms(33);
    gpio_put(pin0, 0);

    gpio_init(pin1);
    gpio_set_dir(pin1, GPIO_IN);
    gpio_pull_up(pin1); /// external pulled up (so, just to ensure)
    sleep_ms(33);
    if ( !gpio_get(pin1) ) { // 0 -> 0, looks really connected
        res |= 1;
    }
    gpio_deinit(pin0);
    gpio_deinit(pin1);
    return res;
}

static int __in_hfa() testPins(uint32_t pin0, uint32_t pin1) {
    int res = 0b000000;
#if PICO_RP2350
    /// do not try to test butter psram this way
    if (BUTTER_PSRAM_GPIO) {
        if (pin0 == BUTTER_PSRAM_GPIO || pin1 == BUTTER_PSRAM_GPIO) return res;
    }
    if (pin0 == 23 || pin1 == 23) return res; // SMPS Power
    if (pin0 == 24 || pin1 == 24) return res; // VBus sense
    if (pin0 == 25 || pin1 == 25) return res; // LED
#endif
    // try pull down case (passive)
    gpio_init(pin0);
    gpio_set_dir(pin0, GPIO_IN);
    gpio_pull_down(pin0);
    gpio_init(pin1);
    gpio_set_dir(pin1, GPIO_IN);
    gpio_pull_down(pin1);
    sleep_ms(33);
    int pin0vPD = gpio_get(pin0);
    int pin1vPD = gpio_get(pin1);
    gpio_deinit(pin0);
    gpio_deinit(pin1);
    /// the same for pull_down state, try pull up case (passive)
    gpio_init(pin0);
    gpio_set_dir(pin0, GPIO_IN);
    gpio_pull_up(pin0);
    gpio_init(pin1);
    gpio_set_dir(pin1, GPIO_IN);
    gpio_pull_up(pin1);
    sleep_ms(33);
    int pin0vPU = gpio_get(pin0);
    int pin1vPU = gpio_get(pin1);
    gpio_deinit(pin0);
    gpio_deinit(pin1);

    res = (pin0vPD << 4) | (pin0vPU << 3) | (pin1vPD << 2) | (pin1vPU << 1);

    if (pin0vPD == 1) {
        if (pin0vPU == 1) { // pin0vPD == 1 && pin0vPU == 1
            if (pin1vPD == 1) { // pin0vPD == 1 && pin0vPU == 1 && pin1vPD == 1
                if (pin1vPU == 1) { // pin0vPD == 1 && pin0vPU == 1 && pin1vPD == 1 && pin1vPU == 1
                    // connection is possible 11->11 (externally pulled up)
                    return test_1111_case(pin0, pin1, res);
                } else { // pin0vPD == 1 && pin0vPU == 1 && pin1vPD == 1 && pin1vPU == 0
                    // connection is impossible
                    return res;
                }
            } else { // pin0vPD == 1 && pin0vPU == 1 && pin1vPD == 0
                if (pin1vPU == 1) { // pin0vPD == 1 && pin0vPU == 1 && pin1vPD == 0 && pin1vPU == 1
                    // connection is impossible
                    return res;
                } else { // pin0vPD == 1 && pin0vPU == 1 && pin1vPD == 0 && pin1vPU == 0
                    // connection is impossible
                    return res;
                }
            }
        } else {  // pin0vPD == 1 && pin0vPU == 0
            if (pin1vPD == 1) { // pin0vPD == 1 && pin0vPU == 0 && pin1vPD == 1
                if (pin1vPU == 1) { // pin0vPD == 1 && pin0vPU == 0 && pin1vPD == 1 && pin1vPU == 1
                    // connection is impossible
                    return res;
                } else { // pin0vPD == 1 && pin0vPU == 0 && pin1vPD == 1 && pin1vPU == 0
                    // connection is possible 10->10 (pulled up on down, and pulled down on up?)
                    return res |= (1 << 5) | 1; /// NOT SURE IT IS POSSIBLE TO TEST SUCH CASE (TODO: think about real cases)
                }
            } else { // pin0vPD == 1 && pin0vPU == 0 && pin1vPD == 0
                if (pin1vPU == 1) { // pin0vPD == 1 && pin0vPU == 0 && pin1vPD == 0 && pin1vPU == 1
                    // connection is impossible
                    return res;
                } else { // pin0vPD == 1 && pin0vPU == 0 && pin1vPD == 0 && pin1vPU == 0
                    // connection is impossible
                    return res;
                }
            }
        }
    } else { // pin0vPD == 0
        if (pin0vPU == 1) { // pin0vPD == 0 && pin0vPU == 1
            if (pin1vPD == 1) { // pin0vPD == 0 && pin0vPU == 1 && pin1vPD == 1
                if (pin1vPU == 1) { // pin0vPD == 0 && pin0vPU == 1 && pin1vPD == 1 && pin1vPU == 1
                    // connection is impossible
                    return res;
                } else { // pin0vPD == 0 && pin0vPU == 1 && pin1vPD == 1 && pin1vPU == 0
                    // connection is impossible
                    return res;
                }
            } else { // pin0vPD == 0 && pin0vPU == 1 && pin1vPD == 0
                if (pin1vPU == 1) { // pin0vPD == 0 && pin0vPU == 1 && pin1vPD == 0 && pin1vPU == 1
                    // connection is possible 01->01 (no external pull up/down)
                    return test_0101_case(pin0, pin1, res);
                } else { // pin0vPD == 0 && pin0vPU == 1 && pin1vPD == 0 && pin1vPU == 0
                    // connection is impossible
                    return res;
                }
            }
        } else {  // pin0vPD == 0 && pin0vPU == 0
            if (pin1vPD == 1) { // pin0vPD == 0 && pin0vPU == 0 && pin1vPD == 1
                if (pin1vPU == 1) { // pin0vPD == 0 && pin0vPU == 0 && pin1vPD == 1 && pin1vPU == 1
                    // connection is impossible
                    return res;
                } else { // pin0vPD == 0 && pin0vPU == 0 && pin1vPD == 1 && pin1vPU == 0
                    // connection is impossible
                    return res;
                }
            } else { // pin0vPD == 0 && pin0vPU == 0 && pin1vPD == 0
                if (pin1vPU == 1) { // pin0vPD == 0 && pin0vPU == 0 && pin1vPD == 0 && pin1vPU == 1
                    // connection is impossible
                    return res;
                } else { // pin0vPD == 0 && pin0vPU == 0 && pin1vPD == 0 && pin1vPU == 0
                    // connection is possible 00->00 (externally pulled down)
                    return test_0000_case(pin0, pin1, res);
                }
            }
        }
    }
    return res;
}

// testPins leaves pull-ups/downs on the tested pins (gpio_deinit does not reset pulls), which
// disturbs the HDMI differential pairs: return them to a clean hi-Z state before the driver starts
static void __in_hfa() release_tested_pin(uint32_t pin) {
    gpio_init(pin);
    gpio_set_dir(pin, GPIO_IN);
    gpio_disable_pulls(pin);
}

static void __in_hfa() startup_vga(void) {
    BOOT_STAGE(BS_VIDEO_PINS);
    link6 = testPins(VGA_BASE_PIN, VGA_BASE_PIN + 1);
    release_tested_pin(VGA_BASE_PIN);
    release_tested_pin(VGA_BASE_PIN + 1);
    if (override_drv >= 0) {
        drv = override_drv;
    } else {
        if (link6 == 0 || link6 == 0x1F) {
            drv = VGA_DRV;
        } else {
            drv = HDMI_DRV;
        #ifdef TFT
            uint8_t link9 = testPins(VGA_BASE_PIN + 3, VGA_BASE_PIN + 4);
            release_tested_pin(VGA_BASE_PIN + 3);
            release_tested_pin(VGA_BASE_PIN + 4);
            bool pio9PD = !!(link9 & 0b010000);
            bool pio9PU = !!(link9 & 0b001000);
            if (!pio9PD && !pio9PU) drv = TFT_DRV;
        #endif
        }
    }
#ifndef TFT
    if (drv == TFT_DRV) drv = DEFAULT_VIDEO_DRIVER;
#endif
#ifdef HDMI_ONLY
    // VGA and RGB are not wired on these boards, but the pin auto-detection, a key or DRIVER= may select them
    if (drv != TFT_DRV || override_drv != TFT_DRV) drv = HDMI_DRV;
#endif
    BOOT_STAGE(BS_VIDEO_CORE1);
    graphics_init(drv);
    graphics_set_mode(graphics_get_default_mode());
    multicore_launch_core1(render_core);
    vTaskDelay(300);
    BOOT_STAGE(BS_VIDEO_READY);
}

static void __in_hfa() start_screen(void) {
    show_logo(true);
    graphics_set_con_pos(0, 1);
}

// The built-in driver has only one text mode, other modes are provided by the driver from the SD card.
// The built-in one stays in case of any error
static void __in_hfa() load_video_driver(void) {
    if (drv_builtin_only) return;
    const char* name = boot_drv_override ? 0 : driver_file;
    const bool by_output = !name;
    if (by_output) {
        name = drv == HDMI_DRV ? "/mos2/hdmi.drv" : drv == RGB_DRV ? "/mos2/rgb.drv" :
               drv == SOFTTV_DRV ? "/mos2/softtv.drv" :
               drv == TFT_DRV ? "/mos2/tft.drv" : "/mos2/vga.drv";
    }
    FILINFO* fno = (FILINFO*)pvPortMalloc(sizeof(FILINFO));
    const bool found = fno && f_stat(name, fno) == FR_OK;
    vPortFree(fno);
    if (found && load_driver(name)) {
        start_screen();
        return;
    }
    goutf(found ? "%s: error, the built-in video driver is used\n" : "%s is not found, the built-in video driver is used\n", name);
    if (found || !by_output) vTaskDelay(3000); // the screen may be redrawn by COMSPEC
}

void __in_hfa() info(bool with_sd) {
    uint32_t ram32 = 520 << 10;// get_cpu_ram_size();
    uint8_t rx[4];
    get_cpu_flash_jedec_id(rx);
    flash_size = (1 << rx[3]);
    goutf("CPU: RP2350%c %d MHz\n"
          "SRAM %d KB\n"
          "FLASH %d MB; JEDEC ID: %02X-%02X-%02X-%02X (max %d MHz, [T%p])\n",
          rp2350a ? 'A' : 'B',
          get_overclocking_khz() / 1000,
          ram32 >> 10,
          flash_size >> 20, rx[0], rx[1], rx[2], rx[3], flash_mhz, qmi_hw->m[0].timing
    );
    if (butter_psram_size) {
        goutf("Butter-PSRAM %d MB on GPIO%d (max %d MHz, [T%p])\n",
              butter_psram_size >> 20, BUTTER_PSRAM_GPIO, psram_mhz, qmi_hw->m[1].timing
        );
    }
    if (!butter_psram_size || BUTTER_PSRAM_GPIO == 47) {
        uint32_t psram32 = psram_size();
        if (psram32) {
            uint8_t rx8[8];
            psram_id(rx8);
            if (psram32) {
                goutf("Murm-PSRAM %d MB; MF ID: %02x; KGD: %02x; EID: %02X%02X-%02X%02X-%02X%02X\n",
                    psram32 >> 20, rx8[0], rx8[1], rx8[2], rx8[3], rx8[4], rx8[5], rx8[6], rx8[7]
                );
            }
        }
    }
    goutf("MOS API v.%d (min v.%d)\n", M_API_VERSION, MIN_API_VERSION);
    if (!with_sd) {
        goutf("\n");
        return;
    }
    FATFS* fs = get_mount_fs();
    goutf("SDCARD %d FATs; %d free clusters (%d KB each)\n",
          fs->n_fats, f_getfree32(fs), fs->csize >> 1
    );
    if (swap_size()) {
        goutf("SWAP %d KB; RAM: %d x %d bytes\n", swap_size() >> 10, swap_pages(), swap_page_size());
    } else if (swap_res != FR_OK) {
        goutf("SWAP is off: %s (%d)\n", FRESULT_str(swap_res), swap_res);
    }
    goutf("VRAM %d KB; video mode: %d x %d x %d bit\n",
          get_buffer_size() >> 10, get_screen_width(), get_screen_height(), get_console_bitness()
    );
#ifdef HDMI
    FIL f;
    f_open(&f, "/mos2/vga_hdmi_detect.code", FA_WRITE | FA_CREATE_ALWAYS);
    UINT bw;
    char buf[32];
    snprintf(buf, 32, "VGA/HDMI detect code: %02Xh\n", link6);
    gouta(buf);
    f_write(&f, buf, strlen(buf), &bw);
    f_close(&f);
#endif
    gouta("\n");
}

void usb_on_boot() {
    #if !HID
    usb_driver(true);
    for(;;) { vTaskDelay(10); }
    #endif
}

void caseF10(void) {
    if (FR_OK == f_mount(&fs, SD, 1)) {
        FIL f;
        link_firmware(&f, "unknown");
    }
    mos_prepare_reset();
    watchdog_enable(1, false);
    while(1);
}

void caseF12(void) {
    if (FR_OK == f_mount(&fs, SD, 1)) {
        unlink_firmware();
    }
    mos_prepare_reset();
    reset_usb_boot(0, 0);
    while(1);
}

static bool __in_hfa() select_boot_video_driver(unsigned slot) {
    static const uint8_t outputs[] = {
        VGA_DRV,
        HDMI_DRV,
#ifdef TFT
        TFT_DRV,
#endif
        RGB_DRV,
        SOFTTV_DRV,
        SOFTTV_DRV // PAL
    };
    if (slot >= sizeof(outputs)) return false;
    override_drv = outputs[slot];
    tv_set_pal(slot == sizeof(outputs) - 1);
    boot_drv_override = true;
    return true;
}

struct input_bits_t {
    bool a: true;
    bool b: true;
    bool select: true;
    bool start: true;
    bool up: true;
    bool down: true;
    bool left: true;
    bool right: true;
};

input_bits_t gamepad1_bits = { false, false, false, false, false, false, false, false };

kbd_state_t* __in_hfa() process_input_on_boot() {
    char* y = (char*)0x20000000 + (512 << 10) - 4;
	bool magicUnlink = (y[0] == 0xFF && y[1] == 0x0F && y[2] == 0xF0 && y[3] == 0x17);
    if (magicUnlink) {
        *y++ = 0; *y++ = 0; *y++ = 0; *y++ = 0;
    }
    vTaskDelay(20);
    // the first gamepad sample was taken by nespad_begin, drop it and use a fresh one
    nespad_read();
    vTaskDelay(2);
    nespad_read();
    kbd_state_t* ks = get_kbd_state();
    for(int i = 0; i < 1000; ++i) {
        uint8_t sc = ks->input & 0xFF;
        if ( sc == 1 /* Esc */) {
            skip_firmware = true;
            break;
        }
        if (sc >= 0x02 && sc <= 0x07) { // top-row 1, 2, 3, 4, 5, 6
            if (select_boot_video_driver((unsigned)(sc - 0x02))) {
                break;
            }
        }
        if ( (nespad_state & DPAD_START) && (nespad_state & DPAD_SELECT) ||
             (gamepad1_bits.start && gamepad1_bits.select) ||
             (sc ==0x44) /*F10*/ 
        ) {
            caseF10();
        }
        // F12 or ENTER or START Boot to USB FIRMWARE UPDATE mode
        if ((nespad_state & DPAD_START) || gamepad1_bits.start || (sc == 0x58) /*F12*/ || (sc == 0x1C) /*ENTER*/) {
            caseF12();
        }
        // F11 or SPACE or SELECT unlink prev uf2 firmware
        if (magicUnlink || (nespad_state & DPAD_SELECT) || gamepad1_bits.select || (sc == 0x57) /*F11*/  || (sc == 0x39) /*SPACE*/) {
            if (FR_OK == f_mount(&fs, SD, 1)) {
                if ((nespad_state & DPAD_B) || gamepad1_bits.b) {
                    usb_on_boot();
                }
                unlink_firmware(); // return to M-OS
                break;
            }
        } else if (sc == 0x47 /*HOME*/ && FR_OK == f_mount(&fs, SD, 1)) {
            usb_on_boot();
        }
        // DPAD A/TAB start with HDMI, if default is VGA, and vice versa
        if ((nespad_state & DPAD_A) || gamepad1_bits.a || (sc == 0x0F) /*TAB*/) {
            select_boot_video_driver(1);
            break;
        }
        // DPAD B start with VGA, if default is TV
        if ((nespad_state & DPAD_B) || gamepad1_bits.b) {
            select_boot_video_driver(0);
            break;
        }
        if (sc == 0x42 /*F8*/) {
            drv_builtin_only = true; // an output may be selected too
        } else if (sc != 0) {
            break;
        }
        vTaskDelay(2);
        nespad_read();
    }
    return ks;
}

const char* mount_os() {
    if (FR_OK != f_mount(&fs, SD, 1)) {
        return "SD Card not inserted or SD Card error!\nInsert the card to continue...\n";
    }
    FILINFO fno;
    if ((FR_OK != f_stat(ccmd, &fno)) || (fno.fattrib & AM_DIR)) {
        return "/mos2/cmd file is not found!\nPls. copy MOS folder to your SDCARD...\n";
    }
    return 0;
}

void test_cycle(kbd_state_t* ks) {
    uint32_t last_input = ks->input;
    uint8_t last_nespad_state = nespad_state;
    uint8_t last_nespad_state2 = nespad_state2;
    input_bits_t last_gamepad1_bits = gamepad1_bits;
    TickType_t next_sd_probe = xTaskGetTickCount() + pdMS_TO_TICKS(1000);

    while (true) {
        nespad_read();
        int y = graphics_con_y();
        goutf("Scancodes tester: %Xh   \n", ks->input);
        if (!nespad_state || nespad_state == 0xFF) nespad_state = *(uint8_t*)&gamepad1_bits;
        goutf("Joysticks' states: %02Xh %02Xh\n", nespad_state, nespad_state2);

        TickType_t now = xTaskGetTickCount();
        bool input_event = ks->input != last_input ||
                           nespad_state != last_nespad_state ||
                           nespad_state2 != last_nespad_state2 ||
                           gamepad1_bits.a != last_gamepad1_bits.a ||
                           gamepad1_bits.b != last_gamepad1_bits.b ||
                           gamepad1_bits.select != last_gamepad1_bits.select ||
                           gamepad1_bits.start != last_gamepad1_bits.start ||
                           gamepad1_bits.up != last_gamepad1_bits.up ||
                           gamepad1_bits.down != last_gamepad1_bits.down ||
                           gamepad1_bits.left != last_gamepad1_bits.left ||
                           gamepad1_bits.right != last_gamepad1_bits.right;
        if (input_event || (int32_t)(now - next_sd_probe) >= 0) {
            if (!mount_os()) {
                return;
            }
            next_sd_probe = now + pdMS_TO_TICKS(1000);
        }

        last_input = ks->input;
        last_nespad_state = nespad_state;
        last_nespad_state2 = nespad_state2;
        last_gamepad1_bits = gamepad1_bits;

        vTaskDelay(50);
        graphics_set_con_pos(0, y);
    }
}

void __in_hfa() init(void) {
    gpio_init(PICO_DEFAULT_LED_PIN);
    gpio_set_dir(PICO_DEFAULT_LED_PIN, GPIO_OUT);

    BOOT_STAGE(BS_VREG);
    // core voltage by frequency, flash timings and the clock in the safe order
    overclocking();
    BOOT_STAGE(BS_CLOCK);
    if (get_overclocking_khz() != OVERCLOCKING * 1000) { // not achievable: keep a known good one
        set_overclocking(252000);
        overclocking();
    }
    rp2350a = (*((io_ro_32*)(SYSINFO_BASE + SYSINFO_PACKAGE_SEL_OFFSET)) & 1);
#ifdef MURM2
    BUTTER_PSRAM_GPIO = rp2350a ?  8 : 47;
#elif ZERO2
    BUTTER_PSRAM_GPIO = 47;
#else
    BUTTER_PSRAM_GPIO = rp2350a ? 19 : 47;
#endif
    BOOT_STAGE(BS_PSRAM_QMI);
    psram_init(BUTTER_PSRAM_GPIO);
    BOOT_STAGE(BS_KEYBOARD);
    keyboard_init();
    BOOT_STAGE(BS_NESPAD);
#ifdef NES_GPIO_CLK
    nespad_begin(clock_get_hz(clk_sys) / 1000, NES_GPIO_CLK, NES_GPIO_DATA, NES_GPIO_LAT);
#endif
    if (!butter_psram_size || BUTTER_PSRAM_GPIO == 47) {
        BOOT_STAGE(BS_PSRAM_SPI);
        init_psram();
    }
}

// the previous start was interrupted (reset button) before it finished: tell where it stopped
static const char* const clock_substage_names[] = {
    "", "core voltage", "flash/PSRAM timings", "PLL", "peripherals reclock", "video reclock", "audio reclock"
};

// the previous start was interrupted (reset button) before it finished: tell where it stopped;
// shown on the "insert SD" screen and again on the info screen (the first one is cleared later)
static void __in_hfa() report_prev_boot(bool final) {
    uint32_t prev = prev_boot_stage;
    if (final) BOOT_STAGE(BS_DONE);
    uint32_t st = prev & 0xFF, sub = (prev >> 8) & 0xFF;
    if (!prev || st == BS_DONE) return;
    graphics_set_con_color(12, 0);
    goutf("Previous start stopped at stage %d: %s", st,
          st < sizeof(boot_stage_names) / sizeof(boot_stage_names[0]) ? boot_stage_names[st] : "?");
    if (sub) {
        goutf(" / %d: %s", sub,
              sub < sizeof(clock_substage_names) / sizeof(clock_substage_names[0]) ? clock_substage_names[sub] : "?");
    }
    goutf("\n");
    graphics_set_con_color(7, 0);
}

// sub-steps of the clock switch (overclock.c), recorded only while the start is in progress
extern "C" void boot_substage(int sub) {
    uint32_t cur = boot_stage;
    if ((cur & 0xFFFF0000u) != BOOT_STAGE_SIGN || (cur & 0xFF) == BS_DONE) return;
    boot_stage = BOOT_STAGE_SIGN | (cur & 0xFF) | ((sub & 0xFF) << 8);
}

// The same number is a different mode for VGA, HDMI and TFT, or there is no such mode
static void __in_hfa() set_initial_mode(void) {
    if (gmode < 0 || gmode == graphics_get_mode()) return;
    graphics_set_mode(gmode);
    if (graphics_get_mode() != gmode || !get_buffer()) {
        graphics_set_mode(graphics_get_default_mode());
    }
    start_screen();
}

static void __in_hfa() vPostInit(void *pv) {
#if HID
    xTaskCreate(vHID, "HID", 256/*x4=1024*/, NULL, configMAX_PRIORITIES - 1, NULL);
#endif
    BOOT_STAGE(BS_POST_INIT);
    gpio_put(PICO_DEFAULT_LED_PIN, true);
    BOOT_STAGE(BS_INPUT);
    kbd_state_t* ks = process_input_on_boot();
    // send kbd reset only after initial process passed
    BOOT_STAGE(BS_KBD_RESET);
    keyboard_send(0xFF);
    bool video_started = false;
    BOOT_STAGE(BS_MOUNT);
    const char* err = mount_os();
    if (err) {
        startup_vga();
        video_started = true;
        start_screen();
        info(false);
        report_prev_boot(false);
        graphics_set_con_color(12, 0);
        gouta(err);
        test_cycle(ks);
    }
    BOOT_STAGE(BS_FIRMWARE);
    check_firmware();

    BOOT_STAGE(BS_CONFIG);
    if ((nespad_state & DPAD_SELECT) || gamepad1_bits.select) {
        set_ctx_var(set_default_vars(), CD, MOS);
    } else {
        load_config_sys();
    }
    if (!video_started) {
        startup_vga();
        start_screen();
    }
    load_video_driver();
    set_initial_mode();
    if (swap_cfg) swap_res = init_vram(swap_cfg);
    vPortFree(config_buff);
    // CPU= / VREG= from config.sys: switched with the video already running, then the drivers are
    // reclocked (video started directly at 504 MHz gave no picture on HDMI, reclocked one works)
    BOOT_STAGE(BS_CONFIG_CLOCK);
    overclocking();
///    exception_set_exclusive_handler(HARDFAULT_EXCEPTION, hardfault_handler);
    BOOT_STAGE(BS_SOUND);
    init_sound();
    gpio_put(PICO_DEFAULT_LED_PIN, false);

    BOOT_STAGE(BS_INFO);
    info(true);
    report_prev_boot(true);

    setApplicationMallocFailedHookPtr(mallocFailedHandler);
    setApplicationStackOverflowHookPtr(overflowHook);

    vCmdTask(pv);
//    xTaskCreate(vCmdTask, "cmd", 1024/*x4=4096*/, NULL, configMAX_PRIORITIES - 1, NULL);
//    vTaskDelete( NULL );
}

__attribute__((constructor))
static void before_main(void) {
    if ( *(uint32_t*)(0x20000000 + (512 << 10) - 4) != 0x17F00FFF &&    // magic (enter to UI)
         *(uint32_t*)(0x20000000 + (512 << 10) - 8) == 0x383da910       // magic 3 (enter to target)
    ) {
        *(uint32_t*)(0x20000000 + (512 << 10) - 8) = 0; // cleanup magic 3 (expected to be set each time, if required)
        if (((uint32_t*)ZERO_BLOCK_ADDRESS)[1023] == 0x3836d91b) {  // magic 5
            asm volatile (
                "mov r0, %[start]\n"
                "ldr r1, =%[vtable]\n"
                "str r0, [r1]\n"
                "ldmia r0, {r0, r1}\n"
                "msr msp, r0\n"
                "bx r1\n"
                :: [start] "r" (XIP_BASE + (64ul << 10)), [vtable] "X" (PPB_BASE + M33_VTOR_OFFSET)
            );
        } else {
            // VTOR deliberately stays at 0x10000000 to preserve app IRQ vectors;
            // we only override Reset via manual jump using archived block
            asm volatile (
                "ldr r0, =%[zb_addr]\n"
                "ldmia r0, {r0, r1}\n"
                "msr msp, r0\n"
                "bx r1\n"
                :: [zb_addr] "X" (ZERO_BLOCK_ADDRESS)
            );
        }
        __unreachable();
    }
    // not a jump to another firmware: this is our start, remember where the previous one stopped
    prev_boot_stage = ((boot_stage & 0xFFFF0000u) == BOOT_STAGE_SIGN) ? (boot_stage & 0xFFFF) : 0;
    BOOT_STAGE(BS_BEFORE_MAIN);
}

int main() {
    init();
    BOOT_STAGE(BS_SCHEDULER);
    xTaskCreate(vPostInit, "cmd", default_stack, NULL, configMAX_PRIORITIES - 1, NULL);
	vTaskStartScheduler(); // it should never return
    draw_text("vTaskStartScheduler failed", 0, 4, 13, 1);
    while(sys_table_ptrs[0]);
    __unreachable();
}
