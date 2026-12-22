// Budget-check build: compiles the REAL firmware sketch (no test scenarios) with
// a hard stack-frame limit and produces an object file whose .bss is audited.
// Driven by tests/build_check/run_build_check.py:
//   - -Werror=frame-larger-than=2048 fails on stack bombs (the loop task has 8 KB)
//   - `size`/`nm` on the object fails on oversized static data (DRAM .bss overflow)
#include "../../firmware/ytmusic_player/ytmusic_player.ino"
