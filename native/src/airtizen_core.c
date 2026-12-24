#include "airtizen_core.h"
#include <math.h>
#include "airtizen_json.h"
#include "airtizen_video.h"
#include "airtizen_metadata.h"
#include "airtizen_photo.h"
#include "airtizen_bitstream.h"
#include "airtizen_playback.h"
#include "airtizen_mdns.h"
#include "airtizen_eq.h"
#include "airtizen_dacp.h"
#include "raop.h"
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <stdint.h>
#include <time.h>

int airtizen_audio_open(int sample_rate, int channels, int bits_per_sample);
/* dry: the same frames before EQ and volume, for the visualizer. */
int airtizen_audio_write(const void *pcm, const void *dry, size_t bytes);
/* Output meter fed from here while a bitstream plays; NULL hands it back to the output. */
void airtizen_audio_meter(const int16_t *stereo, size_t frames);
unsigned long airtizen_audio_underruns(void);
extern unsigned long raop_buffer_lost_packets;
void airtizen_audio_close(void);

static raop_t *g_raop;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_audio_lock = PTHREAD_MUTEX_INITIALIZER;
static airtizen_core_state g_state;
static float g_gain = 1.0f;
static unsigned g_sessions;
/* Senders may pause without a FLUSH, by stopping the packets or by sending
 * silence, and a late packet after a FLUSH set "playing" again for good. */
#define AUDIO_STALL_US 800000ULL
#define AUDIO_SILENCE_US 1500000ULL
static uint64_t g_last_packet, g_last_sound;
#ifdef __native_client__
uint64_t airtizen_nacl_now_us(void);
static uint64_t now_us(void) { return airtizen_nacl_now_us(); }
#else
static uint64_t now_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000ULL + (uint64_t)t.tv_nsec / 1000; }
#endif
static int has_sound(const void *pcm, size_t bytes) {
    const int16_t *samples = pcm; size_t i, count = bytes / 2;
    for (i = 0; i < count; ++i) if (samples[i] > 2 || samples[i] < -2) return 1;
    return 0;
}
#define LOG_COUNT 32
#define LOG_LENGTH 180
static char g_logs[LOG_COUNT][LOG_LENGTH];
static unsigned g_log_next, g_log_count;

