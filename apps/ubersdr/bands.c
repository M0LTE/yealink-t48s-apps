// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * bands.c: the bands a tap or a key can go to, and the mode and filter that
 * suit each. Frequencies are the usual Region 1 centres; the band is a view
 * and a tuning point, not a limit, and free tuning goes anywhere in 0-30 MHz.
 */
#include "app.h"

const uber_band uber_bands[] = {
    /* name    low         high        tune        mode    low Hz  high Hz  span */
    {"160m", 1800000, 2000000, 1840000, "lsb", -2750, -50, 200000},
    {"80m", 3500000, 3800000, 3650000, "lsb", -2750, -50, 300000},
    {"60m", 5351500, 5366500, 5355000, "usb", 50, 2750, 15000},
    {"40m", 7000000, 7200000, 7074000, "lsb", -2750, -50, 200000},
    {"30m", 10100000, 10150000, 10136000, "cwu", 450, 950, 50000},
    {"20m", 14000000, 14350000, 14074000, "usb", 50, 2750, 350000},
    {"17m", 18068000, 18168000, 18100000, "usb", 50, 2750, 100000},
    {"15m", 21000000, 21450000, 21074000, "usb", 50, 2750, 450000},
    {"12m", 24890000, 24990000, 24915000, "usb", 50, 2750, 100000},
    {"10m", 28000000, 29700000, 28074000, "usb", 50, 2750, 1700000},
    {"MW", 531000, 1602000, 1000000, "am", -4500, 4500, 1071000},
    {"SW", 5900000, 26100000, 6000000, "am", -4500, 4500, 2000000},
};

const int uber_band_count = (int)(sizeof uber_bands / sizeof *uber_bands);
