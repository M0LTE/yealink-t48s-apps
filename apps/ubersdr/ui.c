// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * ui.c: the two screens. The list of receivers, and the receiver itself:
 * a wide waterfall, a frequency scale and marker, band and mode buttons, and
 * the filters, mute and volume. It lays itself out for the T48S (800x480,
 * touch) and the T46S (480x272, no touch, four soft keys), and it never draws
 * while the network thread is holding a lock for longer than it takes to copy
 * a row.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "app.h"
#include "ui.h"

#define TH t48_theme_now()
#define SMALL (t48_ui_is_small())
#define BAR (t48_has_softkeys() ? T48_UI_BAR_H : 0)
#define HEAD (t48_ui_head_h())

/* ---------- modes and filters ---------- */

typedef struct mode_def {
    const char *key, *label;
    int n, width[4], def;
} mode_def;

static const mode_def modes[] = {
    {"usb", "USB", 4, {1800, 2400, 2700, 3000}, 2},
    {"lsb", "LSB", 4, {1800, 2400, 2700, 3000}, 2},
    {"cwu", "CW-U", 2, {250, 500}, 1},
    {"cwl", "CW-L", 2, {250, 500}, 1},
    {"am", "AM", 3, {6000, 9000, 12000}, 1},
};
#define NMODES ((int)(sizeof modes / sizeof *modes))
#define CW_PITCH 700

static int mode_index(const char *key)
{
    for (int i = 0; i < NMODES; i++)
        if (!strcmp(modes[i].key, key)) return i;
    return 0;
}

static void mode_edges(int mi, int filter, int *low, int *high)
{
    int w = modes[mi].width[filter < 0 || filter >= modes[mi].n ? modes[mi].def : filter];
    switch (mi) {
    case 0: *low = 50; *high = 50 + w; break;
    case 1: *high = -50; *low = -50 - w; break;
    case 2: *low = CW_PITCH - w / 2; *high = CW_PITCH + w / 2; break;
    case 3: *low = -CW_PITCH - w / 2; *high = -CW_PITCH + w / 2; break;
    default: *low = -w / 2; *high = w / 2; break;
    }
}

static int filter_for_width(int mi, int width)
{
    int best = 0, bd = 1 << 30;
    for (int i = 0; i < modes[mi].n; i++) {
        int d = modes[mi].width[i] - width;
        if (d < 0) d = -d;
        if (d < bd) { bd = d; best = i; }
    }
    return best;
}

static void fmt_width(char *out, size_t n, int width)
{
    if (width >= 1000 && width % 1000 == 0) snprintf(out, n, "%dk", width / 1000);
    else if (width >= 1000) snprintf(out, n, "%.1fk", width / 1000.0);
    else snprintf(out, n, "%d", width);
}

static const int steps[] = {100, 1000, 3000, 5000, 9000, 10000, 100000, 1000000};
static const char *const step_labels[] = {"0.1k", "1k", "3k", "5k", "9k", "10k", "100k", "1M"};
#define NSTEPS ((int)(sizeof steps / sizeof *steps))
#define STEP_DEFAULT 0
#define STEP_MW 4
#define STEP_SW 3
#define STEP (steps[u->step])
#define STEP_LABEL (step_labels[u->step])

/* ---------- formatting ---------- */

static void fmt_freq(char *out, size_t n, long long hz)
{
    if (hz < 0) hz = 0;
    if (hz > 30000000) hz = 30000000;
    snprintf(out, n, "%lld.%03lld.%03lld", hz / 1000000, (hz / 1000) % 1000, hz % 1000);
}

static void fmt_mhz(char *out, size_t n, long long hz)
{
    snprintf(out, n, "%.3f", hz / 1000000.0);
}

static long long clamp_hz(long long hz)
{
    if (hz < 0) return 0;
    if (hz > 30000000) return 30000000;
    return hz;
}

/* Ask the receiver for more than the view, so a pan or a zoom step out still
 * has data at the edges. Two and a half times survives the receiver rounding
 * its bin width down; the receiver caps at 30 MHz. */
static long long source_span(long long view)
{
    long long s;
    if (view <= 0) return 30000000;
    s = view * 5 / 2;
    if (s > 30000000 || s < view) s = 30000000;
    return s;
}

static void tune_to(uber_ui *u, long long f);
static void zoom_set(uber_ui *u, long long span);

static long long nice_step(long long span, int width)
{
    /* one label about every 100 pixels, rounded to 1, 2 or 5 times a power */
    long long want = span / (width / 100 < 1 ? 1 : width / 100);
    long long p = 1;
    while (p * 10 <= want) p *= 10;
    if (want <= p) return p;
    if (want <= p * 2) return p * 2;
    if (want <= p * 5) return p * 5;
    return p * 10;
}

/* ---------- data the view needs ---------- */

static int list_count(uber_ui *u)
{
    int n;
    pthread_mutex_lock(&u->list.lock);
    n = u->list.n;
    pthread_mutex_unlock(&u->list.lock);
    return n;
}

static void list_copy_visible(uber_ui *u, uber_instance *out, int top)
{
    pthread_mutex_lock(&u->list.lock);
    for (int i = 0; i < 8; i++)
        if (top + i < u->list.n) out[i] = u->list.items[top + i];
    pthread_mutex_unlock(&u->list.lock);
}

static void sp_geometry(uber_ui *u, long long *center, long long *span, double *bin_hz, int *bins, int *ok)
{
    pthread_mutex_lock(&u->sp.lock);
    *center = u->sp.center_hz;
    *span = u->sp.span_hz;
    *bin_hz = u->sp.bin_hz;
    *bins = u->sp.bins;
    *ok = u->sp.config_ok;
    pthread_mutex_unlock(&u->sp.lock);
}

static void audio_now(uber_ui *u, int *open, int *muted, int *volume, int *have, float *power, float *noise)
{
    pthread_mutex_lock(&u->au.lock);
    *open = u->au.open;
    *muted = u->au.muted;
    *volume = u->au.volume;
    *have = u->au.have_power && u->au.power_db > -900;
    *power = u->au.power_db;
    *noise = u->au.noise_db;
    pthread_mutex_unlock(&u->au.lock);
}

static void net_now(uber_ui *u, int *connected, int *connecting, int *refused, char *status, size_t sn, char *err, size_t en)
{
    pthread_mutex_lock(&u->ns.lock);
    *connected = u->ns.connected;
    *connecting = u->ns.connecting;
    *refused = u->ns.refused;
    snprintf(status, sn, "%s", u->ns.status);
    snprintf(err, en, "%s", u->ns.error);
    pthread_mutex_unlock(&u->ns.lock);
}

/* ---------- the waterfall colours ---------- */

static uint32_t lut[256];
static uint32_t db_pal[61];       /* 0 to 60 dB over the row's noise floor */
static int bin_map[1024];         /* screen x to spectrum bin, or -1 */
static int bin_map_bins, bin_map_w;
static long long bin_map_vc, bin_map_vs;   /* the displayed view */
static long long bin_map_sc, bin_map_ss;   /* and the receiver's wider view */

