# 007 · E-Ink 4 Plus device performance baseline (CPU, memory hierarchy, allocator, code placement, DMA, cores, SD)

Per-operation costs of the Metalio E-Ink 4 Plus (ESP32-S31, two RISC-V cores at 320 MHz, 16 MB octal PSRAM at
200 MHz, 16 MB flash, microSD over SDMMC 4-bit with FatFs) under ESP-IDF v6.1.1, with the E-Ink 4 numbers of
research/004 side by side, so that a slow stage can be explained as "N cache misses × M cycles" on either board.
Tool: `examples/bench_s31` (the sources of `examples/bench`, built for the S31). Run on one board, 2026-12-05.

## Provenance of the numbers

- Measured image: `examples/bench_s31` built at kiban `3355791` (IDF v6.1.1, `-O2`), app ELF SHA-256 prefix
  `842913f80c8f1912`, written to `ota_1` (`0x580000`) and booted by our IDF 6.1.1 bootloader (research/005). The card
  suite ran in a second console session of the same image after `mount 40000`.
- An earlier image (`9b05334`, which differs only in the `code` suite) gave the same medians within 3 % on every
  shared kernel line, except `call_direct` (8.00 → 7.00 cycles) and `strlen` (55 → 51): both depend on code layout
  `[measured]`.
- The E-Ink 4 columns are copied from research/004 §4 (IDF v6.0.2, 240 MHz, measured 2026-11-21). The shared bench
  tree changed since: `bench_env` gained the data-cache line (pointer-chase node size) and the eviction size, a 96 KB
  chase point, and the `dma` suite (run only when named) and `hog=` option. With the S3 defaults the kernels compile
  to the same sizes as before (`xtensa-esp32s3-elf-nm -S` of the earlier `examples/bench` build, IDF v6.0.2, and of
  the new tree built with IDF v6.0.3; only the suite-name tables differ), and the host driver built from the old and
  the new tree gives the same `chk=` on every line of the cpu, mem, stride, struct and alloc suites (chase's checksum
  is a node address) `[measured]`. The E-Ink 4 was not re-run.

## 1. Platform facts the benchmark depends on

