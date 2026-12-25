// FQ_BENCH: the speed test for the road to 60 fps (docs/PROTOCOL.md). Times a full redraw of every screen, with the
// frame pipeline and with drawing alone, plus the board-only PPA, DMA and CPU copy tests (display_bench.c).
#pragma once
#include <string>

// Takes a few seconds, switches screens while it runs and ends on the keys screen. Returns one JSON object.
std::string frame_bench_run();
// FQ_REDRAW: the screen on the glass redrawn whole `runs` times (dry: drawing only), as {"ms":median,...}.
std::string frame_bench_redraw(int runs, bool dry);
// Runs an FQ_ console line and answers it (link_printf; the caller flushes); false for any other line.
bool frame_bench_command(const char* line);