/* Off unless Developer mode is on: the library then formats nothing either. */
static volatile int g_logging;
static void log_cb(void *cls, int level, const char *msg) {
    (void)cls;
    if (!g_logging || !msg || level > RAOP_LOG_INFO) return;
    pthread_mutex_lock(&g_lock);
    snprintf(g_logs[g_log_next], LOG_LENGTH, "%ld [%d] %.145s", (long)time(NULL), level, msg);
    g_log_next = (g_log_next + 1) % LOG_COUNT;
    if (g_log_count < LOG_COUNT) ++g_log_count;
    pthread_mutex_unlock(&g_lock);
}
void airtizen_core_note(const char *message) {
    if (message) log_cb(NULL, RAOP_LOG_INFO, message);
}
static void fail(const char *error) {
    pthread_mutex_lock(&g_lock);
    snprintf(g_state.last_error, sizeof(g_state.last_error), "%s", error);
    snprintf(g_state.audio, sizeof(g_state.audio), "failed");
    pthread_mutex_unlock(&g_lock);
    log_cb(NULL, RAOP_LOG_ERR, error);
}
static void cb_metadata(void *cls,void *session,const void *data,int size,const char *name,const char *id){
    static char last[512];char now[512];airtizen_metadata_state track;
    (void)cls;(void)session;(void)name;(void)id;if(size>0 && airtizen_metadata_parse(data,(size_t)size)<0)log_cb(NULL,RAOP_LOG_WARNING,"Rejected malformed music metadata");
    /* A new title or artist is a new track: loudness is measured afresh. */
    airtizen_metadata_snapshot(&track);snprintf(now,sizeof(now),"%s\n%s",track.title,track.artist);
    if(track.title[0] && strcmp(now,last)){memcpy(last,now,sizeof(last));airtizen_eq_new_track();}
}
static void cb_artwork(void *cls,void *session,const void *data,int size,const char *name,const char *id){
    (void)cls;(void)session;(void)name;(void)id;if(size>0 && airtizen_metadata_artwork(data,(size_t)size)<0)log_cb(NULL,RAOP_LOG_WARNING,"Rejected invalid/oversized artwork");
}
/* Track change state (audio lock): see airtizen_core_set_transition. */
static int g_transition, g_fade_in = -1; /* frames of fade-in done; -1 none */
static uint32_t g_track_start, g_track_end; /* RTP time, as audio pts; equal: unknown */
static void cb_progress(void *cls,void *session,unsigned start,unsigned current,unsigned end,const char *name,const char *id){
    (void)cls;(void)session;(void)name;(void)id;airtizen_metadata_progress(start,current,end);
    pthread_mutex_lock(&g_audio_lock); g_track_start = start; g_track_end = end; pthread_mutex_unlock(&g_audio_lock);
}
static void cb_audio_format(void *cls, unsigned ct) {
    (void)cls;
    pthread_mutex_lock(&g_lock);
    snprintf(g_state.codec, sizeof(g_state.codec), "%s", ct==2 ? "ALAC" : ct==4 ? "AAC-LC" : "AAC-ELD");
    pthread_mutex_unlock(&g_lock);
    log_cb(NULL,RAOP_LOG_INFO,ct==2 ? "Negotiated lossless ALAC" : ct==4 ? "Negotiated AAC-LC" : "Negotiated AAC-ELD");
}
static void cb_pairing_verified(void *cls) {
    (void)cls;
    pthread_mutex_lock(&g_lock); g_state.paired = 1; pthread_mutex_unlock(&g_lock);
    log_cb(NULL, RAOP_LOG_INFO, "Pair-verify signature verified");
}
static void cb_connected(void *cls, const char *name, const char *id) {
    (void)cls; (void)id;
    pthread_mutex_lock(&g_lock);
    ++g_sessions;
    g_state.connected = 1;
    snprintf(g_state.device, sizeof(g_state.device), "%s", name ? name : "AirPlay device");
    pthread_mutex_unlock(&g_lock);
    log_cb(NULL, RAOP_LOG_INFO, "Client connected");
}
/* Track change. Gapless: a FLUSH (senders send one on a track change too)
 * keeps what is already queued, so the old track plays to its last sample,
 * and the Dolby/DTS encoder keeps its stream: the TV's player never restarts.
 * Fade: as Gapless, and the old track's last 2 s fade out (measured from its
 * end, as the sender reports it) and the next one fades in over 1 s after a
 * FLUSH. No overlap: AirPlay sends the next track only after the old one. */
