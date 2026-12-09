/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * ubersdr: the shared types and the interfaces between the parts.
 * The receiver does the DSP; this app is the client.
 */
#ifndef UBERSDR_APP_H
#define UBERSDR_APP_H

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include "t48.h"

#define UBER_MAX_INSTANCES 160
#define UBER_UA "t48s-ubersdr/0.1"

typedef struct uber_instance {
    char name[64];
    char callsign[16];
    char location[64];
    char url[240];          /* base URL, http:// or https://, no trailing slash needed */
    char host[128];
    int port;
    int tls;
    double distance_km;
    double bearing;
    int load_ok;
    int available;
    int max_clients;
    int max_session;
    int mine;               /* the My receiver row */
} uber_instance;

typedef struct uber_list {
    pthread_mutex_t lock;
    uber_instance items[UBER_MAX_INSTANCES];
    int n;
    int loading;
    int done;
    char error[128];
} uber_list;

/* ---------- the spectrum view ---------- */

#define SPEC_MAX_BINS 2048
#define SPEC_ROWS 1000          /* 100 s at the receiver's 10 Hz */

typedef struct spectrum {
    pthread_mutex_t lock;
    int bins;               /* bins in the current view */
    double bin_hz;          /* Hz a bin */
    long long center_hz;    /* centre of the view */
    long long span_hz;      /* bins * bin_hz */
    int head;               /* next row to write */
    int have;               /* rows written, up to SPEC_ROWS */
    int serial;             /* bumped for every new row */
    int config_ok;
    uint8_t rows[SPEC_ROWS][SPEC_MAX_BINS];
    long long row_center[SPEC_ROWS];   /* the view each row was captured in */
    long long row_span[SPEC_ROWS];
    int row_bins[SPEC_ROWS];
    char error[64];
} spectrum;

void spectrum_init(spectrum *s);
/* One frame from the spectrum socket: the gzipped JSON config, or a SPEC frame. */
void spectrum_frame(spectrum *s, const unsigned char *data, size_t len);

/* ---------- the audio ---------- */

typedef struct audio {
    pthread_mutex_t lock;
    int open;               /* the sound ring is open */
    int muted;
    int volume;             /* 0 to 16 */
    int have_power;
    float power_db;         /* from the audio header */
    float noise_db;
    int dry;                /* times the ring ran out, for the log */
    int packets;
    void *dec;              /* the Opus decoder, audio.c's */
    int dec_rate, dec_ch;
} audio;

int audio_init(audio *a);
void audio_close(audio *a);
/* One binary frame from the audio socket: 21-byte header then an Opus packet. */
void audio_frame(audio *a, const unsigned char *data, size_t len);
void audio_set_volume(audio *a, int volume);
void audio_set_mute(audio *a, int muted);

/* ---------- the HTTP and WebSocket layers ---------- */

/* 0 and a body on success, -1 with a reason. Free the body with http_free. */
int http_get(const char *url, char **body, size_t *len, char *err, size_t errn);
int http_post_json(const char *url, const char *json, char **body, size_t *len, char *err, size_t errn);
void http_free(void *body);

typedef struct uber_ws uber_ws;
typedef void (*ws_cb)(void *ctx, int binary, const unsigned char *data, size_t len);

/* Blocks for the connection and the upgrade, up to a timeout. NULL with a reason. */
uber_ws *ws_open(const char *url, const char *ua, const char *password, char *err, size_t errn);
int ws_fd(const uber_ws *ws);
/* Reads what has arrived; 0 if nothing complete, -1 when the socket has gone. */
int ws_read(uber_ws *ws, ws_cb cb, void *ctx);
int ws_send_text(uber_ws *ws, const char *text, size_t len);
int ws_send_binary(uber_ws *ws, const void *data, size_t len);
void ws_close(uber_ws *ws);

/* ---------- the receiver connection ---------- */

typedef struct net_state {
    pthread_mutex_t lock;
    int connecting;
    int connected;
    int refused;
    int audio_ok;
    int spec_ok;
    char status[192];
    char error[128];
} net_state;

typedef struct net_params {
    long long frequency;    /* the tuned frequency */
    char mode[8];           /* usb, lsb, cwu, cwl, am */
    int bw_low, bw_high;    /* filter edges, Hz */
    long long center;       /* spectrum centre */
    double bin_hz;          /* 0: the server's full span */
} net_params;

typedef struct uber_net uber_net;

/* Starts the session and both sockets in a thread of its own. */
uber_net *net_start(const uber_instance *inst, const char *password, const net_params *p,
                    spectrum *sp, audio *au, net_state *st);
void net_stop(uber_net *n);
int net_tune(uber_net *n, long long frequency, const char *mode, int low, int high);
int net_zoom(uber_net *n, long long center, double bin_hz);
int net_pan(uber_net *n, long long center);
int net_mute(uber_net *n, int muted);

/* ---------- the instance list ---------- */

int instances_fetch(const char *directory, const char *cache, uber_list *list);
int instances_parse(const char *json, size_t len, uber_list *list);
void instances_mine(uber_list *list, const char *url);

/* ---------- the UI and the bands, in main.c, ui.c and bands.c ---------- */

typedef struct uber_band {
    const char *name;
    long long low, high;    /* Hz */
    long long frequency;    /* where a tap tunes */
    const char *mode;
    int bw_low, bw_high;
    long long span;         /* spectrum span, Hz */
} uber_band;

extern const uber_band uber_bands[];
extern const int uber_band_count;

#endif
