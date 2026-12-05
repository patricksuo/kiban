// S3 console command: the phase engine into the bus with the rails off (design/004 §7).
#pragma once
#include "driver/i2c_master.h"
int spike_s3_cmd(int argc, char **argv);
int spike_bench_cmd(int argc, char **argv);
int spike_s3data_cmd(int argc, char **argv);
int spike_s4_cmd(int argc, char **argv);   // spike_s4.c
int spike_s5_cmd(int argc, char **argv);   // spike_s4.c (geometry image: s5_pattern.c)
int spike_s6_cmd(int argc, char **argv);   // spike_s4.c (mode images: s6_pattern.c)
int spike_s7_cmd(int argc, char **argv);   // spike_s4.c (calibration cards: s7_card.c)
int spike_s7ramp_cmd(int argc, char **argv); // spike_s4.c
int spike_s8_cmd(int argc, char **argv);   // spike_s4.c (abort at phase 20 of CLEAN, then recovery)
int spike_s9_cmd(int argc, char **argv);   // spike_s4.c (soak)
int spike_keys_cmd(int argc, char **argv); // spike_s4.c
i2c_master_bus_handle_t spike_bus(void);   // the I2C bus of panel_spike.c
