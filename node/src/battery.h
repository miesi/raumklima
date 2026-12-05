#pragma once
// LiPo on the battery pads of the XIAO (README "Battery").
int battery_init(void);
// cell voltage in mV, or a negative error. Switches the divider on only for the measurement.
int battery_read_mv(void);