static void make_lut(void)
{
    for (int i = 0; i < 256; i++) {
        double x = i / 255.0;
        int r = (int)(255.0 * (1.5 - fabs(4.0 * x - 3.0)));
        int g = (int)(255.0 * (1.5 - fabs(4.0 * x - 2.0)));
        int b = (int)(255.0 * (1.5 - fabs(4.0 * x - 1.0)));
        if (r < 0) r = 0;
        if (r > 255) r = 255;
        if (g < 0) g = 0;
        if (g > 255) g = 255;
        if (b < 0) b = 0;
        if (b > 255) b = 255;
        if (i == 0) { r = g = b = 0; }
        lut[i] = T48_RGB(r, g, b);
    }
    for (int i = 0; i <= 60; i++) db_pal[i] = lut[i * 255 / 60];
}

/* The noise floor of one row: its 5th percentile, from a 256-bin histogram. */
static int row_base(const uint8_t *rp, int bins)
{
    int hist[256] = {0};
    int want, cum = 0;

    if (bins <= 0) return 0;
    for (int i = 0; i < bins; i++) hist[rp[i]]++;
    want = bins / 20;
    if (want < 1) want = 1;
    for (int v = 0; v < 256; v++) {
        cum += hist[v];
        if (cum >= want) return v;
    }
    return 0;
}

/* ---------- drawing the list ---------- */

static int list_row_h(void) { return SMALL ? 34 : 60; }
static int list_top_y(void) { return HEAD + (SMALL ? 4 : 8); }
static int list_bottom_y(t48_surface *s) { return s->h - BAR - (SMALL ? 20 : 28); }
static int list_visible(t48_surface *s) { return (list_bottom_y(s) - list_top_y()) / list_row_h(); }

static void list_adjust(uber_ui *u, t48_surface *s, int n)
{
    int vis = list_visible(s);
    if (u->sel < u->top) u->top = u->sel;
    if (u->sel >= u->top + vis) u->top = u->sel - vis + 1;
    if (u->top > n - vis) u->top = n > vis ? n - vis : 0;
    if (u->top < 0) u->top = 0;
}

static void draw_softkeys(t48_surface *s, const char *const label[4], const int role[4])
{
    if (t48_has_softkeys()) t48_ui_softkeys(s, label, role);
}

static void draw_list(uber_ui *u, t48_surface *s)
{
    uber_instance vis[8];
    int n, top, loading, done;
    char err[128];
    int row_h = list_row_h(), vis_n = list_visible(s);
    int x = SMALL ? 8 : 16, w = s->w - 2 * x;

    n = list_count(u);
    pthread_mutex_lock(&u->list.lock);
    loading = u->list.loading;
    done = u->list.done;
    snprintf(err, sizeof err, "%s", u->list.error);
    pthread_mutex_unlock(&u->list.lock);
    (void)done;

    list_adjust(u, s, n);
    top = u->top;
    list_copy_visible(u, vis, top);

    t48_ui_clear(s, TH->bg);
    t48_ui_header(s, "UberSDR", 0, 0);

    if (!n) {
        const char *m = loading ? "Loading receivers..." : "No receivers";
        t48_text_centre(s, s->w / 2, s->h / 2 - 20, SMALL ? &t48_font_normal : &t48_font_head, TH->text, m);
        if (!loading && err[0])
            t48_text_centre(s, s->w / 2, s->h / 2 + 20, &t48_font_small, TH->dim, err);
    }

    for (int i = top; i < n && i < top + vis_n; i++) {
        int y = list_top_y() + (i - top) * row_h, h = row_h - (SMALL ? 3 : 6);
        int h1 = t48_font_bold.height, h2 = t48_font_small.height;
        int ty = y + (h - (SMALL ? h1 : h1 + 2 + h2)) / 2;
        t48_ui_ink ink;
        const uber_instance *r = &vis[i - top];
        char right[64], note[160];

        if (ty < y + 1) ty = y + 1;
        t48_ui_row(s, x, y, w, h, i == u->sel, &ink);
        t48_text_fit(s, x + (SMALL ? 8 : 18), ty, w - (SMALL ? 90 : 210),
                     &t48_font_bold, ink.text, r->name);
        if (r->mine) snprintf(note, sizeof note, "%s", r->host);
        else snprintf(note, sizeof note, "%s  %s", r->callsign, r->location);
        if (!SMALL)
            t48_text_fit(s, x + 18, ty + h1 + 2, w - 210, &t48_font_small, ink.dim, note);
        if (r->mine) snprintf(right, sizeof right, "Your receiver");
        else if (r->max_clients > 0) snprintf(right, sizeof right, "%.0f km  %d/%d", r->distance_km, r->available, r->max_clients);
        else snprintf(right, sizeof right, "%.0f km", r->distance_km);
        t48_text_right(s, x + w - (SMALL ? 8 : 18), ty, &t48_font_small, ink.dim, right);
    }

    if (n > vis_n) {
        int hh = vis_n * row_h - 3, th = hh * vis_n / n;
        int sx = s->w - x - 4;
        t48_fill(s, sx, list_top_y(), 4, hh, TH->line);
        t48_fill(s, sx, list_top_y() + (hh - th) * top / (n - vis_n), 4, th, TH->dim);
    }

    if (loading) {
        t48_text_centre(s, s->w / 2, s->h - BAR - (SMALL ? 16 : 22), &t48_font_small, TH->dim, "Loading receivers...");
    } else if (u->notice[0]) {
        t48_ui_notice(s, x, s->h - BAR - (SMALL ? 36 : 44), u->notice, u->notice_bad ? T48_UI_STOP : T48_UI_PLAIN);
    } else {
        const char *hint = t48_has_touch() ? "Tap a receiver. X closes." : "Arrows choose. OK opens. X closes.";
        t48_text_centre(s, s->w / 2, s->h - BAR - (SMALL ? 16 : 22), &t48_font_small, TH->dim, hint);
    }
    draw_softkeys(s, (const char *const[]){"Refresh", "My rx", "Open", "Close"},
                  (const int[]){T48_UI_PLAIN, T48_UI_PLAIN, T48_UI_FIRST, T48_UI_PLAIN});
}

/* ---------- drawing the receiver ---------- */

typedef struct rx_layout {
    int x, w;
    int status_y, status_h;
    int scale_y, scale_h;
    int wf_y, wf_h;
    int band_y, band_h;
    int ctrl_y, ctrl_h;
    int footer_y, footer_h;
} rx_layout;

static rx_layout rx_place(t48_surface *s)
{
    rx_layout l;
    int bar = BAR;
    l.status_h = SMALL ? 30 : 54;
    l.scale_h = SMALL ? 14 : 18;
    l.band_h = SMALL ? 0 : 36;
    l.ctrl_h = SMALL ? 0 : 44;
    l.footer_h = 22;
    l.x = SMALL ? 8 : 16;
    l.w = s->w - 2 * l.x;
    l.status_y = HEAD;
    l.scale_y = l.status_y + l.status_h;
    l.wf_y = l.scale_y + l.scale_h;
    l.wf_h = s->h - bar - l.footer_h - l.band_h - l.ctrl_h - l.wf_y - (SMALL ? 12 : 14);
    if (l.wf_h < 40) l.wf_h = 40;
    l.band_y = l.wf_y + l.wf_h + 4;
    l.ctrl_y = l.band_y + l.band_h + 4;
    l.footer_y = s->h - bar - l.footer_h;
    return l;
}

static void draw_smeter(uber_ui *u, t48_surface *s, int x, int y, int w, int h)
{
    int open, muted, volume, have;
    float p, n;
    audio_now(u, &open, &muted, &volume, &have, &p, &n);
    (void)volume;
    t48_fill(s, x, y, w, h, TH->line);
    if (have && open) {
        int snr = (int)(p - n);
        if (snr < 0) snr = 0;
        if (snr > 40) snr = 40;
        t48_fill(s, x, y, w * snr / 40, h, snr > 10 ? TH->good : TH->bad);
    } else if (!open) {
        t48_fill(s, x, y, w / 8, h, TH->faint);
    }
}

