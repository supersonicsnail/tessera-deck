#pragma once
#define IRAM_ATTR
#define DRAM_ATTR
/* PSRAM on the board; plain memory on the PC. */
#define EXT_RAM_BSS_ATTR
/* Kept over a restart on the board; each start is a new process here. */
#define RTC_NOINIT_ATTR
