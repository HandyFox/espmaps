#pragma once

// Starts reading the GPS receiver on a UART and feeds its bytes to `feed`.
// Pins and baud rate come from DATA_ROOT/config.txt (gps_rx, gps_tx,
// gps_baud); the baud rate is detected when not given.
void gps_start(const char *data_root, void (*feed)(const char *data, int len));