static void draw_scale(t48_surface *s, const rx_layout *l, long long center, long long span, long long tuned)
{
    long long low = center - span / 2, high = center + span / 2;
    long long step = nice_step(span, l->w);
    char b[24];

    t48_fill(s, l->x, l->scale_y, l->w, l->scale_h, TH->bg);
    for (long long f = (low / step) * step; f <= high; f += step) {
        int x = l->x + (int)((double)(f - low) * l->w / (double)span);
        if (x < l->x || x > l->x + l->w - 1) continue;
        t48_fill(s, x, l->scale_y + l->scale_h - 6, 1, 6, TH->line);
        fmt_mhz(b, sizeof b, f);
        if (x + 26 < l->x + l->w)
            t48_text(s, x + 2, l->scale_y, &t48_font_tiny, TH->faint, b);
    }
    (void)tuned;
}

static void wf_row(uber_ui *u, int row, const uint8_t *rp, int bins, int w)
{
    uint32_t *dst = u->wf_px[row];
    int base = row_base(rp, bins);

    for (int xx = 0; xx < w; xx++) {
        int b = bin_map[xx], d;
        if (b < 0 || b >= bins) { dst[xx] = 0; continue; }
        d = rp[b] - base;
        if (d < 0) d = 0;
        else if (d > 60) d = 60;
        dst[xx] = db_pal[d];
    }
}

/* A row from an older view, rescaled into the current one. The old rows keep
 * their own centre and span, so a zoom can show the history at the new scale
 * until fresh rows arrive. */
static void wf_row_map(uber_ui *u, int row, const uint8_t *rp,
                       int rb, long long rc, long long rs,
                       long long sc, long long ss,
                       long long vc, long long vs, int bins, int w)
{
    uint32_t *dst = u->wf_px[row];
    int base;

    if (rb == bins && rc == sc && rs == ss) {
        wf_row(u, row, rp, bins, w);
        return;
    }
    if (rb <= 0 || rs <= 0) {
        for (int xx = 0; xx < w; xx++) dst[xx] = 0;
        return;
    }
    base = row_base(rp, rb);
    {
        double old_low = (double)rc - (double)rs / 2.0;
        double new_low = (double)vc - (double)vs / 2.0;
        double step = (double)rb * (double)vs / ((double)rs * w);
        double off = (new_low - old_low) * (double)rb / (double)rs;
        for (int xx = 0; xx < w; xx++) {
            int b = (int)(off + xx * step);
            if (b < 0 || b >= rb) {
                dst[xx] = 0;
            } else {
                int d = rp[b] - base;
                if (d < 0) d = 0;
                else if (d > 60) d = 60;
                dst[xx] = db_pal[d];
            }
        }
    }
}

/* The passband we are listening to, a little opaque, then the marker. */
static void wf_overlay(uber_ui *u, t48_surface *s, const rx_layout *l,
                       long long center, long long span)
{
    long long low = center - span / 2, high = center + span / 2;
    int x0 = l->x, y0 = l->wf_y, w = l->w, h = l->wf_h;

    {
        long long p1 = u->freq + u->bwlow, p2 = u->freq + u->bwhigh;
        if (p1 > p2) { long long t = p1; p1 = p2; p2 = t; }
        if (p1 < low) p1 = low;
        if (p2 > high) p2 = high;
        if (p2 > p1) {
            int x1 = x0 + (int)((double)(p1 - low) * w / (double)span);
            int x2 = x0 + (int)((double)(p2 - low) * w / (double)span);
            if (x1 < x0) x1 = x0;
            if (x2 > x0 + w) x2 = x0 + w;
            if (x2 <= x1) x2 = x1 + 1;
            t48_fill_alpha(s, x1, y0, x2 - x1, h, T48_RGB(255, 210, 120), 64);
            t48_fill_alpha(s, x1, y0, 1, h, T48_RGB(255, 210, 120), 110);
            if (x2 - 1 > x1)
                t48_fill_alpha(s, x2 - 1, y0, 1, h, T48_RGB(255, 210, 120), 110);
        }
    }
    if (u->freq >= low && u->freq <= high) {
        int mx = x0 + (int)((double)(u->freq - low) * w / (double)span);
        for (int yy = 0; yy < h; yy++)
            s->px[(size_t)(y0 + yy) * s->stride + mx] = T48_RGB(255, 80, 50);
        t48_fill(s, mx - 3, y0, 7, 4, T48_RGB(255, 80, 50));
    }
}

/* Renders whatever rows are new, then copies the visible picture to the
 * screen. The rows are kept rendered, so a new frame costs one row of work
 * and a copy, not the whole waterfall. */
static int wf_pixels(uber_ui *u, t48_surface *s, const rx_layout *l)
{
    long long sc, ss, vc, vs;
    int bins, ok, x0 = l->x, y0 = l->wf_y, w = l->w, h = l->wf_h;
    int have = 0, head = 0, serial = 0;
    uint8_t *rows = NULL;

    pthread_mutex_lock(&u->sp.lock);
    sc = u->sp.center_hz;
    ss = u->sp.span_hz;
    have = u->sp.have;
    head = u->sp.head;
    bins = u->sp.bins;
    serial = u->sp.serial;
    rows = &u->sp.rows[0][0];
    ok = u->sp.config_ok;
    vc = u->center;
    vs = u->span;

    if (vs <= 0) vs = 30000000;
    if (w != u->wf_w || bins != u->wf_bins ||
        vc != u->wf_center || vs != u->wf_span) {
        u->wf_w = w;
        u->wf_bins = bins;
        u->wf_center = vc;
        u->wf_span = vs;
        u->wf_serial = -1;
    }
    if (bins > 0 && ss > 0 && (bins != bin_map_bins || w != bin_map_w ||
        vc != bin_map_vc || vs != bin_map_vs ||
        sc != bin_map_sc || ss != bin_map_ss)) {
        double low = (double)vc - (double)vs / 2.0;
        double src_low = (double)sc - (double)ss / 2.0;
        double step = (double)bins * (double)vs / ((double)ss * w);
        double off = (low - src_low) * (double)bins / (double)ss;
        for (int xx = 0; xx < w && xx < (int)(sizeof bin_map / sizeof *bin_map); xx++) {
            int b = (int)(off + xx * step);
            bin_map[xx] = (b < 0 || b >= bins) ? -1 : b;
        }
        bin_map_bins = bins;
        bin_map_w = w;
        bin_map_vc = vc;
        bin_map_vs = vs;
        bin_map_sc = sc;
        bin_map_ss = ss;
    }
    if (!ok || !have || bins <= 0 || ss <= 0) {
        pthread_mutex_unlock(&u->sp.lock);
        t48_fill(s, x0, y0, w, h, TH->bg);
        t48_text_centre(s, x0 + w / 2, y0 + h / 2 - 8, &t48_font_normal, TH->dim, ok ? "Waiting for spectrum" : "Connecting...");
        return 0;
    }

    if (u->wf_serial < 0 || serial < u->wf_serial || serial - u->wf_serial > h) {
        int nr = have < h ? have : h;
        for (int k = 0; k < nr; k++) {
            int row = head - 1 - k;
            if (row < 0) row += SPEC_ROWS;
            wf_row_map(u, row, rows + (size_t)row * SPEC_MAX_BINS,
                       u->sp.row_bins[row], u->sp.row_center[row],
                       u->sp.row_span[row], sc, ss, vc, vs, bins, w);
        }
        u->wf_serial = serial;
    } else if (serial > u->wf_serial) {
        int nnew = serial - u->wf_serial;
        for (int k = 0; k < nnew; k++) {
            int row = head - 1 - k;
            if (row < 0) row += SPEC_ROWS;
            wf_row(u, row, rows + (size_t)row * SPEC_MAX_BINS, bins, w);
        }
        u->wf_serial = serial;
    }
    pthread_mutex_unlock(&u->sp.lock);

    for (int yy = 0; yy < h; yy++) {
        int row = head - 1 - yy;
        if (row < 0) row += SPEC_ROWS;
        if (yy >= have) {
            row = head - have;             /* the first row, until the ring fills */
            if (row < 0) row += SPEC_ROWS;
        }
        memcpy(s->px + (size_t)(y0 + yy) * s->stride + x0, u->wf_px[row],
               (size_t)w * sizeof(uint32_t));
    }
    wf_overlay(u, s, l, vc, vs);
    return 1;
}