| Item | Value | Evidence |
|---|---|---|
| CPU | 320 MHz (`CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_320`, IDF 6.1.1's default for the S31); cycle counter against `esp_timer`: 320.0 MHz | config; `[measured]` |
| ISA / ABI | `-march=rv32imafcb_zicsr_zifencei_zaamo_zalrsc_zcb_zcmp_zcmt_xesploop_xespv`, `-mabi=ilp32f`: integer multiply/divide (M), single-precision float (F), bit manipulation (B), push/pop (Zcmp); Espressif hardware loops and PIE SIMD are in the ISA string but **no kernel uses them** (no `esp.*` instruction in the disassembly) | IDF-generated `build/toolchain/cflags`; disassembly `[source]` |
| Optimisation | `-O2` (`CONFIG_COMPILER_OPTIMIZATION_PERF`) | config |
| Branch prediction | enabled at start-up on both cores (`esp_cpu_branch_prediction_enable()` under `SOC_BRANCH_PREDICTOR_SUPPORTED`) | `[source] components/esp_system/port/cpu_start.c:243-244, 427-428`; `soc/esp32s31/include/soc/soc_caps.h:191` |
| Cache levels | **One level** in front of external memory: `CACHE_LL_LEVEL_NUMS 1` | `[source] components/hal/esp32s31/include/hal/cache_ll.h:33` |
| Instruction cache | **One per core** (`CACHE_L1_ICACHE0` / `CACHE_L1_ICACHE1`, enabled and disabled per core: `Cache_Enable_L1_CORE0_ICache` / `..._CORE1_...`); the ROM reports **32 KB, 64 B lines, 2 ways** for each (`Cache_Get_Mode`), and a 30 KB straight-line function runs at near-warm speed (§4.7). IDF's `CONFIG_CACHE_L1_ICACHE_SIZE` says 16 KB but no code reads it | ROM values `[measured]`; `[source] components/esp_rom/esp32s31/include/esp32s31/rom/cache.h:28-29,56-57`, `cache_ll.h:150-159`; Kconfig `components/esp_system/port/soc/esp32s31/Kconfig.cache` (no user of the symbol in `components/`); fit `[measured]` |
| Data cache | **One, shared by both cores**: **64 KB, 64 B lines, 2 ways** (ROM `Cache_Get_Mode`; Kconfig `CONFIG_CACHE_L1_DCACHE_SIZE=0x10000`, line 64); serves PSRAM and flash `.rodata` (the 128 KB test array is in DROM), not internal SRAM (§4.3). A PSRAM stream on core 0 evicts core 1's working set (§4.9) | `[measured]`; `cache.h:42-43,58`, `cache_ll.h:168-171` (`Cache_Disable_L1_DCache`, no per-core variant) `[source]` |
| Cache autoload (next-line prefetch) | off for all three caches | `cache_ll_l1_is_{i,d}cache_autoload_enabled()` `[measured]` |
| Internal SRAM | 512 KB at `0x2F000000`, IRAM and DRAM the same range; uncached (dependent load 2 cycles at every size to 128 KB) | `[source] soc/esp32s31/include/soc/soc.h:152-155`; `[measured]` |
| PSRAM | octal, 200 MHz configured (`CONFIG_SPIRAM_MODE_OCT`, `CONFIG_SPIRAM_SPEED_200M`), 16,777,216 B; its own MSPI controller (`SOC_PSRAM_MEMSPI_IS_INDEPENDENT`, registers `SPI_MEM_S_*` at `0x20502000`). Raw: `SPI_MEM_S_CTRL` `802c200c`, `SPI_MEM_S_CLOCK` `00030103`, `SPI_MEM_S_SRAM_CLK` `00010001`, `SPI_MEM_S_CACHE_SCTRL` `02f7c679` (not decoded) | config; `soc_caps.h:368`, `register/soc/reg_base.h:52` `[source]`; registers `[measured]` |
| Flash read mode | **SPI0 really runs DIO**: `SPI_MEM_C_CTRL_REG` = `00ac200c`, bit 23 `FREAD_DIO` set, bit 24 `FREAD_QIO` clear; `SPI_MEM_C_CLOCK_REG` = `80000000` (`CLK_EQU_SYSCLK`: the SPI clock is the MSPI core clock, 80 MHz configured). The bootloader was then ours in DIO and left it so (QIO since, §7); on the E-Ink 4 the vendor bootloader had switched SPI0 to QIO | register `[measured]`; bits `[source] soc/esp32s31/register/soc/spi_mem_c_reg.h:177-188,374,401`; 80 MHz `[inference]` from config and the fetch time (§5) |
| FPU | single-precision add / mul / multiply-add **and divide** are instructions (`fadd.s`, `fmul.s`, `fmadd.s`, `fdiv.s`); **`double` is soft-float**, calls of the ROM's `__adddf3`, `__muldf3`, `__divdf3`, `__floatunsidf` | `[source]` disassembly of the bench build |
| Integer divide / multiply | 32-bit `mul` / `divu` are instructions; 64-bit multiply is inlined `mul` / `mulhu`; **64-bit divide is a call** of the ROM's `__udivdi3` | same disassembly |
| Library | C library is picolibc (`-specs=…/picolibc.specs`); `memcpy`, `memset`, `memcmp`, `memmove`, `strcmp`, `strlen` resolve to ROM addresses `0x2F8004C0`–`0x2F8004E0`, the soft-float and `__udivdi3` to `0x2F800928`–`0x2F800A40` (ROM is `0x2F800000`–`0x2F850000`). A 64 B / 1,024 B struct assignment compiles to an inline word-copy loop, not to `memcpy` (unlike the S3) | `nm` of the bench ELF, `components/esp_rom/esp32s31/ld/esp32s31.rom.libc.ld:22-23`, `soc.h:147-150` `[source]` |
| Calls | standard RISC-V calling convention (no register windows): `jal` / `ret`, callee-saved registers on the stack | disassembly `[source]` |
| SD | SDMMC slot 0 on its IOMUX pins (CLK 24, CMD 25, D0–D3 20–23), 4-bit, internal pull-ups, 40 MHz for the run (real 40,000 kHz; host source clock 400 MHz per the driver log); card always powered (no switched rail found in the vendor pin tables); FatFs fast seek, sector buffers internal; card model not recorded | `soc/sdmmc_pins.h` in `components/esp_hal_sd/esp32s31/include/` `[source]`; vendor README §7 `[community]`; `[measured]` |
| Heap | TLSF behind `heap_caps`, as on the S3 | `[source] components/heap/CMakeLists.txt` |

## 2. Method

The harness, kernels, line format and suites are those of research/004 §2 (core 1, 16 KB stack, priority 5,
deferred output, `reps=7` timed one at a time with interrupts masked on core 1, `cyc_*` / `ns_med` / `spread_pct` /
`chk`). Differences on this board:

- **Cache geometry**: one pointer-chase node per **64 B** line (`bench_env.line`), buffers aligned to 64 B, and
  128 KB of PSRAM read before each cold repetition (2 × the data cache, `bench_env.evict_bytes`). The chase list
  has a 96 KB point (all boards) for the knee of a 64 KB cache.
- **Code suite**: `code_big` (4,096 ops) is 30,656 B here and nearly fits the 32 KB I-cache, so the thrasher on the
  S31 is `code_huge` (8,192 ops, 61,312 B), reported as `body=straight_8192`; `straight_4096` is kept as the fit
  test. `code_small` (256 ops) is 1,926 B (1,510 B on the S3).
- **Board**: no kiban component, no I²C. `app_main` drives GPIO36 high (USB stays on USB-Serial/JTAG) and the
  panel's bus pins low (XOE low); nothing else of the panel, the TCA9555, the TPS65185 or the charger is touched.
  The card is mounted only by `mount`, never formatted.
- **dma** (new, both boards): GDMA async memcpy (`esp_async_memcpy`, default config) through the AHB and the AXI
  GDMA, 4 KB and 32 KB requests, int→int (32 KB buffers, 1 MB per repetition), PSRAM→int, int→PSRAM, PSRAM→PSRAM
  (1 MB buffers, 64 B aligned); one request in flight, its completion callback gives a semaphore; cycles on core 1
  from the first request to the last completion, **interrupts on** (the completion is an interrupt on that core); the
  last chunk of each repetition is compared with its source (`ok=1` everywhere).
- **hog=** (new, both boards): a task on **core 0** (priority 1, interrupts on, one tick of sleep every 100 ms so
  IDLE0 runs) loads the chip while the suites run on core 1: `spin` (register loop in IRAM: the control), `int`
  (re-reads 32 KB internal), `psram` (sweeps 1 MB of PSRAM, one load per 32 B), `rodata` (sweeps the 128 KB flash
  array), `code` (calls `code_huge` from flash). Each hog prints its own rate when the suite ends.

## 3. Running it

```
idf.py build                                        # in examples/bench_s31, ESP-IDF v6.1.1
esptool --before default-reset --after watchdog-reset write-flash 0x580000 build/kiban_bench_s31.bin
```

`--after watchdog-reset` is required (an RTS hard reset keeps the S31 in download mode); otadata must already select
`ota_1`. On the console (opening it resets the chip on macOS; open once):

```
bench cpu mem chase stride struct alloc code dma
bench mem chase code hog=psram        # also hog=spin, int, rodata, code
mount 40000                           # only for the sd suite
bench sd
```

`host/bench_report.py` (in `examples/bench`) turns the log into tables as for research/004.

## 4. Results

All rows `[measured]`, one run, `reps=7`, medians; min and median within 2 % on every line below unless a spread is
given. Cycles at 320 MHz (1 cycle = 3.125 ns) for the Plus, at 240 MHz (4.17 ns) for the E-Ink 4. "×" = E-Ink 4 ns /
Plus ns (> 1: the Plus is faster).

### 4.0 Environment (`phase=env`, `phase=env_plat`)

cpu 320 MHz (measured 320.0), core 1, `-O2`, IDF v6.1.1; PSRAM octal 200 MHz, 16,777,216 B; D-cache 64 KB / 64 B /
2-way (ROM), I-cache 32 KB / 64 B / 2-way per core (ROM; Kconfig 16 KB); autoload off; flash configured `dio` 80m,
**in effect `dio`** (`spi0_ctrl=00ac200c`, `spi0_clock=80000000`); PMA entry 7 `60000015` (IDF 6.1.1's own layout,
research/005). Free memory of this app: internal 424,951 B (largest block 344,064), PSRAM 16,741,360 B (largest
16,515,072). Run time 11.6 s for the eight suites (dma 3.4 s, chase 2.0 s, cpu 1.7 s, alloc 1.6 s, the others
0.2–1.1 s); sd 5.2 s.

### 4.1 CPU

| Kernel | Plus cyc / op | Plus ns | E-Ink 4 cyc | E-Ink 4 ns | × |
|---|---|---|---|---|---|
| loop_empty | 3.00 | 9.4 | 4.00 | 16.7 | 1.8 |
| alu_dep / alu_indep4 (per step) | 3.50 / 3.50 | 10.9 / 10.9 | 4.00 / 4.00 | 16.7 / 16.7 | 1.5 |
| mul32_dep | 3.50 | 10.9 | 4.25 | 17.7 | 1.6 |
| div32_dep | 14.6 | 45.6 | 12.5 | 52.1 | 1.1 |
| mul64_dep | 14.0 | 43.8 | 13.5 | 56.3 | 1.3 |
| div64_dep (ROM call) | 117 | 365 | 139 | 580 | 1.6 |
| branch random / taken / alternate (per byte) | 10.4 / 8.01 / 8.00 | 32 / 25 / 25 | 13.0 / 14.0 / 13.0 | 54 / 58 / 54 | 1.7 / 2.3 / 2.2 |
| float add / mul / madd | 4.00 / 4.00 / 5.00 | 12.5 / 12.5 / 15.6 | 4.00 / 4.00 / 4.00 | 16.7 | 1.3 / 1.3 / 1.1 |
| float div | **23.0 (instruction)** | 71.9 | 58.8 (ROM call) | 245 | 3.4 |
| double add / mul / madd (soft, ROM) | 89.3 / 86.5 / 164 | 279 / 270 / 512 | 51.5 / 99.0 / 148 | 215 / 412 / 617 | **0.77** / 1.5 / 1.2 |
| double div (soft, ROM) | 356 | 1,112 | 609 | 2,539 | 2.3 |
| call inline / direct / indirect | 3.00 / 7.00 / 10.0 (spread 30 %) | 9.4 / 21.9 / 31.3 | 6.00 / 16.0 / 13.0 | 25 / 67 / 54 | 2.7 / 3.0 / 1.7 |
| call_recursive per level, depth 1 / 4 / 8 / 12 / 16 / 32 | 11.0 / 13.4 / 13.2 / 13.6 / 13.6 / 13.3 | 34 / 42 / 41 / 43 / 43 / 42 | 17.0 / 15.2 / 22.4 / 30.6 / 34.9 / 41.8 | 71 / 63 / 94 / 128 / 146 / 174 | 2.1 / 1.5 / 2.3 / 3.0 / 3.4 / 4.2 |
| strcmp_matrix (per compare) | 37.6 | 117 | 33.8 | 141 | 1.2 |
| strcmp_equal | 42.0 | 131 | 74.7 | 311 | 2.4 |
| memcmp 8 / 16 B equal | 40.4 / 53.4 | 126 / 167 | 67.4 / 89.4 | 281 / 373 | 2.2 |
| strlen / fnv1a (per name) | 50.9 / 34.9 | 159 / 109 | 52.4 / 40.1 | 218 / 167 | 1.4 / 1.5 |
| utf8_decode per byte: int 8 KB / PSRAM 8 KB hot / PSRAM 256 KB stream | 7.68 / 7.68 / 9.58 | 24.0 / 24.0 / 29.9 | 11.6 / 11.6 / 14.2 | 48 / 48 / 59 | 2.0 |

String kernels gave the same cycles from internal RAM and from (cache-resident) PSRAM. UTF-8 decoding: 41.7 MB/s hot,
33.4 MB/s streaming from PSRAM (E-Ink 4: 20.7 / 16.9). All self-checks `ok=1`.

### 4.2 Memory bandwidth (MB/s)

| Class | read | write | memset | memcpy |
|---|---|---|---|---|
| int (32 KB) | 512 (426) | 853 (767) | 851 (765) | int → int 520 (383) |
| psram_hot8k (cache-resident) | 511 (426) | 851 (763) | 844 (754) | hot 4 KB → hot 4 KB 506 (377) |
| psram (1 MB) | **118** (58.2) | **103** (35.1) | 103 (35.1) | PSRAM → PSRAM 46.5 (22.5) |
| rodata (128 KB flash) | **16.6** (27.2) | — | — | rodata → int 16.6 (27.2) |
| across classes | | | | PSRAM → int 118 (59.5); int → PSRAM 103 (35.1) |

E-Ink 4 in parentheses.

### 4.3 Latency (cycles per hop, random pointer chase)

| Working set | 1 K–16 K | 24 K | 32 K | 48 K | 64 K | 96 K | 128 K | 256 K–4 M |
|---|---|---|---|---|---|---|---|---|
| int | 2 | — | 2 | — | 2 | — | 2 | — |
| psram | 2 | 2 | 2 | 2 | 2 | 137 | 136 | 136 |
| psram rmw | 6 (8 K) | — | 6 | — | 6 | — | — | 214 (1 M, 4 M) |
| E-Ink 4 psram | 2 | 2 | 2 | 108 | 123 | — | 123 | 123 |

The 1 MB walk in address order costs 126 cycles per hop (random: 136). Per miss: Plus 136 cycles = 425 ns per 64 B
line; E-Ink 4 123 cycles = 512 ns per 32 B line.

### 4.4 Stride (cycles per load, cold data cache)

| Stride (B) | 4 | 8 | 16 | 32 | 64 | 128 | 256 | 512 |
|---|---|---|---|---|---|---|---|---|
| int | 5.00 | 5.01 | 5.01 | 5.03 | 5.06 | 5.12 | 5.24 | 5.48 (spread 5 %) |
| psram | 12.8 | 21.0 | 42.0 | 76.0 | 128 | 128 | 168 | 168 |
| rodata | 77.3 | 155 | 292 | 584 | 1,168 | 1,168 | 1,229 | 1,229 |
| E-Ink 4 psram / rodata (from 32 B on) | | | | 123 / 288 | 123 / 288 | 123 / 288 | 123 / 288 | 123 / 288 |

### 4.5 Struct copy (cycles per copy)

| | 64 B | 256 B | 1,024 B |
|---|---|---|---|
| int | 50.2 (79.1) | 186 (201) | 717 (682) |
| psram hot | 50.2 (spread 54 %: first repetition cold) (79.1) | 186 (201) | 717 (682) |
| psram cold | 376 (684) | 1,496 (2,736) | 5,960 (10,944) |

E-Ink 4 cycles in parentheses; in time the cold 1 KB copy is 18.6 µs on the Plus and 45.6 µs on the E-Ink 4.

### 4.6 Allocator (cycles per call or pair)

| | pair 16 / 64 / 256 / 1 K / 4 K B | batch malloc 64 / 1 K | free LIFO / FIFO (64 B) | holed heap pair 32 / 2 K |
|---|---|---|---|---|
| caps_int | 1,550 / 1,620 / 1,620 / 1,625 / 1,575 | 1,143 / 1,319 | 639 / 701 | 1,572 / 2,140 |
| caps_psram | 1,586 / 1,574 / 1,653 / 1,648 / 1,645 | 837 / 899 (spread 17 %) | 661 / 678 | 1,129 / 1,640 |
| libc_malloc | 1,567 / 1,634 / 1,634 / 1,630 / 1,602 | 1,151 / 1,322 | 652 / 705 | — |

A pair is ≈ 4.8–5.2 µs (E-Ink 4: 1,250–1,950 cycles = 5.2–8.1 µs). `frag`: internal 512 blocks, free 422,811 →
354,607 holed (largest 344,064 → 221,184) → 422,811 after; PSRAM 2,048 blocks, free 16,741,360 → 16,463,860 (largest
16,515,072 → 15,990,784) → 16,741,360 after. Both `ok=1`, no allocation failures.

### 4.7 Code placement (cycles per op)

| | Plus | E-Ink 4 |
|---|---|---|
| flash straight-line, larger than the I-cache (8,192 ops, 61 KB; S3: 4,096 ops, 24 KB) | **144** | 52.3 |
| flash straight-line 4,096 ops (30.7 KB, fits a 32 KB I-cache) | 3.77 (spread 230 %: first call cold) | — |
| flash loop 256 / IRAM loop 256 | 3.00 / 3.00 | 3.01 / 3.01 |
| one 256-op pass: flash cold I-cache / flash warm / IRAM after thrash | 146 / 4.81 (spread 12 %) / 4.03 | 53.5 / 3.82 / 4.68 |

### 4.8 GDMA async memcpy (MB/s, one request in flight, completion by interrupt)

| | int → int | PSRAM → int | int → PSRAM | PSRAM → PSRAM |
|---|---|---|---|---|
| AXI GDMA, 32 KB requests | 263 | 95.6 | 117 | 59.5 |
| AXI GDMA, 4 KB requests | 86.6 | 49.3 | 50.8 | 35.2 |
| AHB GDMA, 32 KB requests | 104 | 32.0 | 62.7 | 24.0 |
| AHB GDMA, 4 KB requests | 56.8 | 25.0 | 37.9 | 19.1 |
| CPU `memcpy` (§4.2) | 520 | 118 | 103 | 46.5 |

All `ok=1`. Not measured on the E-Ink 4.

### 4.9 Both cores: a load on core 0 while core 1 measures

Core 1 lines (cycles per hop / op, MB/s) with each hog on core 0; the hog's own rate in the last row.

| Core 1 line | none | spin | int | psram | rodata | code |
|---|---|---|---|---|---|---|
| chase PSRAM 32 KB (cache-resident) | 2.00 | 2.00 | 2.00 | 2.26 | 2.25 | 2.00 |
| chase PSRAM 64 KB (cache-resident alone) | 2.00 | 2.00 | 2.00 | **221** | 2.00 | 2.00 |
| chase PSRAM 1 MB (miss) | 136 | 136 | 136 | 241 | **550** | **493** |
| chase_rmw PSRAM 1 MB | 214 | 214 | 214 | 325 | 650 | 623 |
| read PSRAM 1 MB (MB/s) | 118 | 118 | 118 | 86.7 | 20.3 | 29.5 |
| write PSRAM 1 MB (MB/s) | 103 | 103 | 103 | 66.0 | 18.6 | 25.3 |
| read rodata 128 KB (MB/s) | 16.6 | 16.6 | 16.6 | 16.5 | 12.7 | 8.67 |
| code flash straight 8,192 (I-cache miss) | 144 | 144 | 144 | 145 | 267 | 276 |
| code flash straight 4,096 (fits core 1's I-cache) | 3.77 | 3.74 | 3.77 | 3.82 | 4.55 | 4.34 |
| code one 256-op pass, warm | 4.81 | 4.81 | 4.81 | 4.81 | 13.7 | 9.34 |
| internal RAM read / chase | unchanged (512 MB/s, 2 cycles) under every hog | | | | | |
| hog's own rate on core 0 | — | 13.7 k loops/ms | 2.1 GB/s swept | 76 MB/s swept | 16 MB/s swept | 0.23 calls/ms (≈ 530 ns per op) |

### 4.10 SD card at 40 MHz (4-bit)

| Measurement | Plus | E-Ink 4 (1-bit, 004 §4.8) |
|---|---|---|
| Sequential read, internal buffer, MB/s at 512 B / 1 K / 2 K / 4 K / 8 K / 16 K / 32 K / 64 K | 2.59 / 3.10 / 5.94 / 10.3 / 12.8 / 14.8 / 17.1 / 17.5 (197 µs per 512 B call, 3.75 ms per 64 KB call) | 1.90 / 2.55 / 3.24 / 3.97 / 4.42 / 4.72 / 4.84 / 4.84 |
| Sequential read into a PSRAM buffer, 4 K / 64 K | 9.22 / 11.7 MB/s | 3.86 / 3.97 |
| Write, internal buffer, 512 B / 4 K / 16 K / 64 K (with the final fsync) | 0.54 / 4.93 / 12.4 / 13.8 MB/s (0.54 / 4.84 / 11.8 / 13.1); 4 MB at 64 K: 14.8 | 0.76 / 3.08 / 4.27 / 4.72; 4.68 |
| Write from a PSRAM buffer, 4 K / 64 K | 5.11 / 9.14 MB/s | 3.24 / 3.75 |
| Create / final `fsync` / `close` | 0.68–0.78 ms / 3.95–3.97 ms / 32–43 µs | 1.2–1.9 ms / 2.8–2.9 ms / 44–50 µs |
| `unlink` of 256 KB / 1 MB | 4.6 ms / 4.6–6.6 ms | 4.0 / 4.0–6.1 ms |
| Random read, 4 MB file, med (p95): 4 KB aligned / 4 KB unaligned / 64 B / 4 KB aligned into PSRAM | 0.49 (0.55) / 0.90 (1.06) / 0.27 (0.47) / 0.52 (0.58) ms | 1.05 / 1.48 / 0.28 / 1.07 ms |
| `lseek` alone, `O_RDONLY` / `O_RDWR` | 244 / 395 µs per call | 275 / 388 |
| `lseek` + 1-byte read, `O_RDONLY` / `O_RDWR`, med (p95) | 249 µs (256) / 426 µs (639) | 292 (295) / 318 (602) |
| `fsync` after a 4 KB append, med (p95, max); the `write` itself | 0.94 ms (3.89, 3.93); 0.67 ms (1.36) | 0.71 (2.78, 7.45); 1.28 (1.65) |
| `fsync` with nothing pending | 7 µs | 6 |
| `open` + `close`, 4 MB file `O_RDONLY` / `O_RDWR` | 1.07 ms / 0.54 ms (close 33–34 µs) | 1.77 / 1.16 |
| `stat` of the 4 MB file / of a missing name | 0.59 / 0.52 ms | 1.11 / 1.03 |
| Directory of 128 files: create each / full scan / stat each / open a missing name / unlink each (med) | 3.62 ms / 5.80 ms per scan / 1.60 ms / 2.42 ms / 2.39 ms | 4.68 / 8.87 / 2.44 / 3.40 / 2.95 |
| Cleanup | scratch directory gone, free space equal to before (`ok=1`) | same |

The two runs are on different boards and possibly different cards; card-level numbers (fsync, unlink, small
writes) compare cards as much as boards.

## 5. Interpretation `[inference]`

- **PSRAM miss ≈ 136 cycles (425 ns) per 64 B line** once the working set exceeds the 64 KB data cache (between 64 KB
  and 96 KB: a cyclic walk 1.5 × the size of a 2-way cache misses on nearly every hop). Below it, PSRAM through the
  cache costs 2 cycles per dependent load, like internal RAM. A dirty eviction adds ≈ 78 cycles (`chase_rmw` 214).
  An address-order walk is slightly cheaper (126) than a random one: no prefetch (autoload is off), but some locality
  in the PSRAM or its controller. Per byte the Plus moves PSRAM data ≈ 2.4 × faster than the E-Ink 4 (64 B per
  425 ns against 32 B per 512 ns): read 118 vs 58 MB/s, write 103 vs 35 MB/s.
- **Misses do not overlap with work.** A streaming read pays the miss plus the loop's own cycles for each line:
  0.62 cycles/B × 64 B ≈ 40 cycles + 136 = 176 cycles per line = 116 MB/s, against 118 measured. Write-allocate +
  write-back: 64 B per 214 cycles = 96 MB/s, against 103 measured.
- **The cold struct copy is mostly line misses**: 1,024 B = 16 lines × (136 + 214) = 5,600 cycles plus the hot copy's
  717 gives 6,317, against 5,960 measured (some of the copy work hides behind the misses).
- **Stride 256 / 512 costs 168 instead of 128 cycles per miss** (PSRAM) and 1,229 instead of 1,168 (flash). That the
  extra ≈ 40 / 60 cycles come from crossing a page or bank of the memory or of the MMU is a guess `[to-verify]`.
- **Flash is the slow tier, slower than on the E-Ink 4.** A `.rodata` line miss costs ≈ 1,170–1,230 cycles
  (3.65–3.84 µs per 64 B, 16.6 MB/s streaming), against 288 cycles (1.2 µs per 32 B, 27.2 MB/s) on the E-Ink 4. In DIO
  at 80 MHz a 64 B read is ≈ 256 clocks of data plus command, address and dummy ≈ 280 clocks = 3.5 µs, which fits the
  measurement; the E-Ink 4 ran QIO (§1). **Code fetched from flash costs the same per line**: 144 cycles per op ×
  8.56 ops per 64 B line ≈ 1,230 cycles per line.
- **Code that misses the I-cache runs ≈ 48 × slower** than warm or IRAM code (144 vs 3.00 cycles per op; E-Ink 4:
  17 ×), and ≈ 2 × slower in absolute time than on the E-Ink 4 (450 vs 218 ns per op). The other side: the I-cache is
  per core and twice as large (32 KB, 30 KB of straight-line code ran at 3.77), so a hot path up to ~30 KB per core
  stays resident and a busy core 0 does not evict it (§4.9). IRAM gains nothing over warm flash code.
- **Cache misses of the two cores interfere, asymmetrically** (measured; the mechanism is `[to-verify]`):
  - Flash traffic on core 0 (`rodata` or `code` hog) makes core 1's **PSRAM** misses ≈ 3.6–4 × slower
    (136 → 493–550 cycles), although flash and PSRAM have separate MSPI controllers. The added ≈ 360–410 cycles
    (≈ 1.2 µs) are about a third of one flash line fill (≈ 1,200 cycles), so this is not strict one-miss-at-a-time
    serialisation, and the flash hog itself keeps its rate (≈ 16 MB/s, as alone).
  - The other direction is almost free: a PSRAM stream on core 0 leaves core 1's flash misses unchanged
    (144 → 145 cycles per op, rodata 16.6 → 16.5 MB/s).
  - Same-port pairs look like sharing: flash against flash 144 → 267–276 per op (the code hog drops to ≈ 530 ns
    per op itself), PSRAM against PSRAM 136 → 241 per miss (the PSRAM hog sweeps 76 MB/s).
  - A PSRAM stream on core 0 also **evicts core 1's 64 KB working set** from the shared data cache (2 → 221 cycles; a
    32 KB set mostly survives in the 2-way cache). I-cache fills on core 0 (`code` hog) leave core 1's data cache
    and its own I-cache contents alone (64 KB data set: 2.00; 30 KB of code: 3.77 → 4.34).
  - A register loop or internal-RAM traffic on core 0 changes nothing on core 1.
  - Consequence: on this board a core that streams flash (`.rodata` tables, code larger than the I-cache) slows the
    other core's PSRAM work by up to 4 ×; keep such streams off the time-critical core's critical path.
- **Arithmetic**: integer ops 3.5 cycles per dependent shift-xor-add step and multiply-add, no ILP visible
  (`alu_indep4` = `alu_dep`), 32-bit divide 14.6. Single-precision float including divide is hardware (4–5 cycles,
  divide 23: 3.4 × faster than the S3's ROM call). `double` is soft-float on both chips; on the Plus `double` add is
  **slower in time** than on the E-Ink 4 (279 vs 215 ns), multiply and divide are faster (270 vs 412, 1,112 vs 2,539
  ns). Keep hot arithmetic in `float` or integers.
- **Calls** cost ≈ 4 cycles over inline and stay flat with recursion depth (13 cycles per level up to 32): there are
  no register windows to spill (E-Ink 4: 15 → 42 cycles per level).
- **Branches**: a predictable pattern costs 8 cycles per byte against 10.4 random (E-Ink 4: 13–14 in every pattern),
  consistent with the enabled branch predictor.
- **Allocator**: a malloc + free pair ≈ 1,550–1,650 cycles (≈ 5 µs) in every class; batch malloc from PSRAM is cheaper
  than from internal RAM (≈ 840–900 vs 1,140–1,320), as on the E-Ink 4.
- **DMA** does not beat the CPU's `memcpy` within internal RAM or from PSRAM, but it frees the CPU and the AXI GDMA
  is ≈ 2–3 × the AHB GDMA. Per request there is a fixed cost: from 4 KB to 32 KB requests int→int goes from 86.6 to
  263 MB/s, i.e. ≈ 36 µs per request (start, cache maintenance, completion interrupt, task wake-up) on top of ≈ 2.8 ns
  per byte. Requests should be large.
- **SD** at 40 MHz 4-bit: sequential reads reach 17.5 MB/s from 64 KB blocks (bus limit 20 MB/s), 10.3 MB/s at 4 KB;
  writes 13–15 MB/s from 64 KB blocks. A random 4 KB read costs ≈ 0.49 ms aligned, 0.90 ms unaligned (the partial
  first and last sectors through FatFs's sector buffer), 64 B ≈ 0.27 ms. The per-call costs of FatFs (`lseek` ≈ one
  sector read, 244 µs; `stat` ≈ 0.5–0.6 ms; `open` 0.5–1.1 ms; directory operations 1.6–3.6 ms in a 128-entry
  directory) are 1.2–2 × lower than on the E-Ink 4 but dominate small accesses. Reads into a PSRAM buffer lose
  ≈ 10–33 % (more than on the E-Ink 4: the bus is faster, the bounce through internal RAM is not).

## 6. Limits

- One board, one card, one run, one temperature; core 0 idle but not stopped, except in §4.9.
- Interrupts are masked only on core 1 and only inside timed repetitions; the allocator, dma and sd suites run with
  interrupts on.
- The cache sizes and ways are what the ROM's `Cache_Get_Mode` reports (an API the ROM header asks applications not to
  use) plus the measured fit and knee; the TRM was not checked.
- `call_*` and `code` costs depend on code layout (see Provenance); they are orders of magnitude, not constants.
- The hog duty cycle is ≈ 90 % or more (one 10 ms tick of sleep every 100 ms, `CONFIG_FREERTOS_HZ=100`), so §4.9
  medians show a loaded core 0, not a constant load; maxima include unloaded intervals.
- The dma suite times a blocking wait with core 1's cycle counter (checked against `esp_timer` only while busy). The
  timed work it reports adds up to ≈ 2.6 s of its 3.4 s wall time, the rest being untimed buffer refills and checks,
  so the counter did not stop while the core waited `[inference]`.
- `alloc frag` and `sd cleanup` compare exact free-byte counts (`ok` can read 0 without a leak, see 004 §6).
- SD figures depend on the card model and its state; the card here is not identified.

## 7. Flash in QIO [measured, 2026-12-05]

Sections 1–5 were measured with the flash in DIO. The bootloader is now built in QIO (CLAUDE.md, research/005), and
the flash-bound lines were run again (`bench cpu mem chase stride code`, all `bad=0`, same checksums):

| Measure | DIO | QIO |
|---|---|---|
| `SPI_MEM_C_CTRL_REG` | `00ac200c` (`FREAD_DIO`) | `012c200c` (`FREAD_QIO`, bit 24) |
| `.rodata` stream read / memcpy to internal | 16.6 MB/s | 29.2 MB/s |
| `.rodata` line miss (stride 64) | 1,168 cycles (3.65 µs) | 640 cycles (2.00 µs) |
| Code from flash, I-cache miss (`straight_8192`) | 144.1 cycles per op | 82.3 cycles per op |
| `call_256ops`, cold I-cache | 145.7 cycles per op | 83.0 cycles per op |

Flash misses cost 1.75 × less, against the 2 × of the data width; the command, address and dummy phases do not
shrink by the same factor `[inference]`. Hot code, IRAM and PSRAM lines are unchanged. The E-Ink 4's `.rodata`
stream (27.2 MB/s, QIO, 32 B lines) is now slightly behind the Plus.

Cross-core interference (§4.9, §5) again in QIO (`bench mem chase code` with each hog, all `bad=0`); DIO → QIO:

| Core 1 line | none | psram hog | rodata hog | code hog |
|---|---|---|---|---|
| chase PSRAM 1 MB (cycles per miss) | 136 → 136 | 241 → 241 | 550 → **410** | 493 → **415** |
| chase_rmw PSRAM 1 MB | 214 → 214 | 325 → 325 | 650 → 499 | 623 → 480 |
| read PSRAM 1 MB (MB/s) | 118 → 118 | 86.7 → 86.3 | 20.3 → **32.1** | 29.5 → **29.3** |
| write PSRAM 1 MB (MB/s) | 103 → 103 | 66.0 → 66.0 | 18.6 → 32.1 | 25.3 → 29.0 |
| hog's own rate on core 0 | | 76 MB/s | 16 → 29 MB/s swept | 0.23 → 0.41 calls/ms |

- A flash hog still costs core 1's PSRAM misses ≈ 3 × (136 → 410–415 cycles, from ≈ 3.6–4 ×), while the hog itself
  moves about 1.8 × more flash traffic. The added time per PSRAM miss fell from ≈ 360–410 to ≈ 275 cycles.
- A PSRAM stream on core 1 still drops to ≈ 29–32 MB/s while core 0 streams flash: QIO does not remove the risk to
  the panel engine (§5), it only shortens it. The PSRAM-against-PSRAM line is unchanged.

How it was settled:
- JEDEC `85 2018` (Puya, 128 Mbit by the size byte) `[measured, esptool flash-id]`. The S31 has no in-package
  flash; the board routes WP#/HOLD# to it, since quad reads work.
- ESP-IDF 6.1.1 has no Puya entry in the bootloader's QE table, so the bootloader takes the default entry
  (QE = status register 2 bit 1, read 0x35, write 0x31), reads it back, and stays in DIO if the bit did not set
  `[source] bootloader_support/bootloader_flash/src/flash_qio_mode.c`. The boot log reads
  `Enabling default flash chip QIO` then `SPI Mode : QIO`. QE is non-volatile in the flash and stays set if the
  bootloader goes back to DIO.
- `esptool read-flash-status` gives inconsistent values on this chip (0x0000 through the stub, other values from
  the ROM), so the status registers were not read directly.
- The stock app in `ota_0` boots and runs (Wi-Fi up, its system monitor reporting) under the QIO bootloader.
- Others: the stock bootloader and app headers and the vendor's open-source Plus config say DIO; CrossMux's Plus
  target sets `flash_mode = qio` (`memory_type = qio_opi`) `[community]`.

## 8. Cache counters and heap map in bunko on the Plus [measured, 2026-12-06]

Tools: bunko's debug console (bunko `firmware/components/bk_ui/dbg_perf.c`, design/021 §17.6): `cstat start|stop`
(the L1 access counters and each core's `mcycle` / `minstret`, accumulated in 64 bits by a sampler task per core
every 200 ms: a busy core wraps a 32-bit counter in seconds), `cstat spin CORE MS` (a pinned PSRAM stream through a
flash loop), `heapmap [int|dma] [N]` (a `heap_caps_walk` of the heaps: per region, the N largest holes with their
neighbours, and every used block of 2 KB or more). The callers of the long-lived blocks came from a debug build with
heap tracing (`sdkconfig.defaults.plus.trace`: `HEAP_TRACING_STANDALONE`, depth 4, which on RISC-V needs
`ESP_SYSTEM_USE_FRAME_POINTER`; app only, its bootloader would exceed 0x6000), symbolised with `addr2line`.

### 8.1 What the counters count

- Registers `[source]` `soc/esp32s31/register/soc/cache_reg.h:3210-3770`: `CACHE_L1_CACHE_ACS_CNT_CTRL_REG` (+0x180)
  enables (bits 0–7) and clears (bits 16–23) per bus; IBUS0/1 and DBUS0/1 each have HIT, MISS, CONFLICT and
  NXTLVL_RD counters, the DBUSes also NXTLVL_WR (write-backs); IBUS2/3 and DBUS2/3 are reserved.
- **Bus = core** `[measured]`: `cstat spin 0` moved DBUS0 only (DBUS1 stayed at 0), `cstat spin 1` moved DBUS1; the
  pinned loop's fetches showed on IBUS0 / IBUS1 the same way.
- **NXTLVL_RD = lines fetched from flash or PSRAM; MISS is not an event count** `[measured]`: in the spin (one byte
  load per 64 B line of a 256 KB PSRAM buffer, so every load misses) NXTLVL_RD was 3.85 M lines in 2 s (246 MB, the
  §4.2 PSRAM read rate) while MISS read 609 M, about 45 % of the core's cycles: MISS counts retries while a miss is
  outstanding, i.e. it measures stall, not misses. HIT ≈ completed accesses. Below, the miss figure that matters is
  NXTLVL_RD; MISS / cycles is the stall share.
- **`mcycle` keeps counting in idle** (`wfi`): cycles were 99.4–100 % of wall time even with an idle core, so CPI over
  a window mixes idle; instructions per second (`minstret`) is the work measure. `minstret` exists on the S31
  (`cstat probe`: 501,546 instructions for a 100,000-step loop, 604,087 cycles).

### 8.2 Scenarios (bunko 0.1.4 + the tools, both slots the same build)

| Scenario (window) | Core 0 MIPS / core 1 MIPS | I-lines fetched core 0 / 1 | D-lines read core 0 / 1 (write-backs) | D conflicts each bus |
|---|---|---|---|---|
| Home, idle (6.4 s) | 3.7 / 1.2 | 16,329 / 91 | 4 / 0 | 0 |
| Open 连城诀 + 10 FAST turns (33.3 s) | 41.2 / 19.9 | 365,578 / 3,806 | 3.61 M (1.37 M) / 2.39 M (0.36 M) | 23.4 M / 23.3 M |
| One CLEAN refresh (5.2 s) | 28.8 / 20.5 | 15,011 / 93 | 456 k (127 k) / 388 k (57 k) | 3.8 M / 3.8 M |
| Open the English novel + 5 turns (22.2 s) | 33.6 / 17.1 | 151,060 / 1,518 | 2.01 M (0.75 M) / 1.36 M (0.20 M) | 13.3 M / 13.2 M |
| Wi-Fi join + HTTPS catalog, book open (31.4 s) | 6.5 / 3.9 | 151,865 / 1,764 | 823 / 16 | 5.6 k / 5.4 k |

`[inference]` from these and §7 (QIO line miss 2.0 µs, PSRAM line ≈ 0.55 µs):
- Instruction misses are a core-0 matter: about 11,000 lines/s while reading CJK ≈ 22 ms of core-0 stall per second
  (2 %); core 1 (the panel worker, the reader's second task) runs from cache (3,806 lines in 33 s).
- PSRAM data traffic is the larger cost: reading CJK, core 0 fetched 3.61 M lines (231 MB, ≈ 2 s of 33 s) and core 1
  2.39 M; a CLEAN refresh alone moves ≈ 54 MB (48 phases × reading `glass` + `target`, 2 × 416 KB, and writing a
  208 KB phase), i.e. the panel's PSRAM traffic, not code, dominates a refresh.
- CONFLICT is equal on both buses and grows with two busy cores: the two cores contend for the shared L1 D-cache.
- Wi-Fi + TLS works mostly from code on core 0 (151,865 instruction lines in 31 s, as many as the English book's
  open and turns) with almost no PSRAM data.

### 8.3 Heap map (internal)

The internal heap is four regions, not one:

| Region | Range | Size | Content |
|---|---|---|---|
| main | 0x2f035e70–0x2f07afb0 | 283 KB | everything below |
| reserve pool | 0x2f03bb4c, 32 KB | 32,767 B | `esp_psram_extram_reserve_dma_pool` (`CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL`), carved out of main at boot; **free (32,020 B) in every scenario** |
| RTC RAM | 0x2e0010b4, 28 KB | 28,468 B | **free (27,724 B) in every scenario** |
| startup stack | 0x2f07afb0, 16 KB | 16,832 B | reclaimed ROM-boot stack; full (idle tasks, small blocks) |

So "105 KB free, largest 40–45 KB" is mostly two never-used regions (60 KB) plus one hole in main; main itself holds
230–235 KB of long-lived blocks:

| Block | Size | Allocated by (traced) |
|---|---|---|
| panel pair LUT | 65,536 | `plus_engine_init` < `kiban_panel_init` |
| reader build task stack | 40,960 | `xTaskCreatePinnedToCore` < `bk_reader_start` |
| reader render task stack | 20,480 | `bk_reader_start` |
| UI task stack | 8,192 | `bk_ui_start` |
| Wi-Fi `pp` task stack (while joined) | 6,656 | `pp_create_task` |
| panel coordinator stack | 6,144 | `kiban_panel_init` |
| panel worker stack, panel DMA zero block, timer task, console, input, NVS page, SD bounce, FreeType raster pool | 4,096 each | `plus_engine_init`, `dma_setup`, `init_timer_task`, `esp_console_new_repl_stdio`, `ui_input_start`, NVS, `sd_config`, `bk_raster_open` |
| lwIP thread, event loop, watchdog, guard, reader queue | 2.6–3.6 KB | `sys_thread_new`, `esp_event_loop_create`, `bk_wd_start`, `ui_guard_start`, `bk_reader_start` |

Fragmentation proper: main's one hole (45,104 B at boot) is split by the FreeType pool (4 KB, `bk_raster_open`) when
a book opens (→ 38,440), shrinks to 7,004 B while Wi-Fi is joined (min-ever 24,104 B), and after `net off` stays
split (29,188 + 7,004 + 2.6 KB holes) by small blocks Wi-Fi leaves behind: `esp_timer_create` < `ets_timer_setfn`
(32 B each) and `lock_init_generic` queues (84 B) between the holes.

### 8.4 Recommendations (not done)

| Change | Expected gain |
|---|---|
| Use the two idle regions: lower `CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL` (check which DMA users need it: SDMMC bounce, panel DMA are already allocated elsewhere) and give RTC RAM a user (e.g. a task stack or static buffers via `MALLOC_CAP_RTCRAM`/placement) | up to 60 KB internal back, 32 KB of it contiguous |
| Reader build task stack (40 KB) in PSRAM if it never runs with the cache disabled (check its flash/NVS writes) | 40 KB contiguous in main |
| Panel: one pass over `glass`/`target` per phase is ≈ 0.8 MB of PSRAM reads; a per-refresh transition buffer (from/to packed once) would halve it | ≈ −25 MB PSRAM traffic per CLEAN; less two-core contention |
| Wi-Fi leftovers: create the Wi-Fi timers and locks once at boot (the prelude) instead of per join, or join before the reader allocates | main's hole stays whole after Wi-Fi |
| Find the core-0 I-miss hotspots by sampling (a PC sampler on the tick, mapped with `addr2line`) before moving code to IRAM | targets the 2 % I-stall while reading and the Wi-Fi path |

### 8.5 The recommendations tried [measured, 2026-12-06]

Each one alone in bunko on the Plus, the same scenarios before and after; the table with all numbers is bunko
design/021 §17.7.

- **Reserve pool 32 → 8 KB** (bunko sdkconfig): unused in every scenario; main's largest hole +24.5 KB. Kept.
- **RTC RAM**: already the heap's internal fallback (caps priority 1 = DEFAULT | INTERNAL); nothing to gain.
- **The reader's 40 KB stack in PSRAM** (it is the render task's, not the build task's as §8.3 had it): hole with a
  book open 63 → 104 KB, page preparation unchanged within noise. Kept (bunko).
- **Packed transitions in the panel engine** (one 4 bpp plane of (from, to) indices when a region holds ≤ 16 pairs,
  a 256-entry LUT per phase; byte-identical to `phase_line` over every waveform and phase in a host test): slot-ready
  max 10.96 → 7.0 ms and PSRAM line fills per CLEAN 844 k → 553 k, but packing a page costs 30–37 ms on one core
  (14 ms for a blank screen) and did not overlap the power-up even on the coordinator task (the I2C power-up waited
  for it): FAST total median 648 → 682 ms, CLEAN 974 → 1002 ms. The scan length is set by the waveform period and
  late slots were already 0, so the saving only buys headroom. **Not kept**; worth revisiting only if late slots
  return (e.g. a shorter period) or if the pack can be fused into the target fill.
- **Wi-Fi objects at boot**: `esp_wifi_start` + `stop` in the prelude does not create the 32 B timer and 84 B lock
  (they come with the first association), +97 ms boot. Not kept.
- **PC sampler** (bunko `psamp`: a general-purpose timer per core records `mepc`; host symbolisation with the ELF):
  `phase_line` is 47 % (core 0) / 86 % (core 1) of busy samples while reading and 78 / 99 % in a CLEAN; it fetches
  almost nothing from flash, so no IRAM move. `kiban_panel_submit` itself is 13–18 % of core 0's busy samples,
  ≈ 80–105 ms per refresh outside the scan (the per-pixel target fill and the 416 KB glass copy): the next target,
  as code, not placement.

## 9. Open items

- The `dma` suite and `hog=` exist in the E-Ink 4 build but were never run there (whether the S3's heap gives
  `MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA` blocks is untested); on the S3 both cores share one I-cache, so `hog=code`
  should evict core 1's hot code there `[inference]`.
- PSRAM controller registers (`psram_clock`, `psram_sram_clk`) are recorded but not decoded into the actual bus clock.
- The stride-256 penalty (§5) and the cheaper address-order walk point at PSRAM page or controller behaviour
  `[to-verify]`.
- Reads into a PSRAM buffer: the bench's PSRAM buffers are not 64 B aligned; whether an aligned PSRAM buffer reaches
  the internal-buffer rate (`SOC_SDMMC_PSRAM_DMA_CAPABLE`) is `[to-verify]`.
- PIE (`xespv`) and hardware loops (`xesploop`) are not used by the compiler here; candidates as on the S3: glyph blits,
  rotation, bit-depth conversion.
