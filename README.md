# murmulator-os
Murmulator OS v.2.6.2<br/>

# Hardware needed
Raspberry Pi Pico 2 (RP2350)<br/>
Sources are "in-progress" state and testing now only on Murmulator devboard with VGA/HDMI output.<br/>
Simplest Murmulator schema is availabele there: https://github.com/AlexEkb4ever/MURMULATOR_classical_scheme<br/>

# Builds
Changes: [CHANGELOG.md](CHANGELOG.md)<br/>
<br/>
Copy the .uf2 file for your board to the Raspberry Pi Pico 2 started in the BOOTSEL mode, and extract MOS2 folder from `mos2.zip` of the same release to the root of the SD-card.<br/>

| Prefix of the file | Board | Outputs | Sound |
|---|---|---|---|
| `m1p2-` | Murmulator 1.x with Pico 2 | VGA, HDMI, TV and TFT | PWM |
| `m2p2-` | Murmulator 2.0 with RP2350 | VGA, HDMI, TV and TFT | PWM |
| `z0p2-` | Waveshare RP2350-PiZero | HDMI | I2S (PCM5102A) |
| `PCp2-` | Olimex RP2040-PICO-PC with Pico 2 | HDMI | PWM |
| `DVp2-` | Pimoroni Pico DV Demo Base with Pico 2 | HDMI | I2S, DAC of the board |

Name of the file: `<board>-murmulator-os-<outputs>[-<TFT>][-HID]-<version>-<CPU freq.>-<build>.uf2`<br/>
`ST7789` or `ILI9341` - the controller of the TFT display. Without a TFT display any of them is suitable.<br/>
`HID` - for USB keyboard, mouse and gamepad, USB-drive mode is not available. Without `HID` - PS/2 keyboard, the USB port is used for USB-drive mode.<br/>
VGA or HDMI is detected on start, another output is selected by a key (see "Video drivers").<br/>
<br/>
# Useful links
https://t.me/ZX_MURMULATOR_DATA<br/>
https://t.me/murmulator_news<br/>
https://t.me/ZX_MURMULATOR<br/>
https://habr.com/ru/search/?target_type=posts&order=relevance&q=[%D0%BC%D1%83%D1%80%D0%BC%D1%83%D0%BB%D1%8F%D1%82%D0%BE%D1%80]<br/>

---
Murmulator 2.0 pinout:
![m2p2-pinout](./assets/m2p2-pinout.jpg)
or
![m2p2-pinout2](./assets/m2p2-pinout2.jpg)

---
Waveshare RP2350-PiZero pinout (all devices are optional, i2s DAC or PWM - only one may be selected at the same time):
![z0p2-pinout](./assets/z0p2-pinout.jpg)
or
![z0p2-pinout2](./assets/z0p2-pinout2.jpg)

---
Exteranl i2s PCM510x DAC tuneup example:
![i2s-dac](./assets/i2s-dac.jpg)

---
Option to connect VGA to HDMI:
![VGA OR hdmi](./assets/hdmi-vga.jpg)

# This Archive
Extract MOS2 folder to your SD-Card to /MOS2 folder.

# Applications
Applications in /MOS2 folder have MEZ format since 2.4.0: it is a compact image, that is made from a relocatable .elf file. Previous versions of M-OS are not able to run them, so update the firmware first. Applications in .elf format (output of tcc and fkas too) are still supported.<br/>
`python3 tools/elf2mez.py [app.elf] [app]` - convert an application (Cortex-M0+ or Cortex-M33), `python3 tools/elf2mez.py [app]` - show info about the converted one. Format is described in src/mez.h, `add_mez_output` function from tools/mez.cmake converts an application on build.<br/>
<br/>
Sources of the video drivers are in drvs/vga and drvs/hdmi (HDMI, RGB, SOFTTV and TFT), the common part is drvs/drv.h. A driver is an application too: `main` calls `graphics_install_driver` (M-API v.30) and returns 0, then it stays in RAM. A driver for another hardware uses `NO_DRV` as a type of the output and manages the hardware itself. Drivers of M-OS for RP2040 are not suitable.<br/>