static int band_count(void) { return uber_band_count; }

static void draw_bands(uber_ui *u, t48_surface *s, const rx_layout *l)
{
    int n = band_count();
    int bw = l->w / n, gap = 3;
    if (!l->band_h) return;
    for (int i = 0; i < n; i++) {
        int x = l->x + i * bw;
        int w = bw - gap;
        if (i == n - 1) w = l->x + l->w - x;
        t48_ui_btn(s, x, l->band_y, w, l->band_h, uber_bands[i].name,
                   i == u->band ? T48_UI_FIRST : T48_UI_PLAIN);
    }
}

/* the T48 control row */
enum {
    A_MODE0 = 0,
    A_BW = 8,
    A_STEP,
    A_ZOOMIN,
    A_ZOOMOUT,
    A_MUTE,
    A_VOLDOWN,
    A_VOLUP,
};

typedef struct ctl_rect { int act, x, y, w, h; } ctl_rect;

static int ctl_rects(uber_ui *u, t48_surface *s, const rx_layout *l, ctl_rect *r)
{
    int n = 0, x = l->x;
    char label[32];
    int bw = 64, gap = 4;
    if (!l->ctrl_h) return 0;
    for (int i = 0; i < NMODES; i++) {
        r[n].act = A_MODE0 + i; r[n].x = x; r[n].y = l->ctrl_y; r[n].w = bw; r[n].h = l->ctrl_h; n++;
        x += bw + gap;
    }
    fmt_width(label, sizeof label, u->bwhigh - u->bwlow);
    r[n].act = A_BW; r[n].x = x; r[n].y = l->ctrl_y; r[n].w = 84; r[n].h = l->ctrl_h; n++; x += 84 + gap;
    r[n].act = A_STEP; r[n].x = x; r[n].y = l->ctrl_y; r[n].w = 86; r[n].h = l->ctrl_h; n++; x += 86 + gap;
    r[n].act = A_ZOOMOUT; r[n].x = x; r[n].y = l->ctrl_y; r[n].w = 40; r[n].h = l->ctrl_h; n++; x += 40 + gap;
    r[n].act = A_ZOOMIN; r[n].x = x; r[n].y = l->ctrl_y; r[n].w = 40; r[n].h = l->ctrl_h; n++; x += 40 + gap;
    r[n].act = A_MUTE; r[n].x = x; r[n].y = l->ctrl_y; r[n].w = 68; r[n].h = l->ctrl_h; n++; x += 68 + gap;
    r[n].act = A_VOLDOWN; r[n].x = x; r[n].y = l->ctrl_y; r[n].w = 42; r[n].h = l->ctrl_h; n++; x += 42 + gap;
    r[n].act = A_VOLUP; r[n].x = x; r[n].y = l->ctrl_y; r[n].w = 42; r[n].h = l->ctrl_h; n++;
    (void)s; (void)label;
    return n;
}

static void draw_controls(uber_ui *u, t48_surface *s, const rx_layout *l)
{
    ctl_rect r[16];
    int n = ctl_rects(u, s, l, r);
    char label[32];
    int mi = mode_index(u->mode);

    for (int i = 0; i < n; i++) {
        int role = T48_UI_PLAIN;
        switch (r[i].act) {
        case A_MODE0: case A_MODE0 + 1: case A_MODE0 + 2: case A_MODE0 + 3: case A_MODE0 + 4:
            if (r[i].act - A_MODE0 == mi) role = T48_UI_FIRST;
            t48_ui_btn(s, r[i].x, r[i].y, r[i].w, r[i].h, modes[r[i].act - A_MODE0].label, role);
            break;
        case A_BW: {
            char w[16];
            fmt_width(w, sizeof w, u->bwhigh - u->bwlow);
            snprintf(label, sizeof label, "BW %s", w);
            t48_ui_btn(s, r[i].x, r[i].y, r[i].w, r[i].h, label, T48_UI_PLAIN);
            break;
        }
        case A_STEP:
            snprintf(label, sizeof label, "Step %s", STEP_LABEL);
            t48_ui_btn(s, r[i].x, r[i].y, r[i].w, r[i].h, label, T48_UI_PLAIN);
            break;
        case A_ZOOMOUT: t48_ui_btn(s, r[i].x, r[i].y, r[i].w, r[i].h, "-", T48_UI_PLAIN); break;
        case A_ZOOMIN: t48_ui_btn(s, r[i].x, r[i].y, r[i].w, r[i].h, "+", T48_UI_PLAIN); break;
        case A_MUTE:
            t48_ui_btn(s, r[i].x, r[i].y, r[i].w, r[i].h, u->muted ? "Muted" : "Mute", u->muted ? T48_UI_STOP : T48_UI_PLAIN);
            break;
        case A_VOLDOWN: t48_ui_btn(s, r[i].x, r[i].y, r[i].w, r[i].h, "Vol-", T48_UI_PLAIN); break;
        case A_VOLUP: t48_ui_btn(s, r[i].x, r[i].y, r[i].w, r[i].h, "Vol+", T48_UI_PLAIN); break;
        }
    }
}

/* The receiver's own name, not the antenna it happens to use. */
static const char *rx_name(const uber_ui *u)
{
    if (u->current.callsign[0]) return u->current.callsign;
    if (u->current.name[0]) return u->current.name;
    return "UberSDR";
}

