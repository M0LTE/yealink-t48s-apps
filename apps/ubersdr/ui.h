/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * ui.h: the screens, the input and the app's own state. main.c owns an
 * uber_ui and pumps it; everything else is in ui.c.
 */
#ifndef UBERSDR_UI_H
#define UBERSDR_UI_H

#include <pthread.h>
#include "app.h"

enum { SC_LIST, SC_CONNECTING, SC_RX, SC_FREQ };

typedef struct uber_ui {
    t48_surface *scr;
    t48_surface *flip;      /* the buffer to draw next, when the shell can flip */
    int use_flip;

    pthread_mutex_t lock;
    uber_list list;
    char my_receiver[200];
    char directory[240];
    char password[64];
    char cache[240];
    pthread_t fetch_thread;
    volatile int fetching;
    int fetch_seen;
    volatile int dirty;
    long long last_draw;
    int sp_seen;            /* the spectrum serial the last draw included */

    spectrum sp;
    uint32_t wf_px[SPEC_ROWS][800];   /* rendered waterfall rows, no overlay */
    int wf_serial;                    /* the spectrum serial in wf_px */
    int wf_w;                         /* the width they were rendered for */
    int wf_bins;
    long long wf_center, wf_span;     /* and the view */

    audio au;
    net_state ns;
    uber_net *net;
    uber_instance current;
    int net_wanted;

    int screen;
    int soft_page;          /* the T46's second soft key page */
    int paused;
    int sel, top;
    int selected;

    long long freq;
    char mode[8];
    int bwlow, bwhigh;
    int filter;
    int step;
    int band;

    long long center;
    long long span;
    double bin_hz;

    int volume;
    int muted;

    int hold_key;           /* the tuning key held down, or 0 */
    long long hold_next;    /* when the next repeat is due */
    int hold_n;             /* repeats so far, for the acceleration */

    int dragging;
    int drag_x;
    int drag_moved;
    long long drag_center;
    int drag_start_y;
    int drag_top;

    t48_kbd kbd;
    int kbd_on;

    char notice[160];
    int notice_bad;
} uber_ui;

int ui_init(uber_ui *u);
void ui_event(uber_ui *u, const t48_event *ev);
int ui_due(uber_ui *u);
void ui_draw(uber_ui *u);
void ui_close(uber_ui *u);

#endif