# M-OS commands
cls - clear screen<br/>
dir / ls [dir] - show directory content. Use Ctrl+C to interrupt.<br/>
rm / del / era [file] - remove file (or empty directory)<br/>
cd [dir] - change current directory, `cd ..` - to the parent one<br/>
cp [file1] [file2] - copy file1 as file2<br/>
mkdir [dir] - create directory<br/>
cat / type [file] - type file. Use Ctrl+C to interrupt.<br/>
rmdir [dir] - remove directory (recurive)<br/>
elfinfo [file] - provide .elf file info<br/>
psram - info, speed and errors of Murm-PSRAM (its content is lost) and of Butter-PSRAM (7/8 of the largest free block of the heap is tested). Use Ctrl+C to interrupt.<br/>
swap - settings, speed and errors of swap, its content is overwritten. Use Ctrl+C to interrupt.<br/>
sram - reference speed of SRAM (and of Butter-PSRAM, if any), to compare with `psram` and `swap`. Use Ctrl+C to interrupt.<br/>
cpu - show current CPU freq. and core voltage, `cpu NNN [V]` - change freq. to NNN MHz (and the core voltage, e.g. 1.60), `cpu -v V` - change the core voltage only (V: 1.60, 1600 or auto). Video keeps its dividers until restart, so prefer CPU= / VREG= in config.sys<br/>
mem - show current memory state<br/>
set - show or set environment variables<br/>
mode [#] - set video-mode, for now it is supported:<br/>
<li>
 <ul>0 - 53x30, 1 - 80x30, 2 - 100x37, 3 - 128x48, 4 - 256x256x2-bit, 5 - 512x256x1-bit, 6 - 320x240x4-bit, 7 - 320x240x8-bit, 8 - 640x480x4-bit - for VGA</ul>
 <ul>0 - 53x30 and 1 - 80x30, 2 - 320x240x4-bit for HDMI</ul>
 <ul>0 - 53x30, 1 - 320x240x8-bit for TV (RGB), SOFTTV and TFT</ul>
 <ul>Only one mode is available without a driver from the SD-card (see "Video drivers"): 1 for VGA, 0 for HDMI, TV and TFT</ul>
</li>
less - show not more than one page of other command in pipe, like `ls | less`. Use Ctrl+C for exit.<br/>
hex [file]/[@addr] - show file or RAM as hexidecimal dump. Use Ctrl+C to interrupt.<br/>
tail [-n #] [file] - show specified (or 10) last lines from the file. Use Ctrl+C to interrupt.<br/>
os_update [file] - update M-OS from the *-murmulator-os-*.uf2 file, the firmware installed by M-OS stays in place. The first update to v.2.5.1 is by [BOOTSEL], as before<br/>
usb [on/off] - start a process to mount murmulator CD-card as USB-drive (NESPAD [B] button in mc)<br/>
mc - Murmulator Commander, use [CTRL]+[O] to show console, and [CTRL]+[Enter] for fast type current file path<br/>
mcview [file] - Murmulator Commander Viewer<br/>
mcedit [file] - Murmulator Commander Editor<br/>
mv [from_file_name] [to_file_name] - move/rename the file<br/>
gmode [#] - simple graphics mode test<br/>
font [width] [height] - show/set font size for graphics modes, like `font 6 8`<br/>
blimp [n1] [n2] - simple sound test. [n1] number of cycles, [n2] OS ticks between high and low levels (1/freq.)<br/>
wav [file] - .wav files player: PCM, 1 or 2 channels, 8, 16, 24 or 32 bits, up to 96 kHz. Use Esc or Ctrl+C to interrupt.<br/>
mp3wav [file.mp3] - MP3 player (MPEG 1/2/2.5 Layer 3, use [Esc] or Ctrl+C to stop it), it is based on Helix decoder.<br/>
mp3wav [file.mp3] [file.wav] - convert the file to 16-bit PCM .wav.<br/>
basic [file] - tiny basic interperator implementation (by Stefan Lenz, see https://github.com/slviajero/tinybasic for more info). Use Ctrl+C to stop the program, once more - to leave the interpreter. Examples: [apps/basic/examples](apps/basic/examples).<br/>
ps - list of "processes" (FreeRTOS tasks).<br/>
kill [n] - send SIGKILL to a "process" (FreeRTOS task), [n] - task number returned by the `ps` utility.<br/>
dhrystone [n] [kHz] - small performance test (see: https://github.com/DnCraptor/arm_benchmarks)<br/>
whetstone [n] - MIPS (whetstone) double precision performance test (see: https://github.com/DnCraptor/arm_benchmarks)<br/>
linpack [n] - Kflops single precision performance test (see: https://github.com/DnCraptor/arm_benchmarks)<br/>
altair [file] - Altair 8800 emulator with CP/M, like `altair games.dsk`<br/>
tcc - C-compiler (TinyCC)<br/>
fkas [-o output] [input.s] - Thumb-1 assembler for the output of GCC 2.95, makes an object file or an application, see [apps/fkas](apps/fkas/README.md)<br/>
<br/>
[cmd] &gt; [file] - output redirection to file<br/>
[ENTER] - start command / flash and run .uf2 file in "demo" format (NESPAD [A] button in mc)<br/>
[TAB] - autocomplete, the common part of names is added if there are several ones<br/>
[UP] / [DOWN] - previous / next command from the history<br/>
[BACKSPACE] - remove last character<br/>
[CTRL]+[SHIFT] - rus/lat<br/>
[CTRL]+[ALT]+[DEL] - reset (NESPAD [SELECT]+[B])<br/>
[CTRL]+[TAB]+[+] - increase CPU freq.</br>
[CTRL]+[TAB]+[-] - decrease CPU freq.</br>
[ALT]+[0-9]+[0-9]+[0-9] - manual enter some character by its decimal code (CP-866 codepage)<br/>
[ALT]+[Enter] - try to use flasg instead of RAM to launch application (from `mc`)<br/>
<br/>
# M-OS system variables
CD - current directory, file names are counted from it, if they are not started by `/`<br/>
BASE - base directory with commands implementations<br/>
SWAP - swap settings: file, its size, size of the part in SRAM and size of the page. `SWAP=/tmp/pagefile.sys 1M 64K 4K` is the default, the sizes can be omitted. The page is 512, 1K, 2K, 4K, 8K, 16K or 32K, the other sizes are multiples of it, there are up to 32767 pages. `SWAP=NO` - without swap. A reason, why swap is off, is shown at the start. The file cannot be changed or removed while swap is on. After an error of the SD-card swap is switched off till reboot<br/>
COMSPEC - a path to command interpretator<br/>
PATH - list of directories to lookup for applications (after BASE and CD)<br/>
Directories in the config.sys are counted from the root of SD-card.<br/>
GMODE - initial video mode, the same number as for `mode`, like `GMODE=2` - 100x37 for VGA. In case the current video output does not support it, the default mode is set<br/>
DRIVER - video output: `VGA`, `HDMI`, `TFT`, `RGB` or `SOFTTV`, or file of the video driver, like `DRIVER=/MOS2/my.drv`. The output is detected and `vga.drv`, `hdmi.drv`, `tft.drv`, `rgb.drv` or `softtv.drv` from /MOS2 folder is used by default (see "Video drivers"). Both of lines may be specified<br/>
TV - system of the software composite TV: `NTSC` (default) or `PAL`<br/>
TEMP - specify a folder with temporary files<br/>
CD - defualt path for cd command<br/>
<br/>
# Video drivers
The firmware contains simple drivers for VGA, HDMI, TV (RGB), software composite TV and TFT (ST7789 or ILI9341, depends on the build) with one text mode for each of them. Since v.2.5.0 all of other modes are in the drivers on the SD-card: `vga.drv`, `hdmi.drv`, `rgb.drv`, `softtv.drv` and `tft.drv` in /MOS2 folder. The file for the current output is loaded on start and replaces the built-in driver. If there is no such file or it is not able to start, the built-in driver stays.<br/>
DRIVER from the config.sys is ignored, when the output is selected by a key on start: the default driver for this output is used.<br/>
Press [F8] and hold on the Murmulator reset or power-on, to start with the built-in driver, for example in case there is no picture with the loaded one.<br/>
Press [1], [2], [3], [4], [5] or [6] and hold on the Murmulator reset or power-on, to select VGA, HDMI, TFT, TV (RGB), SOFTTV or SOFTTV in PAL (a build without TFT: [3] - TV (RGB), [4] - SOFTTV, [5] - SOFTTV in PAL).<br/>
TV (RGB) is another output: timing of PAL with separate R, G and B lines and no color subcarrier, so it is always black and white on a composite input.<br/>
Software composite TV (SOFTTV, based on `tv-software` of pico-launcher) is NTSC, or PAL by `TV=PAL` in the config.sys or by [6] on start. The signal is on the pins of VGA/RGB, as in the TV-SOFT builds of the other firmwares for Murmulator. Text is black and white, since color makes thin letters unreadable; 320x240 graphics of `softtv.drv` is in color.<br/>
Waveshare RP2350-PiZero, Olimex RP2040-PICO-PC and Pimoroni Pico DV have the only output - HDMI, so the output is not detected there and VGA, RGB, SOFTTV are not available.<br/>
<br/>
# Boot-loader mode
If uf2 application was started from M-OS, and such application is not designed for M-OS, it is possible to return to M-OS only via reboot:<br/>
Press [F10] (DPAD [START]+[SELECT]) and hold on the Murmulator reset or power-on, in this case uf2 application will be repaired you will return to last saved on Flash.<br/>
Press [F11] or [SPACE] (DPAD [SELECT]) and hold on the Murmulator reset or power-on, in this case uf2 application startup will be skip and you will return to the M-OS. And in case DPAD [B] button is also hold, it automounts SD-Cart as USB-drive.<br/>
Press [F12] or [ENTER] (DPAD [START]) and hold on the Murmulator reset or power-on, in case you want to start USB-drive mode prior starting M-OS.<br/>
Press [TAB] (DPAD [A]) and hold on the Murmulator reset or power-on, to use HDMI output.<br/>
Press DPAD [B] and hold on the Murmulator reset or power-on, to use VGA output.<br/>
Press [HOME] and hold on the Murmulator reset or power-on, in case you want  start USB-drive mode prior starting M-OS.<br/>
Press [ESC] and hold on the Murmulator reset or power-on, to ignore .firmware and force boot to MOS.<br/>
Press DPAD [SELECT] and hold on the Murmulator reset or power-on, in case you want to skip loading config.sys.<br/>
Press and hold any other key on the Murmulator reset or power-on, to boot (skip waiting for other key-cases).<br/>


# config.sys
Use it to override for "M-OS system variables" or:<br/>
CPU - (MHz) to overclock or downclock the system on start. It may be useful to set some less freq. in case your board unable to support default<br/>
VREG - core voltage: 1.60 (V), 1600 (mV) or AUTO (default; by CPU freq.: up to 504 MHz - 1.60V, above - 1.65V). Range 0.85..1.70V. The old enum form is still accepted (19 - 1.60V, 20 - 1.65V, 21 - 1.70V)<br/>
FLASH - (MHz) to overclock flash memory chip (default - 66)<br/>
FLASH_T - (hex uint32_t) to overclock flash memory chip (alernative way)<br/>
PSRAM - (MHz) to overclock QSPI PSRAM chip (default - 88)<br/>
PSRAM_T - (hex uint32_t) to overclock QSPI PSRAM chip (alternative way)<br/>
STACK - defualt stack size (4 KB is used by default)<br/>
<br/>
Example:<br/>
CPU=504<br/>
VREG=1.60<br/>
FLASH=100<br/>
PSRAM=166<br/>
<br/>
N.B. Default voltage for RP2350 in MOS is 1.6V, default CPU freq. is 252 MHz, it is a part of the name of the .uf2 file<br/>
<br/>
Otehr example (in direct timings):<br/>
FLASH_T=60007404<br/>
PSRAM_T=605E4505<br/>

# TODO
- [x] v.2.5.3 on Murmulator 2.0 (m2p2): start, HDMI with `hdmi.drv` (text and 320x240 graphics), SD-card, Butter-PSRAM, 504 MHz
- [x] v.2.6.1 on Murmulator 2.0 (m2p2, ILI9341 build): HDMI and VGA
- [ ] Murmulator 2.0 (m2p2): sound and TFT are not tested on hardware
- [x] v.2.6.1 on Murmulator 2.0 (m2p2): text on a composite input, SOFTTV (NTSC and PAL) and TV (RGB)
- [ ] 320x240 graphics of SOFTTV is not tested on hardware
- [ ] v.2.5.3 for other boards (m1p2, z0p2, PCp2, DVp2) is not tested on hardware
- [ ] PSRAM is not supported on Olimex RP2040-PICO-PC
- [ ] NES gamepad is not supported on Pimoroni Pico DV