static void draw_rx(uber_ui *u, t48_surface *s)
{
    rx_layout l = rx_place(s);
    char f[40], bw[16], line[160];
    int mi = mode_index(u->mode);
    int connected = 0, connecting = 0, refused = 0;
    char status[192], err[128];
    long long center, span;
    double bin_hz;
    int bins, ok;

    net_now(u, &connected, &connecting, &refused, status, sizeof status, err, sizeof err);
    (void)refused;
    sp_geometry(u, &center, &span, &bin_hz, &bins, &ok);
    (void)center; (void)span; (void)bin_hz; (void)bins; (void)ok;

    char title[32];
    snprintf(title, sizeof title, "%.28s", rx_name(u));
    t48_ui_clear(s, TH->bg);
    t48_ui_header(s, title, t48_has_touch(), connected ? T48_UI_GO : T48_UI_STOP);

    fmt_freq(f, sizeof f, u->freq);
    fmt_width(bw, sizeof bw, u->bwhigh - u->bwlow);
    {
        int fw = t48_text(s, l.x, l.status_y + (SMALL ? 0 : 2), SMALL ? &t48_font_head : &t48_font_big, TH->text, f);
        t48_text(s, l.x + fw + 6, l.status_y + (SMALL ? 12 : 22), &t48_font_small, TH->faint, "MHz");
    }
    if (!SMALL) {
        t48_text_right(s, l.x + l.w, l.status_y + 2, &t48_font_bold, TH->dim, modes[mi].label);
        t48_text_right(s, l.x + l.w, l.status_y + 24, &t48_font_small, TH->faint, bw);
        draw_smeter(u, s, l.x + l.w - 130, l.status_y + 42, 118, 8);
    } else {
        draw_smeter(u, s, l.x + l.w - 70, l.status_y + 24, 66, 5);
    }
    (void)line; (void)status;

    if (u->notice[0]) {
        t48_ui_notice(s, l.x, l.status_y + l.status_h - (SMALL ? 2 : 4), u->notice, u->notice_bad ? T48_UI_STOP : T48_UI_PLAIN);
    }

    draw_scale(s, &l, u->center, u->span > 0 ? u->span : 30000000, u->freq);
    wf_pixels(u, s, &l);
    draw_bands(u, s, &l);
    draw_controls(u, s, &l);

    if (!SMALL) {
        const char *hint = t48_has_touch() ? "Tap to tune, drag to pan, tap the frequency for kHz. Arrows tune; hold to scroll."
                                           : "Arrows tune, hold to scroll. Up/Down zoom. OK: kHz. X: back.";
        t48_text_centre(s, s->w / 2, l.footer_y + 4, &t48_font_small, TH->dim, hint);
    } else {
        int bi = u->band;
        snprintf(line, sizeof line, "%s  %s  %s  Step %s  Vol %d%s",
                 bi >= 0 ? uber_bands[bi].name : "Free", modes[mi].label, bw,
                 STEP_LABEL, u->volume, u->muted ? "  Muted" : "");
        t48_text_centre(s, s->w / 2, l.footer_y + 3, &t48_font_small, TH->dim, line);
        if (u->soft_page == 0) {
            draw_softkeys(s, (const char *const[]){"Mode", "Filter", "Band", "More"},
                          (const int[]){T48_UI_PLAIN, T48_UI_PLAIN, T48_UI_PLAIN, T48_UI_PLAIN});
        } else {
            char st[16];
            snprintf(st, sizeof st, "Step %s", STEP_LABEL);
            draw_softkeys(s, (const char *const[]){st, u->muted ? "Muted" : "Mute", "Zoom", "Back"},
                          (const int[]){T48_UI_PLAIN, u->muted ? T48_UI_STOP : T48_UI_PLAIN,
                                        T48_UI_PLAIN, T48_UI_PLAIN});
        }
    }
    t48_damage_all();
}

/* A new spectrum row: only the waterfall and the S-meter move, so only they
 * are drawn and damaged. A change of view needs the whole screen again. */
static void draw_rx_stream(uber_ui *u, t48_surface *s)
{
    rx_layout l = rx_place(s);
    long long center, span;
    double bin_hz;
    int bins, ok;

    sp_geometry(u, &center, &span, &bin_hz, &bins, &ok);
    (void)center; (void)span; (void)bin_hz; (void)ok;
    if (l.w != u->wf_w || bins != u->wf_bins ||
        u->center != u->wf_center || u->span != u->wf_span || u->wf_serial < 0) {
        draw_rx(u, s);
        return;
    }
    if (!wf_pixels(u, s, &l)) {
        t48_damage(l.x, l.wf_y, l.w, l.wf_h);
        return;
    }
    if (!SMALL) {
        draw_smeter(u, s, l.x + l.w - 130, l.status_y + 42, 118, 8);
        t48_damage(l.x + l.w - 130, l.status_y + 42, 118, 8);
    } else {
        draw_smeter(u, s, l.x + l.w - 70, l.status_y + 24, 66, 5);
        t48_damage(l.x + l.w - 70, l.status_y + 24, 66, 5);
    }
    t48_damage(l.x, l.wf_y, l.w, l.wf_h);
}

static void draw_connecting(uber_ui *u, t48_surface *s)
{
    char status[192], err[128];
    int connected, connecting, refused;
    int pw = SMALL ? 300 : 480, ph = SMALL ? 110 : 150;
    int x = (s->w - pw) / 2, y = (s->h - ph) / 2;
    (void)connected; (void)connecting;

    net_now(u, &connected, &connecting, &refused, status, sizeof status, err, sizeof err);
    t48_ui_clear(s, TH->bg);
    t48_ui_header(s, "UberSDR", t48_has_touch(), 0);
    t48_ui_panel(s, x, y, pw, ph);
    {
        char name[32];
        snprintf(name, sizeof name, "%.28s", rx_name(u));
        t48_text_centre(s, s->w / 2, y + 14, SMALL ? &t48_font_bold : &t48_font_head, TH->text, name);
    }
    t48_text_centre(s, s->w / 2, y + (SMALL ? 50 : 66), &t48_font_normal, TH->dim,
                    refused || err[0] ? (err[0] ? err : status) : "Connecting...");
    if (!refused && !err[0])
        t48_text_centre(s, s->w / 2, y + (SMALL ? 76 : 100), &t48_font_small, TH->faint, status);
    t48_text_centre(s, s->w / 2, y + ph - 24, &t48_font_small, TH->dim, t48_has_touch() ? "Tap the header to go back" : "X: back");
    if (t48_has_softkeys())
        draw_softkeys(s, (const char *const[]){NULL, NULL, NULL, "Back"},
                      (const int[]){0, 0, 0, T48_UI_PLAIN});
}

/* ---------- drawing the frequency keyboard ---------- */

static void draw_freq(uber_ui *u, t48_surface *s)
{
    t48_kbd_draw(&u->kbd, s);
}

/* ---------- input ---------- */

static void list_fetch(uber_ui *u);

static void open_kbd(uber_ui *u)
{
    char text[16];
    snprintf(text, sizeof text, "%lld", u->freq / 1000);
    t48_kbd_open(&u->kbd, "Frequency, kHz", text, 5, T48_KBD_DIGITS);
    u->kbd_on = 1;
    u->screen = SC_FREQ;
    u->dirty = 1;
}

static void kbd_result(uber_ui *u, int r)
{
    if (r == T48_KBD_REDRAW) { u->dirty = 1; return; }
    if (r == T48_KBD_DONE) {
        long long khz = strtoll(t48_kbd_text(&u->kbd), NULL, 10);
        if (khz < 0) khz = 0;
        if (khz > 30000) khz = 30000;
        u->kbd_on = 0;
        u->screen = SC_RX;
        u->dirty = 1;
        tune_to(u, khz * 1000);
        /* a typed frequency is a "go to": put it in the middle of the view,
         * and give a 30 MHz overview a span that can resolve a signal */
        zoom_set(u, u->span > 1000000 || u->span <= 0 ? 200000 : u->span);
        return;
    }
    if (r == T48_KBD_CANCEL) {
        u->kbd_on = 0;
        u->screen = SC_RX;
        u->dirty = 1;
    }
}

