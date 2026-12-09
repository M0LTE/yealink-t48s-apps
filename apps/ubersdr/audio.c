// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * audio.c: the receiver's sound, decoded from the audio socket.
 *
 * A binary frame from the socket is a 21-byte little-endian header and then an
 * Opus packet: a 64-bit timestamp, the source rate, the channel count, and the
 * power and noise in dBFS. The timestamp and the source rate are not needed
 * here; the packet says what it is. Live is 12 kHz mono, and libopus decodes
 * it at 16 kHz mono, the one format the sound ring takes (t48_sound_rate), so
 * a 20 ms packet becomes 320 samples. A stereo stream is averaged down to
 * mono. The decoder is made at the channel count the header gives and is made
 * again if that changes.
 *
 * One thread writes: the one that reads the socket. Nothing here waits for
 * room in the ring; a packet it cannot take is lost and counted, because the
 * network must not stop for the loudspeaker. Volume is 0 to 16 and scales the
 * samples; a mute stops the writes. Both are read under the lock, and the
 * waterfall does not care either way.
 *
 * The header's -999 in power or noise is the receiver saying it has no
 * reading; have_power is 0 then and the S-meter shows nothing. No sound
 * service (an older shell, or no permission) leaves the decode working and the
 * counters moving, but writes nothing: the app is silent and the waterfall
 * carries on.
 */
#include <stdint.h>
#include <string.h>
#include <opus/opus.h>
#include "app.h"

#define HEADER 21               /* bytes before the Opus packet */
#define RATE 16000              /* the sound ring's rate, and the decode rate */
#define MAX_FRAME 4096          /* samples a channel: 120 ms at 16 kHz is 1920 */
#define FULL 16                 /* volume that leaves the samples untouched */
#define NO_READING (-900.0f)    /* below this is the -999 no-reading sentinel */

static uint32_t rd32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static float rdf32(const unsigned char *p)
{
    uint32_t u = rd32(p);
    float f;

    memcpy(&f, &u, sizeof f);
    return f;
}

#if T48_API_LEVEL >= 4

/* The socket has one reader, so these are its scratch. A stereo decode of
 * MAX_FRAME frames is interleaved and takes twice the room. */
static int16_t pcm[MAX_FRAME * 2];
static int16_t mono[MAX_FRAME];
static int lost;                /* samples the ring could not take */

/* The decoder follows the header's channel count. Called with the lock held;
 * only the socket's reader decodes, so it is the only maker and user. */
static OpusDecoder *decoder(audio *a, int channels)
{
    int err = 0;

    if (a->dec && a->dec_ch == channels) return a->dec;

    if (a->dec) {
        opus_decoder_destroy(a->dec);
        a->dec = NULL;
        a->dec_ch = 0;
        a->dec_rate = 0;
    }
    a->dec = opus_decoder_create(RATE, channels, &err);
    if (!a->dec || err != OPUS_OK) {
        a->dec = NULL;
        return NULL;
    }
    a->dec_ch = channels;
    a->dec_rate = RATE;
    return a->dec;
}

#endif /* T48_API_LEVEL >= 4 */

int audio_init(audio *a)
{
    if (pthread_mutex_init(&a->lock, NULL)) return -1;

    a->open = 0;
    a->muted = 0;
    a->volume = FULL;
    a->have_power = 0;
    a->power_db = 0.0f;
    a->noise_db = 0.0f;
    a->dry = 0;
    a->packets = 0;
    a->dec = NULL;
    a->dec_rate = 0;
    a->dec_ch = 0;
#if T48_API_LEVEL >= 4
    lost = 0;
    if (t48_sound_open() == 0) a->open = 1;
#endif
    return 0;
}

/* The socket's reader has been stopped before this, so the decoder and the
 * ring are no longer in use. */
void audio_close(audio *a)
{
    if (a->dec) {
        opus_decoder_destroy(a->dec);
        a->dec = NULL;
    }
    a->dec_rate = 0;
    a->dec_ch = 0;

#if T48_API_LEVEL >= 4
    if (a->open) {
        t48_sound_close();
        a->open = 0;
    }
#endif
    pthread_mutex_destroy(&a->lock);
}

void audio_frame(audio *a, const unsigned char *data, size_t len)
{
    int channels;
    float power, noise;
#if T48_API_LEVEL >= 4
    int muted, volume, i, got, put;
    OpusDecoder *dec;
#endif

    if (!data || len <= HEADER) return;

    channels = data[12];
    power = rdf32(data + 13);
    noise = rdf32(data + 17);
    if (channels != 1 && channels != 2) return;

    pthread_mutex_lock(&a->lock);
#if T48_API_LEVEL >= 4
    dec = decoder(a, channels);
    muted = a->muted;
    volume = a->volume;
#endif
    a->packets++;
    a->power_db = power;
    a->noise_db = noise;
    a->have_power = power > NO_READING && noise > NO_READING;
    pthread_mutex_unlock(&a->lock);

#if T48_API_LEVEL >= 4
    if (!dec) return;

    got = opus_decode(dec, data + HEADER, (opus_int32)(len - HEADER), pcm,
                      MAX_FRAME, 0);
    if (got <= 0) return;

    if (channels == 2) {
        for (i = 0; i < got; i++)
            mono[i] = (int16_t)(((int)pcm[2 * i] + pcm[2 * i + 1]) / 2);
    } else {
        memcpy(mono, pcm, (size_t)got * sizeof mono[0]);
    }

    for (i = 0; i < got; i++)
        mono[i] = (int16_t)((mono[i] * volume) / FULL);

    if (muted) return;

    put = t48_sound_put(mono, got);

    pthread_mutex_lock(&a->lock);
    if (put >= 0 && put < got) lost += got - put;
    if (a->open) a->dry = (int)t48_sound_dry() + lost;
    else a->dry = lost;
    pthread_mutex_unlock(&a->lock);
#endif
}

void audio_set_volume(audio *a, int volume)
{
    if (volume < 0) volume = 0;
    if (volume > FULL) volume = FULL;

    pthread_mutex_lock(&a->lock);
    a->volume = volume;
    pthread_mutex_unlock(&a->lock);
}

void audio_set_mute(audio *a, int muted)
{
    pthread_mutex_lock(&a->lock);
    a->muted = muted ? 1 : 0;
    pthread_mutex_unlock(&a->lock);
}
