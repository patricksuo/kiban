// S3 console command: the phase engine into the bus with the rails off (design/004 §7).
#pragma once
#include "driver/i2c_master.h"
int spike_s3_cmd(int argc, char **argv);
int spike_bench_cmd(int argc, char **argv);
int spike_s3data_cmd(int argc, char **argv);
i2c_master_bus_handle_t spike_bus(void);   // the I2C bus of panel_spike.c