static void tune_to(uber_ui *u, long long f)
{
    f = clamp_hz(f);
    u->freq = f;
    u->band = -1;
    if (u->net) net_tune(u->net, u->freq, u->mode, u->bwlow, u->bwhigh);
    if (u->span <= 0) u->span = 200000;
    if (f < u->center - u->span / 2 || f > u->center + u->span / 2) {
        u->center = f;
        u->bin_hz = (double)source_span(u->span) / 1024.0;
        if (u->net) net_zoom(u->net, f, u->bin_hz);
    }
    u->dirty = 1;
}

static void tune_by(uber_ui *u, long long d)
{
    tune_to(u, u->freq + d);
}

static void set_mode(uber_ui *u, int mi)
{
    if (mi < 0 || mi >= NMODES) return;
    snprintf(u->mode, sizeof u->mode, "%s", modes[mi].key);
    u->filter = modes[mi].def;
    mode_edges(mi, u->filter, &u->bwlow, &u->bwhigh);
    if (u->net) net_tune(u->net, u->freq, u->mode, u->bwlow, u->bwhigh);
    u->dirty = 1;
}

static void cycle_mode(uber_ui *u)
{
    set_mode(u, (mode_index(u->mode) + 1) % NMODES);
}

static void cycle_filter(uber_ui *u)
{
    int mi = mode_index(u->mode);
    u->filter = (u->filter + 1) % modes[mi].n;
    mode_edges(mi, u->filter, &u->bwlow, &u->bwhigh);
    if (u->net) net_tune(u->net, u->freq, u->mode, u->bwlow, u->bwhigh);
    u->dirty = 1;
}

static void set_band(uber_ui *u, int i)
{
    const uber_band *b;
    int mi;
    if (i < 0 || i >= band_count()) return;
    b = &uber_bands[i];
    mi = mode_index(b->mode);
    snprintf(u->mode, sizeof u->mode, "%s", b->mode);
    u->bwlow = b->bw_low;
    u->bwhigh = b->bw_high;
    u->filter = filter_for_width(mi, b->bw_high - b->bw_low);
    u->freq = b->frequency;
    u->center = (b->low + b->high) / 2;
    u->span = b->span;
    u->bin_hz = (double)source_span(b->span) / 1024.0;
    u->band = i;
    /* broadcast channels are spaced 9 kHz in MW and 5 kHz in SW */
    if (!strcmp(b->name, "MW")) u->step = STEP_MW;
    else if (!strcmp(b->name, "SW")) u->step = STEP_SW;
    else u->step = STEP_DEFAULT;
    if (u->net) {
        net_tune(u->net, u->freq, u->mode, u->bwlow, u->bwhigh);
        net_zoom(u->net, u->center, u->bin_hz);
    }
    u->dirty = 1;
}

static void cycle_band(uber_ui *u)
{
    set_band(u, u->band < 0 ? 0 : (u->band + 1) % band_count());
}

static void zoom_set(uber_ui *u, long long span)
{
    if (span < 5000) span = 5000;
    if (span > 30000000) span = 30000000;
    u->center = u->freq;
    u->span = span;
    u->bin_hz = (double)source_span(span) / 1024.0;
    if (u->net) net_zoom(u->net, u->center, u->bin_hz);
    u->dirty = 1;
}

static void zoom_by(uber_ui *u, double factor)
{
    long long span = u->span;
    if (span <= 0) span = 200000;
    zoom_set(u, (long long)(span * factor));
}

static void zoom_cycle(uber_ui *u)
{
    long long span = u->span;
    if (span <= 0) span = 200000;
    zoom_set(u, span <= 5000 ? 30000000 : span / 2);
}

static void mute_toggle(uber_ui *u)
{
    u->muted = !u->muted;
    audio_set_mute(&u->au, u->muted);
    if (u->net) net_mute(u->net, u->muted);
    u->dirty = 1;
}

static void volume_step(uber_ui *u, int d)
{
    int v = u->volume + d;
    if (v < 0) v = 0;
    if (v > 16) v = 16;
    u->volume = v;
    audio_set_volume(&u->au, v);
    u->dirty = 1;
}

static void pan_by_pixels(uber_ui *u, int dx, int width, long long start_center)
{
    long long span = u->span, newc;
    if (span <= 0 || width <= 0) return;
    newc = start_center - (long long)dx * span / width;
    if (newc < span / 2) newc = span / 2;
    if (newc > 30000000 - span / 2) newc = 30000000 - span / 2;
    if (newc < 0) newc = 0;
    u->center = newc;
    if (u->net) net_pan(u->net, newc);
    u->dirty = 1;
}

static void connect_current(uber_ui *u)
{
    net_params p;

    if (u->net) { net_stop(u->net); u->net = NULL; }
    pthread_mutex_lock(&u->ns.lock);
    u->ns.connecting = 1; u->ns.connected = 0; u->ns.refused = 0;
    u->ns.audio_ok = u->ns.spec_ok = 0;
    snprintf(u->ns.status, sizeof u->ns.status, "Connecting");
    u->ns.error[0] = 0;
    pthread_mutex_unlock(&u->ns.lock);
    pthread_mutex_lock(&u->sp.lock);
    u->sp.config_ok = 0; u->sp.have = 0; u->sp.head = 0; u->sp.bins = 0;
    u->sp.center_hz = 0; u->sp.span_hz = 0; u->sp.bin_hz = 0;
    pthread_mutex_unlock(&u->sp.lock);

    p.frequency = u->freq;
    snprintf(p.mode, sizeof p.mode, "%s", u->mode);
    p.bw_low = u->bwlow;
    p.bw_high = u->bwhigh;
    u->soft_page = 0;
    p.center = u->center;
    p.bin_hz = (double)source_span(u->span) / 1024.0;
    u->net = net_start(&u->current, u->password, &p, &u->sp, &u->au, &u->ns);
    u->net_wanted = 1;
    u->screen = SC_CONNECTING;
    u->notice[0] = 0;
    u->dirty = 1;
    if (!u->net) {
        snprintf(u->notice, sizeof u->notice, "Cannot start the connection");
        u->notice_bad = 1;
    }
}

static void start_receiver(uber_ui *u)
{
    uber_instance inst;
    int ok = 0;

    pthread_mutex_lock(&u->list.lock);
    if (u->sel >= 0 && u->sel < u->list.n) {
        inst = u->list.items[u->sel];
        ok = inst.url[0] != 0;
    }
    pthread_mutex_unlock(&u->list.lock);
    if (!ok) return;
    u->current = inst;
    connect_current(u);
}

static void leave_receiver(uber_ui *u)
{
    if (u->net) { net_stop(u->net); u->net = NULL; }
    u->net_wanted = 0;
    u->screen = SC_LIST;
    u->notice[0] = 0;
    u->dirty = 1;
}

/* ---------- the list fetch ---------- */

static void *fetch_work(void *arg)
{
    uber_ui *u = arg;
    instances_fetch(u->directory, u->cache, &u->list);
    instances_mine(&u->list, u->my_receiver);
    u->fetching = 0;
    u->dirty = 1;
    return NULL;
}

static void list_fetch(uber_ui *u)
{
    if (u->fetching) return;
    u->fetching = 1;
    u->fetch_seen = 0;
    if (pthread_create(&u->fetch_thread, NULL, fetch_work, u) != 0) {
        u->fetching = 0;
        pthread_mutex_lock(&u->list.lock);
        u->list.loading = 0;
        u->list.done = 1;
        snprintf(u->list.error, sizeof u->list.error, "Cannot start the receiver list");
        pthread_mutex_unlock(&u->list.lock);
    }
    u->dirty = 1;
}

