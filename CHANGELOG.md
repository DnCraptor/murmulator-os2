# Changelog

## 2.6.2 - 2027-01-01
M-API v.31
- Text of the software composite TV (SOFTTV) is brighter, the white level is the maximum of the DAC: there is no color in the text. Graphics is the same.
- Names of the files: `TV` instead of `RGB`, like `m2p2-murmulator-os-VGA-HDMI-TV-ILI9341-2.6.2-252MHz-1.uf2`. `DRIVER=RGB` and `rgb.drv` are the same.

## 2.6.1 - 2026-12-30
M-API v.31
- PAL for the software composite TV: `TV=PAL` in the config.sys or [6] on start, NTSC is the default.
- It is built by toolchains without `NL_ARGMAX` in limits.h.
- The message about a missing file of the video driver says, that the file is not found.
- Text colors in 320x240x8-bit mode of TV (RGB and SOFTTV): the console was on a light gray background.
- The old driver `drivers/tv-software`, that was not built, is removed.

## 2.6.0 - 2026-12-30
M-API v.31
- Software composite TV output (SOFTTV, NTSC) on the pins of VGA/RGB, it is based on the driver of pico-launcher. The firmware has 53x30 text mode, `softtv.drv` adds 320x240 graphics.
- It is selected by [5] on start ([4] for a build without TFT) or by `DRIVER=SOFTTV` in the config.sys. It is not available on boards with HDMI only.

## 2.5.3 - 2026-12-30
M-API v.30
- Olimex RP2040-PICO-PC (PCp2): one of the HDMI pins (GP14) was switched to the sound input after the start of the video.

## 2.5.2 - 2026-12-30
M-API v.30
- Pimoroni Pico DV (DVp2): sound is on the I2S DAC of the board, it was PWM on the same pins. NES gamepad is switched off there, it used pins of the DAC.
- Olimex RP2040-PICO-PC (PCp2) and Pimoroni Pico DV (DVp2): HDMI is always used, VGA might be detected on start by mistake. Names of the files for PCp2, DVp2 and z0p2 have only `HDMI` now.
- `altair` and `games.dsk` are back in /MOS2 folder.
- /MOS2/README.md is the actual description for all of boards, the notes for Olimex RP2040-PICO-PC (in Russian) are in README-PCp2.md.

## 2.5.1 - 2026-12-30
M-API v.30
- `os_update` [file]: M-OS is updated from an .uf2 file, the installed firmware stays in place. `mc` was starting this utility, but it did not exist for RP2350. The whole file is read and checked before the flash is changed, then it is written by a code located in RAM.
- Text in the graphics mode 4 (256x256) with the font 8x16: only the first and the last pixels of a line were correct.
- SD-card with FAT12: a wrong pointer was used to count the free space.
- Removing of a file with several hard links: the rest of the links were not moved to the new original, a wrong record of /.extfs was changed.
- `readlink()` did not work: a link was never recognized.
- `O_*` and `F_*` constants have the only definition, libc in the kernel had its own set of them.
- All of the compiler warnings in the kernel are fixed, `-w` is removed.

## 2.5.0 - 2026-12-30
M-API v.30
- Loadable video drivers `vga.drv`, `hdmi.drv`, `rgb.drv` and `tft.drv` in /MOS2 folder. The firmware has simple built-in drivers with one text mode for each of the outputs, [F8] on start keeps the built-in one.
- The heap is 460 KB.

## 2.4.0 - 2026-12-30
- MEZ: compact format of applications. All of applications are converted to it, so the firmware and /MOS2 folder have to be updated together.

## 2.3.4 - 2.3.14 - 2026-12-30
- Fixes of pipes, loader of applications, paths, memory of processes, swap, PSRAM, `GMODE=` and the sample rate of the sound.
- `mp3wav`, `wav`, `basic`, `cp`, `psram`, `sram`, `swap` and `mem` are reworked, `fkas` is adapted.