void airtizen_core_set_transition(int mode) { pthread_mutex_lock(&g_audio_lock); g_transition = mode >= AIRTIZEN_TRANSITION_OFF && mode <= AIRTIZEN_TRANSITION_FADE ? mode : 0; pthread_mutex_unlock(&g_audio_lock); }
int airtizen_core_transition(void) { int mode; pthread_mutex_lock(&g_audio_lock); mode = g_transition; pthread_mutex_unlock(&g_audio_lock); return mode; }
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#define FADE_OUT_S 2 /* RTP time counts 44.1 kHz samples */
#define FADE_IN_S 1
/* Raised cosine 0..1: no click at either end. */
static float fade_curve(double x) { return x <= 0 ? 0.0f : x >= 1 ? 1.0f : (float)(0.5 - 0.5 * cos(M_PI * x)); }
/* Fade gain of frame i of a packet starting at RTP time pts; 1: none. Audio lock held. */
static float fade_gain(uint32_t pts, size_t i, unsigned rate) {
    float g = 1.0f;
    uint32_t total = g_track_end - g_track_start, at = pts + (uint32_t)i - g_track_start;
    if (g_transition != AIRTIZEN_TRANSITION_FADE) return 1.0f;
    if (total > 2u * FADE_OUT_S * 44100u && at < total && total - at < FADE_OUT_S * 44100u) g = fade_curve((double)(total - at) / (FADE_OUT_S * 44100.0));
    if (g_fade_in >= 0) g *= fade_curve((double)(g_fade_in + (long)i) / ((double)FADE_IN_S * rate));
    return g;
}
static void stop_audio(int always) {
    pthread_mutex_lock(&g_audio_lock);
    if (always || !g_transition) { airtizen_audio_close(); airtizen_bitstream_reset(); }
    if (!always && g_transition == AIRTIZEN_TRANSITION_FADE) g_fade_in = 0;
    if (always) { g_fade_in = -1; g_track_start = g_track_end = 0; }
    pthread_mutex_unlock(&g_audio_lock);
}
static void cb_audio_flush(void *cls, void *session, const char *name, const char *id) {
    (void)cls; (void)session; (void)name; (void)id;
    stop_audio(0);
    pthread_mutex_lock(&g_lock);
    snprintf(g_state.audio, sizeof(g_state.audio), "idle"); g_state.bitstream = 0;
    pthread_mutex_unlock(&g_lock);
}
static void cb_disconnected(void *cls, const char *name, const char *id) {
    int last;
    pthread_mutex_lock(&g_lock);
    if(g_sessions)--g_sessions;
    last=g_sessions==0;
    if(last){g_state.connected=0;g_state.paired=0;g_state.device[0]=0;}
    pthread_mutex_unlock(&g_lock);
    if(last){stop_audio(1);cb_audio_flush(cls,NULL,name,id);airtizen_metadata_reset();airtizen_dacp_clear();}
    log_cb(NULL,RAOP_LOG_INFO,"Client stream disconnected");
}
static void cb_video_flush(void *cls){(void)cls;airtizen_video_reset();}
/* Writes everything or fails: 0, or -1 with the failure recorded. */
static int write_all(const void *pcm, const void *dry, size_t bytes) {
    size_t written = 0;
    while (written < bytes) {
        int rc = airtizen_audio_write((const unsigned char *)pcm + written, (const unsigned char *)dry + written, bytes - written);
        if (rc <= 0 || (size_t)rc > bytes - written) {
            if (rc == 0) { pthread_mutex_lock(&g_lock); ++g_state.audio_overflows; pthread_mutex_unlock(&g_lock); }
            return -1;
        }
        written += (size_t)rc;
    }
    return 0;
}
/* The visualizer and meter follow the media player instead (airtizen_bitstream_tap). */
static int bitstream_sink(const int16_t *dry, const int16_t *front, size_t frames, void *opaque) {
    (void)opaque; (void)dry; (void)front; (void)frames;
    return 0;
}
static int g_bitstream_on;
/* external_gain < 0: AirPlay audio at the sender's volume; else another
 * source (Snapcast) at its own volume. */