/* ---------- the list rows and the touch ---------- */

static int list_row_at(t48_surface *s, int y)
{
    int top = list_top_y(), rh = list_row_h();
    if (y < top || y >= list_bottom_y(s)) return -1;
    return (y - top) / rh;
}

static void list_touch(uber_ui *u, t48_surface *s, int state, int x, int y)
{
    (void)x;
    if (state == T48_TOUCH_DOWN) {
        int r = list_row_at(s, y);
        int n;
        pthread_mutex_lock(&u->list.lock);
        n = u->list.n;
        pthread_mutex_unlock(&u->list.lock);
        if (r >= 0 && u->top + r < n) {
            u->sel = u->top + r;
            u->drag_start_y = y;
            u->drag_top = u->top;
            u->drag_moved = 0;
            u->dragging = 2;
            u->dirty = 1;
        }
    } else if (state == T48_TOUCH_MOVE && u->dragging == 2) {
        int dy = y - u->drag_start_y;
        if (dy > 6 || dy < -6) u->drag_moved = 1;
        u->top = u->drag_top - dy / list_row_h();
        if (u->top < 0) u->top = 0;
        u->dirty = 1;
    } else if (state == T48_TOUCH_UP && u->dragging == 2) {
        u->dragging = 0;
        if (!u->drag_moved) start_receiver(u);
    }
}

/* ---------- the receiver touch ---------- */

static void rx_touch(uber_ui *u, t48_surface *s, int state, int x, int y)
{
    rx_layout l = rx_place(s);
    int n, mi = mode_index(u->mode);
    (void)mi;

    if (state == T48_TOUCH_DOWN) {
        if (y < HEAD) {
            if (x < 130 && t48_has_touch()) leave_receiver(u);
            return;
        }
        if (y >= l.status_y && y < l.status_y + l.status_h) {
            open_kbd(u);
            return;
        }
        if (y >= l.wf_y && y < l.wf_y + l.wf_h) {
            u->dragging = 1;
            u->drag_x = x;
            u->drag_moved = 0;
            u->drag_center = u->center;
            return;
        }
        if (l.band_h && y >= l.band_y && y < l.band_y + l.band_h) {
            int bw = l.w / band_count();
            int i = (x - l.x) / bw;
            if (i >= 0 && i < band_count()) set_band(u, i);
            return;
        }
        if (l.ctrl_h && y >= l.ctrl_y && y < l.ctrl_y + l.ctrl_h) {
            ctl_rect r[16];
            int nr = ctl_rects(u, s, &l, r);
            for (int i = 0; i < nr; i++) {
                if (x >= r[i].x && x < r[i].x + r[i].w) {
                    if (r[i].act >= A_MODE0 && r[i].act < A_MODE0 + NMODES) set_mode(u, r[i].act - A_MODE0);
                    else if (r[i].act == A_BW) cycle_filter(u);
                    else if (r[i].act == A_STEP) { u->step = (u->step + 1) % NSTEPS; u->dirty = 1; }
                    else if (r[i].act == A_ZOOMIN) zoom_by(u, 0.5);
                    else if (r[i].act == A_ZOOMOUT) zoom_by(u, 2.0);
                    else if (r[i].act == A_MUTE) mute_toggle(u);
                    else if (r[i].act == A_VOLDOWN) volume_step(u, -1);
                    else if (r[i].act == A_VOLUP) volume_step(u, 1);
                    return;
                }
            }
            return;
        }
    } else if (state == T48_TOUCH_MOVE && u->dragging == 1) {
        if (x > u->drag_x + 8 || x < u->drag_x - 8) u->drag_moved = 1;
    } else if (state == T48_TOUCH_UP && u->dragging == 1) {
        int dx = x - u->drag_x;
        u->dragging = 0;
        if (u->drag_moved) {
            pan_by_pixels(u, dx, l.w, u->drag_center);
        } else {
            long long span = u->span > 0 ? u->span : 200000;
            long long low = u->center - span / 2;
            long long f = low + (long long)(x - l.x) * span / l.w;
            tune_to(u, f);
        }
        (void)n;
    }
}

/* ---------- keys ---------- */

static void list_key(uber_ui *u, int key)
{
    int n;
    pthread_mutex_lock(&u->list.lock);
    n = u->list.n;
    pthread_mutex_unlock(&u->list.lock);
    switch (key) {
    case T48_KEY_UP:
        if (n) { u->sel = (u->sel + n - 1) % n; u->dirty = 1; }
        break;
    case T48_KEY_DOWN:
        if (n) { u->sel = (u->sel + 1) % n; u->dirty = 1; }
        break;
    case T48_KEY_OK:
        if (n) start_receiver(u);
        break;
    case T48_KEY_BACK:
        exit(0);
    }
}

#define HOLD_DELAY_MS 400
#define HOLD_MIN_MS 100

/* A held left or right key repeats, slowly at first and then faster; the
 * distance per repeat grows with it, so a long hold crosses a band. */
static void hold_tick(uber_ui *u)
{
    long long now, step;
    int n, dir, iv;

    if (!u->hold_key) return;
    if (u->screen != SC_RX) { u->hold_key = 0; return; }
    now = t48_now_ms();
    if (now < u->hold_next) return;
    n = u->hold_n++;
    dir = u->hold_key == T48_KEY_LEFT ? -1 : 1;
    step = STEP;
    if (n >= 12) step *= 4;
    else if (n >= 6) step *= 2;
    tune_by(u, dir * step);
    iv = 160 - n * 8;
    if (iv < HOLD_MIN_MS) iv = HOLD_MIN_MS;
    u->hold_next = now + iv;
}

static void rx_key(uber_ui *u, int key, int down)
{
    switch (key) {
    case T48_KEY_LEFT:
    case T48_KEY_RIGHT:
        if (down) {
            tune_by(u, key == T48_KEY_LEFT ? -STEP : STEP);
            u->hold_key = key;
            u->hold_next = t48_now_ms() + HOLD_DELAY_MS;
            u->hold_n = 0;
        } else if (u->hold_key == key) {
            u->hold_key = 0;
        }
        break;
    case T48_KEY_UP:
        if (down) zoom_by(u, 0.5);
        break;
    case T48_KEY_DOWN:
        if (down) zoom_by(u, 2.0);
        break;
    case T48_KEY_OK: if (down) open_kbd(u); break;
    case T48_KEY_STAR: if (down) mute_toggle(u); break;
    case T48_KEY_HASH: if (down) { u->step = (u->step + 1) % NSTEPS; u->dirty = 1; } break;
    case T48_KEY_BACK: if (down) leave_receiver(u); break;
    default: if (down) u->hold_key = 0; break;
    }
}

static void soft_key(uber_ui *u, int key)
{
    int idx = key - T48_KEY_SOFT1;
    if (u->kbd_on) return;
    if (u->screen == SC_LIST) {
        if (idx == 0) list_fetch(u);
        else if (idx == 1) {
            pthread_mutex_lock(&u->list.lock);
            for (int i = 0; i < u->list.n; i++) if (u->list.items[i].mine) { u->sel = i; break; }
            pthread_mutex_unlock(&u->list.lock);
            u->dirty = 1;
        } else if (idx == 2) start_receiver(u);
        else exit(0);
    } else if (u->screen == SC_CONNECTING) {
        if (idx == 3) leave_receiver(u);
    } else if (u->screen == SC_RX) {
        if (u->soft_page == 0) {
            if (idx == 0) cycle_mode(u);
            else if (idx == 1) cycle_filter(u);
            else if (idx == 2) cycle_band(u);
            else u->soft_page = 1;
        } else {
            if (idx == 0) { u->step = (u->step + 1) % NSTEPS; u->dirty = 1; }
            else if (idx == 1) mute_toggle(u);
            else if (idx == 2) zoom_cycle(u);
            else u->soft_page = 0;
        }
        u->dirty = 1;
    }
}