static void audio_in_route(pcm_data_struct *data, const char *name, float external_gain, int route);
static void audio_in(pcm_data_struct *data, const char *name, float external_gain) { audio_in_route(data, name, external_gain, -1); }
/* route >= 0: a test signal for these channels, past EQ and loudness. */
static void audio_in_route(pcm_data_struct *data, const char *name, float external_gain, int route) {
    int rc, bits, fading;
    int16_t scaled[4096];
    size_t offset = 0, length;
    float gain;
    if (!data || !data->data || data->data_len <= 0) return;
    if (data->bits_per_sample != 16 || data->channels < 1 || data->channels > 2 ||
        data->sample_rate < 8000 || data->sample_rate > 192000 ||
        data->data_len % (2 * data->channels)) { fail("invalid_pcm_format"); return; }
    pthread_mutex_lock(&g_lock); gain = external_gain >= 0 ? external_gain : g_gain;
    /* Music only: mirroring audio (AAC-ELD) stays PCM, in sync with its picture. */
    bits = airtizen_bitstream_wanted() && strcmp(g_state.codec, "AAC-ELD") && (data->sample_rate == 44100 || data->sample_rate == 48000);
    pthread_mutex_unlock(&g_lock);
    pthread_mutex_lock(&g_audio_lock);
    /* The TV's media player plays the bitstream (the page fetches it); the
     * PCM output stays closed so the TV does not mix it in. */
    if (bits != g_bitstream_on) { g_bitstream_on = bits; airtizen_bitstream_reset(); airtizen_audio_close(); if (!bits) airtizen_audio_meter(NULL, 0); }
    rc = bits ? 0 : airtizen_audio_open((int)data->sample_rate, data->channels, data->bits_per_sample);
    if (rc != 0) { pthread_mutex_unlock(&g_audio_lock); fail("audio_open_failed"); return; }
    length = (size_t)data->data_len;
    /* Common case (EQ off, full sender volume): hand the decoder's PCM to the
     * output queue directly, without the intermediate copy. */
    fading = route < 0 && external_gain < 0 && (fade_gain(data->pts, 0, data->sample_rate) < 1.0f || fade_gain(data->pts, length / (2 * data->channels), data->sample_rate) < 1.0f);
    if (!fading && g_fade_in >= 0) g_fade_in = -1; /* done */
    if (!bits && route >= 0) {
        /* PCM test: left and right as chosen; the rears and subwoofer exist only in the bitstream. */
        int16_t *pcm = (int16_t *)data->data; size_t i, frames = length / 4;
        for (i = 0; data->channels == 2 && i < frames; ++i) { if (!(route & 1)) pcm[i * 2] = 0; if (!(route & 2)) pcm[i * 2 + 1] = 0; }
        if (write_all(data->data, data->data, length)) { pthread_mutex_unlock(&g_audio_lock); fail("audio_write_failed"); return; }
        offset = length;
    } else if (!bits && gain == 1.0f && !airtizen_eq_active() && !fading) {
        if (write_all(data->data, data->data, length)) { pthread_mutex_unlock(&g_audio_lock); fail("audio_write_failed"); return; }
        offset = length;
    }
    while (offset < length) {
        size_t bytes = length - offset;
        if (bytes > sizeof(scaled)) bytes = sizeof(scaled);
        bytes -= bytes % (2 * data->channels);
        memcpy(scaled, (const unsigned char *)data->data + offset, bytes);
        /* Graphic EQ; flat/disabled settings keep the exact legacy gain path. */
        if (fading) {
            size_t f, c, frames = bytes / (2 * data->channels), first = offset / (2 * data->channels);
            for (f = 0; f < frames; ++f) { float g = fade_gain(data->pts, first + f, data->sample_rate); for (c = 0; c < data->channels; ++c) scaled[f * data->channels + c] = (int16_t)lrintf(scaled[f * data->channels + c] * g); }
        }
        if (route < 0) airtizen_eq_process(scaled, bytes / (2 * data->channels), data->channels, data->sample_rate, gain);
        airtizen_bitstream_route(route > 0 ? route : 0);
        rc = bits ? airtizen_bitstream_process(scaled, (const int16_t *)((const unsigned char *)data->data + offset), bytes / (2 * data->channels), data->channels, data->sample_rate, bitstream_sink, NULL)
                  : write_all(scaled, (const unsigned char *)data->data + offset, bytes);
        if (rc) { pthread_mutex_unlock(&g_audio_lock); fail(bits ? "bitstream_failed" : "audio_write_failed"); return; }
        offset += bytes;
    }
    if (fading && g_fade_in >= 0) g_fade_in += (int)(length / (2 * data->channels));
    pthread_mutex_unlock(&g_audio_lock);
    {
        int sound = has_sound(data->data, length);
        uint64_t now = now_us();
        pthread_mutex_lock(&g_lock);
        /* Playback starts again only with sound: silence keeps a pause. */
        if (sound) g_last_sound = now;
        g_last_packet = now;
    }
    g_state.connected = 1;
    snprintf(g_state.device, sizeof(g_state.device), "%s", name ? name : "AirPlay device");
    g_state.sample_rate = data->sample_rate; g_state.audio_bytes += length; g_state.bitstream = bits;
#if defined(__TIZEN__) || defined(__native_client__)
    snprintf(g_state.audio, sizeof(g_state.audio), "playing");
#else
    snprintf(g_state.audio, sizeof(g_state.audio), "host_stub");
#endif
    g_state.last_error[0] = 0;
    pthread_mutex_unlock(&g_lock);
}
static void cb_audio_process(void *cls, pcm_data_struct *data, const char *name, const char *id) {
    (void)cls; (void)id; audio_in(data, name, -1);
}
int airtizen_core_feed(const int16_t *pcm, size_t frames, int channels, int rate, float gain, const char *name, const char *codec) {
    pcm_data_struct data;
    pthread_mutex_lock(&g_lock);
    if (g_sessions) { pthread_mutex_unlock(&g_lock); return -1; } /* an AirPlay sender has the output */
    snprintf(g_state.codec, sizeof(g_state.codec), "%s", codec);
    pthread_mutex_unlock(&g_lock);
    memset(&data, 0, sizeof(data));
    data.data = (unsigned short *)pcm; data.data_len = (int)(frames * (size_t)channels * 2);
    data.channels = (uint16_t)channels; data.bits_per_sample = 16; data.sample_rate = (uint32_t)rate;
    audio_in(&data, name, gain < 0 ? 0 : gain > 1 ? 1 : gain);
    return 0;
}
int airtizen_core_feed_test(const int16_t *pcm, size_t frames, int channels) {
    pcm_data_struct data;
    pthread_mutex_lock(&g_lock);
    if (g_sessions) { pthread_mutex_unlock(&g_lock); return -1; }
    snprintf(g_state.codec, sizeof(g_state.codec), "Test signal");
    pthread_mutex_unlock(&g_lock);
    memset(&data, 0, sizeof(data));
    data.data = (unsigned short *)pcm; data.data_len = (int)(frames * 4);
    data.channels = 2; data.bits_per_sample = 16; data.sample_rate = 48000;
    audio_in_route(&data, "Test signal", 1.0f, channels);
    return 0;
}
void airtizen_core_feed_end(void) {
    int idle;
    pthread_mutex_lock(&g_lock); idle = !g_sessions; pthread_mutex_unlock(&g_lock);
    if (!idle) return;
    stop_audio(1); cb_audio_flush(NULL, NULL, NULL, NULL);
    pthread_mutex_lock(&g_lock); g_state.connected = 0; g_state.device[0] = 0; pthread_mutex_unlock(&g_lock);
}
static void cb_video_process(void *cls, h264_decode_struct *data, const char *name, const char *id) {
    int result;
    (void)cls; (void)id;
    if (!data || !data->data || data->data_len <= 0) return;
    result=data->frame_type==0 ? airtizen_video_configure(data->data,(size_t)data->data_len) :
        airtizen_video_frame(data->data,(size_t)data->data_len,data->pts);
    if(data->frame_type==0 && result==0){airtizen_photo_reset();airtizen_playback_stop();}
    pthread_mutex_lock(&g_lock);
    if(data->frame_type!=0)++g_state.video_frames;
    if(result<0) snprintf(g_state.last_error,sizeof(g_state.last_error),"invalid_video_stream");
    else { g_state.connected=1;snprintf(g_state.device,sizeof(g_state.device),"%s",name ? name : "AirPlay device"); }
    pthread_mutex_unlock(&g_lock);
    if(result<0)log_cb(NULL,RAOP_LOG_ERR,"Video input or MP4 packaging failed");
}
static void cb_audio_set_volume(void *cls, void *session, float volume, const char *name, const char *id) {
    (void)cls; (void)session; (void)name; (void)id;
    if (!isfinite(volume)) return;
    if (volume > 0) volume = 0;
    pthread_mutex_lock(&g_lock);
    g_gain = volume <= -144 ? 0 : powf(10.0f, volume / 20.0f);
    /* Sender volume for the on-screen indicator: AirPlay -30..0 dB, -144 = mute. */
    g_state.volume_db = volume < -144 ? -144 : volume; ++g_state.volume_version;
    pthread_mutex_unlock(&g_lock);
}
int airtizen_core_start(const char *device_name) {
    unsigned short port = 5000;
    int rc;
    raop_callbacks_t cb;
    (void)device_name;
    if (g_raop) return 0;
    memset(&cb, 0, sizeof(cb));
    cb.video_flush=cb_video_flush;
    cb.audio_set_metadata=cb_metadata;cb.audio_set_coverart=cb_artwork;cb.audio_set_progress=cb_progress;
    cb.audio_format = cb_audio_format;
    cb.pairing_verified = cb_pairing_verified;
    cb.connected = cb_connected; cb.disconnected = cb_disconnected;
    cb.audio_process = cb_audio_process; cb.video_process = cb_video_process;
    cb.audio_flush = cb_audio_flush; cb.audio_set_volume = cb_audio_set_volume;
    pthread_mutex_lock(&g_lock);
    memset(&g_state, 0, sizeof(g_state)); g_gain = 1;g_sessions=0;
    snprintf(g_state.audio, sizeof(g_state.audio), "idle");
    snprintf(g_state.codec, sizeof(g_state.codec), "AAC-ELD");
    pthread_mutex_unlock(&g_lock);
    g_raop = raop_init(4, &cb);
    if (!g_raop) { fail("raop_init_failed"); return -1; }
    {
        unsigned char key[32];
        raop_get_public_key(g_raop, key);
        if (airtizen_mdns_set_public_key(key)) {
            raop_destroy(g_raop); g_raop = NULL; fail("discovery_identity_failed"); return -1;
        }
    }
    raop_set_log_level(g_raop, g_logging ? RAOP_LOG_INFO : -1);
    raop_set_log_callback(g_raop, log_cb, NULL);
    rc = raop_start(g_raop, &port);
    if (rc < 0) { raop_destroy(g_raop); g_raop = NULL; fail("raop_start_failed"); return rc; }
    pthread_mutex_lock(&g_lock); g_state.running = 1; pthread_mutex_unlock(&g_lock);
    log_cb(NULL, RAOP_LOG_INFO, "RAOP listener started");
    return 0;
}
void airtizen_core_set_logging(int on) {
    g_logging = on;
    if (g_raop) raop_set_log_level(g_raop, on ? RAOP_LOG_INFO : -1);
    if (!on) { pthread_mutex_lock(&g_lock); g_log_count = g_log_next = 0; pthread_mutex_unlock(&g_lock); }
}
void airtizen_core_stop(void) {
    /* Join producer threads before closing the audio device. */
    if (g_raop) { raop_stop(g_raop); raop_destroy(g_raop); g_raop = NULL; }
    cb_disconnected(NULL, NULL, NULL);
    airtizen_video_reset();
    airtizen_metadata_reset();
    pthread_mutex_lock(&g_lock); g_state.running = 0; pthread_mutex_unlock(&g_lock);
    log_cb(NULL, RAOP_LOG_INFO, "RAOP listener stopped");
}
void airtizen_core_snapshot(airtizen_core_state *out) {
    uint64_t now;
    pthread_mutex_lock(&g_lock); *out = g_state;
    now = now_us();
    if (!strcmp(out->audio, "playing") && (now - g_last_packet > AUDIO_STALL_US || now - g_last_sound > AUDIO_SILENCE_US))
        snprintf(out->audio, sizeof(out->audio), "paused");
    pthread_mutex_unlock(&g_lock);
    /* Gap counters for Diagnostics; read racily, a stale value is harmless. */
    out->audio_underruns = airtizen_audio_underruns(); out->audio_lost = raop_buffer_lost_packets;
}
void airtizen_core_logs_json(char *out, size_t capacity) {
    unsigned i;
    size_t used = 1;
    if (capacity < 3) return;
    out[0] = '[';
    pthread_mutex_lock(&g_lock);
    for (i = 0; i < g_log_count; ++i) {
        char quoted[LOG_LENGTH * 6 + 3];
        unsigned idx = (g_log_next + LOG_COUNT - g_log_count + i) % LOG_COUNT;
        int n = airtizen_json_quote(quoted, sizeof(quoted), g_logs[idx]);
        if (n < 0 || used + (size_t)n + 3 > capacity) break;
        if (i) out[used++] = ',';
        memcpy(out + used, quoted, (size_t)n); used += (size_t)n;
    }
    pthread_mutex_unlock(&g_lock);
    out[used++] = ']'; out[used] = 0;
}