static void on_key(uber_ui *u, int key, int down)
{
    if (u->kbd_on) {
        kbd_result(u, t48_kbd_key(&u->kbd, key, down));
        return;
    }
    if (key >= T48_KEY_SOFT1 && key <= T48_KEY_SOFT4) {
        if (down) soft_key(u, key);
        return;
    }
    if (u->screen == SC_RX) {
        rx_key(u, key, down);
        return;
    }
    if (!down) return;
    switch (u->screen) {
    case SC_LIST: list_key(u, key); break;
    case SC_CONNECTING:
        if (key == T48_KEY_BACK) leave_receiver(u);
        break;
    }
}

/* ---------- the main loop hooks ---------- */

static void tick(uber_ui *u)
{
    hold_tick(u);
    if (u->kbd_on) {
        int r = t48_kbd_tick(&u->kbd);
        if (r == T48_KBD_REDRAW) u->dirty = 1;
        else if (r == T48_KBD_DONE || r == T48_KBD_CANCEL) kbd_result(u, r);
    }
    if (u->screen == SC_CONNECTING || u->screen == SC_RX) {
        int connected, connecting, refused;
        char status[192], err[128];
        net_now(u, &connected, &connecting, &refused, status, sizeof status, err, sizeof err);
        if (u->screen == SC_CONNECTING) {
            if (connected) {
                u->screen = SC_RX;
                u->notice[0] = 0;
                u->dirty = 1;
            } else if (refused || err[0]) {
                if (!u->notice_bad)
                    snprintf(u->notice, sizeof u->notice, "%s", err[0] ? err : status);
                u->notice_bad = 1;
                u->dirty = 1;
            }
        } else if (!connected && !connecting && !u->notice[0]) {
            snprintf(u->notice, sizeof u->notice, "Connection lost");
            u->notice_bad = 1;
            u->dirty = 1;
        }
    }
    if (!u->fetching && !u->fetch_seen) {
        u->fetch_seen = 1;
        u->dirty = 1;
    }
}

int ui_due(uber_ui *u)
{
    long long now = t48_now_ms();
    int ms, serial;

    if (u->dirty) return 1;
    if (u->screen == SC_RX) {
        pthread_mutex_lock(&u->sp.lock);
        serial = u->sp.serial;
        pthread_mutex_unlock(&u->sp.lock);
        return serial != u->sp_seen;
    }
    if (u->screen == SC_CONNECTING) ms = 200;
    else ms = 500;
    if (u->kbd_on) ms = 80;
    return now - u->last_draw >= ms;
}

void ui_event(uber_ui *u, const t48_event *ev)
{
    switch (ev->type) {
    case T48_EV_KEY: on_key(u, ev->key, ev->state); break;
    case T48_EV_TOUCH:
        if (u->kbd_on) kbd_result(u, t48_kbd_touch(&u->kbd, ev->state, ev->x, ev->y));
        else if (u->screen == SC_LIST) list_touch(u, t48_screen(), ev->state, ev->x, ev->y);
        else if (u->screen == SC_RX) rx_touch(u, t48_screen(), ev->state, ev->x, ev->y);
        else if (u->screen == SC_CONNECTING && ev->state == T48_TOUCH_DOWN && ev->y < HEAD && ev->x < 130)
            leave_receiver(u);
        break;
    case T48_EV_TIMER: tick(u); break;
    case T48_EV_THEME: u->dirty = 1; break;
    case T48_EV_PAUSE:
        u->paused = 1;
        if (u->net) { net_stop(u->net); u->net = NULL; }
        t48_paused();
        u->dirty = 1;
        break;
    case T48_EV_RESUME:
        u->paused = 0;
        if (u->net_wanted && !u->net) connect_current(u);
        u->dirty = 1;
        break;
    }
}

void ui_draw(uber_ui *u)
{
    t48_surface *s = t48_screen();
    int serial;
    if (!s) return;
    pthread_mutex_lock(&u->sp.lock);
    serial = u->sp.serial;
    pthread_mutex_unlock(&u->sp.lock);
    if (u->kbd_on) {
        draw_freq(u, s);
        t48_damage_all();
    } else switch (u->screen) {
    case SC_LIST:
        draw_list(u, s);
        t48_damage_all();
        break;
    case SC_CONNECTING:
        draw_connecting(u, s);
        t48_damage_all();
        break;
    case SC_RX:
        if (u->dirty) draw_rx(u, s);
        else draw_rx_stream(u, s);
        break;
    default:
        t48_ui_clear(s, TH->bg);
        t48_damage_all();
        break;
    }
    u->sp_seen = serial;
    u->last_draw = t48_now_ms();
    u->dirty = 0;
}

int ui_init(uber_ui *u)
{
    const char *v;
    char path[240];

    memset(u, 0, sizeof *u);
    pthread_mutex_init(&u->lock, NULL);
    pthread_mutex_init(&u->list.lock, NULL);
    pthread_mutex_init(&u->ns.lock, NULL);
    spectrum_init(&u->sp);
    if (audio_init(&u->au) < 0) {
        /* silent is still a working receiver */
    }
    make_lut();

    u->scr = t48_screen();

    v = t48_setting("my_receiver", "http://ubersdr.lan/");
    snprintf(u->my_receiver, sizeof u->my_receiver, "%s", v && *v ? v : "http://ubersdr.lan/");
    v = t48_setting("directory", "https://instances.ubersdr.org/api/instances");
    snprintf(u->directory, sizeof u->directory, "%s", v && *v ? v : "https://instances.ubersdr.org/api/instances");
    v = t48_setting("password", "");
    snprintf(u->password, sizeof u->password, "%s", v ? v : "");
    v = getenv("T48_APP_DATA");
    snprintf(path, sizeof path, "%s/instances.json", v && *v ? v : ".");
    snprintf(u->cache, sizeof u->cache, "%s", path);

    snprintf(u->mode, sizeof u->mode, "usb");
    u->freq = 14074000;
    u->bwlow = 50;
    u->bwhigh = 2750;
    u->filter = 2;
    u->step = STEP_DEFAULT;
    u->band = -1;
    /* a 30 MHz overview hides an FT8 signal in one 29 kHz bin; open on the
     * tuned frequency with a view that can resolve it, and zoom out from there */
    u->center = u->freq;
    u->span = 200000;
    u->bin_hz = (double)source_span(200000) / 1024.0;
    u->volume = 16;
    u->muted = 0;
    u->screen = SC_LIST;
    u->sel = 0;
    u->top = 0;
    u->last_draw = 0;
    u->dirty = 1;

    audio_set_volume(&u->au, u->volume);
    instances_mine(&u->list, u->my_receiver);
    list_fetch(u);
    t48_timer(0, 50, 1);
    return 0;
}

void ui_close(uber_ui *u)
{
    if (u->net) { net_stop(u->net); u->net = NULL; }
    if (u->fetching) {
        u->fetching = 0;
        pthread_join(u->fetch_thread, NULL);
    }
    audio_close(&u->au);
}
