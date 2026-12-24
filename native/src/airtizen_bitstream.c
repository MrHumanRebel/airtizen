#include "airtizen_bitstream.h"
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/frame.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#ifndef M_SQRT1_2
#define M_SQRT1_2 0.70710678118654752440
#endif

#define RATE 48000
/* 44.1 -> 48 kHz: 160/147 polyphase windowed sinc, 32 taps per phase. */
#define UP 160
#define DOWN 147
#define TAPS 32
#define MAX_FRAME 1536
/* Upmix: surrounds carry the stereo difference, band-limited and delayed so
 * the image stays in front. Bass management: 4th-order Linkwitz-Riley at the
 * crossover; the bass goes only to LFE, the rest only to the speakers. Bass
 * left in the fronts would reach the subwoofer too (a decoder with small
 * speakers sends it there), past the subwoofer's own delay and polarity. */
#define LFE_GAIN 0.31622777 /* -10 dB: decoders play LFE 10 dB louder */
#define HEADROOM 0.70710678f /* the high pass can raise peaks of loud masters */
#define REAR_LOWEST 100 /* Hz: ambience has no use for less */
/* DTS carries LFE at 1/64 of the rate; its filters lose 5 dB at 80 Hz and
 * 11.5 dB at 120 Hz. Two symmetric 3-tap stages (-a, 1+2a, -a), 1 ms apart,
 * make up for it within about 1 dB without phase shift, but 2 ms late: the
 * other channels wait. Above 120 Hz too little is left to restore, one reason
 * the crossover ends there. The 12 dB slope leaves so much above the crossover
 * that full make-up would overload the encoder: it gets less (-2.5 dB at worst). */
#define DTS_LFE_TAP 48
#define DTS_LFE_A 1.5
#define DTS_LFE_A_12 0.8
#define DTS_LFE_DELAY (2 * DTS_LFE_TAP)
#define DELAY_MAX 4096 /* > 20 ms front + 40 ms rear + 3 ms at 48 kHz */
/* Stream: 256 ms fMP4 fragments, the last 64 (16 s) kept for the page. */
#define FRAGMENT_FRAMES 12288
#define PARTS 64
/* What the media player is playing, for the visualizer and output meter:
 * 2.7 s of dry mono and processed stereo, indexed by stream frame. */
#define HISTORY 131072

typedef struct { double b0, b1, b2, a1, a2, z1, z2; } biquad;
enum { PCM, AC3, DTS };

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_format = PCM, g_four, g_delay_us = 12000, g_crossover = 120, g_front_us, g_sub_us, g_flags, g_levels[3], g_slope = 24;
/* How Dolby Digital is packed for the TV's player, which accepts only some:
 * 0 AC-3 in an 'ac-3' entry, 1 AC-3 in 'mp4a' (esds 0xA5), 2 E-AC-3 ('ec-3'). */
static int g_variant;
static unsigned g_version = 1, g_tuning = 1;
static const char *g_name = "pcm";

/* Audio-thread state. */
static unsigned s_version, s_rate, s_tuning;
static unsigned s_delay_l, s_delay_r, s_front_d, s_sub_d;
static float s_front_gain = 1, s_rear_gain = 1, s_sub_gain = 1; /* level and polarity */
static int s_format = PCM, s_four, s_variant;
static AVCodecContext *s_codec;
static AVFrame *s_frame;
static AVPacket *s_packet;
static float s_kernel[UP][TAPS];
static int s_kernel_ready;
static float s_hist[2][TAPS], s_dry_hist[2][TAPS];
static unsigned long long s_in, s_out_time;
static float s_buf[6][MAX_FRAME];
static int16_t s_dry[MAX_FRAME * 2], s_front[MAX_FRAME * 2];
static size_t s_fill, s_period;
static float s_delay[2][DELAY_MAX], s_front_line[2][DELAY_MAX], s_sub_line[DELAY_MAX], s_bass_line[DELAY_MAX];
static unsigned s_delay_pos;
static biquad s_hp[4][4], s_sur_lp[2], s_lfe[4]; /* s_hp: front L R, rear L R */
static int s_slope, s_stages; /* crossover dB/octave, biquads in use */
static AVFormatContext *s_mux;
static uint8_t *s_pending; static size_t s_pending_size; static int s_write_failed;
static int64_t s_pts; static int s_in_fragment;

/* Fragments for the TV's media player (MSE), shared with the HTTP thread. */
static pthread_mutex_t g_stream_lock = PTHREAD_MUTEX_INITIALIZER;
static struct { uint8_t *data; size_t size; unsigned long long seq; } g_parts[PARTS];
static uint8_t *g_init; static size_t g_init_size;
static unsigned g_generation; static unsigned long long g_latest;
static const char *g_mime = "";
static int16_t g_hist_dry[HISTORY], g_hist_front[HISTORY * 2];
static unsigned long long s_written, g_written, g_play_frame, g_tapped;
static unsigned g_play_generation; static uint64_t g_play_at;
#ifdef __native_client__
uint64_t airtizen_nacl_now_us(void);
static uint64_t now_us(void) { return airtizen_nacl_now_us(); }
#else
static uint64_t now_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000ULL + (uint64_t)t.tv_nsec / 1000; }
#endif

int airtizen_bitstream_set(const char *name) {
    static const char *names[] = { "pcm", "ac3-2.1", "ac3-4.1", "dts-2.1", "dts-4.1" };
    int i;
    if (!name) return -1;
    for (i = 0; i < 5 && strcmp(name, names[i]); ++i) {}
    if (i == 5) return -1;
    pthread_mutex_lock(&g_lock);
    g_format = i == 0 ? PCM : i <= 2 ? AC3 : DTS; g_four = i == 2 || i == 4; g_name = names[i]; ++g_version;
    pthread_mutex_unlock(&g_lock);
    return 0;
}
int airtizen_bitstream_variant(int variant) {
    if (variant < 0 || variant > 2) return -1;
    pthread_mutex_lock(&g_lock);
    if (variant != g_variant) { g_variant = variant; ++g_version; } /* the encoder restarts: a new stream generation */
    pthread_mutex_unlock(&g_lock);
    return 0;
}
int airtizen_bitstream_tune(int delay_us, int crossover_hz) {
    if (delay_us < 0 || delay_us > 40000 || crossover_hz < 60 || crossover_hz > 120) return -1;
    pthread_mutex_lock(&g_lock); g_delay_us = delay_us; g_crossover = crossover_hz; ++g_tuning; pthread_mutex_unlock(&g_lock);
    return 0;
}
int airtizen_bitstream_align(int front_us, int sub_us, int flags) {
    if (front_us < 0 || front_us > 20000 || sub_us < 0 || sub_us > 20000 || flags < 0 || flags > 3) return -1;
    pthread_mutex_lock(&g_lock); g_front_us = front_us; g_sub_us = sub_us; g_flags = flags; ++g_tuning; pthread_mutex_unlock(&g_lock);
    return 0;
}
int airtizen_bitstream_levels(int front, int rear, int sub) {
    if (front < -120 || front > 60 || rear < -120 || rear > 60 || sub < -120 || sub > 60) return -1;
    pthread_mutex_lock(&g_lock); g_levels[0] = front; g_levels[1] = rear; g_levels[2] = sub; ++g_tuning; pthread_mutex_unlock(&g_lock);
    return 0;
}
int airtizen_bitstream_set_slope(int slope) {
    if (slope != 12 && slope != 24 && slope != 48) return -1;
    pthread_mutex_lock(&g_lock); g_slope = slope; ++g_tuning; pthread_mutex_unlock(&g_lock);
    return 0;
}
int airtizen_bitstream_slope(void) { int slope; pthread_mutex_lock(&g_lock); slope = g_slope; pthread_mutex_unlock(&g_lock); return slope; }
void airtizen_bitstream_get_levels(int levels[3]) { pthread_mutex_lock(&g_lock); memcpy(levels, g_levels, sizeof(g_levels)); pthread_mutex_unlock(&g_lock); }
void airtizen_bitstream_alignment(int *front_us, int *sub_us, int *flags) { pthread_mutex_lock(&g_lock); *front_us = g_front_us; *sub_us = g_sub_us; *flags = g_flags; pthread_mutex_unlock(&g_lock); }
void airtizen_bitstream_tuning(int *delay_us, int *crossover_hz) { pthread_mutex_lock(&g_lock); *delay_us = g_delay_us; *crossover_hz = g_crossover; pthread_mutex_unlock(&g_lock); }
const char *airtizen_bitstream_name(void) { const char *n; pthread_mutex_lock(&g_lock); n = g_name; pthread_mutex_unlock(&g_lock); return n; }
int airtizen_bitstream_wanted(void) { int w; pthread_mutex_lock(&g_lock); w = g_format != PCM; pthread_mutex_unlock(&g_lock); return w; }

static void lowpass(biquad *f, double hz, double q) {
    double w = 2 * M_PI * hz / RATE, a = sin(w) / (2 * q), c = cos(w), n = 1 + a;
    f->b0 = (1 - c) / 2 / n; f->b1 = (1 - c) / n; f->b2 = f->b0; f->a1 = -2 * c / n; f->a2 = (1 - a) / n; f->z1 = f->z2 = 0;
}
static void highpass(biquad *f, double hz, double q) {
    double w = 2 * M_PI * hz / RATE, a = sin(w) / (2 * q), c = cos(w), n = 1 + a;
    f->b0 = (1 + c) / 2 / n; f->b1 = -(1 + c) / n; f->b2 = f->b0; f->a1 = -2 * c / n; f->a2 = (1 - a) / n; f->z1 = f->z2 = 0;
}
static double run(biquad *f, double x) { double y = f->b0 * x + f->z1; f->z1 = f->b1 * x - f->a1 * y + f->z2; f->z2 = f->b2 * x - f->a2 * y; return y; }

static double cascade(biquad *f, double x) { int i; for (i = 0; i < s_stages; ++i) x = run(&f[i], x); return x; }

static void kernel(void) {
    /* Pass band to 20 kHz, Kaiser window (beta 8.6): images and aliases below -90 dB. */
    int p, k;
    double fc = 20000.0 / 44100.0, beta = 8.6, i0b = 0, t;
    for (k = 0, t = 1; k < 40; ++k) { i0b += t; t *= (beta / 2) * (beta / 2) / ((k + 1) * (k + 1)); }
    for (p = 0; p < UP; ++p) {
        double sum = 0, h[TAPS];
        for (k = 0; k < TAPS; ++k) {
            double d = (double)p / UP + k - TAPS / 2, x = d / (TAPS / 2), w = 0, s, i0 = 0, term = 1; int j;
            if (fabs(x) < 1) { double b = beta * sqrt(1 - x * x); for (j = 0; j < 40; ++j) { i0 += term; term *= (b / 2) * (b / 2) / ((j + 1) * (j + 1)); } w = i0 / i0b; }
            s = fabs(d) < 1e-9 ? 2 * fc : sin(2 * M_PI * fc * d) / (M_PI * d);
            h[k] = s * w; sum += h[k];
        }
        /* k counts back from the newest input sample, which lies TAPS/2 - frac ahead. */
        for (k = 0; k < TAPS; ++k) s_kernel[p][k] = (float)(h[k] / sum);
    }
    s_kernel_ready = 1;
}

static void clear_stream(void) {
    int i;
    pthread_mutex_lock(&g_stream_lock);
    for (i = 0; i < PARTS; ++i) { free(g_parts[i].data); g_parts[i].data = NULL; g_parts[i].size = 0; g_parts[i].seq = 0; }
    free(g_init); g_init = NULL; g_init_size = 0; g_latest = 0; g_mime = ""; g_written = g_tapped = 0; g_play_at = 0;
    pthread_mutex_unlock(&g_stream_lock);
}
static void close_mux(void) {
    if (s_mux) { if (s_mux->pb) { av_freep(&s_mux->pb->buffer); avio_context_free(&s_mux->pb); } avformat_free_context(s_mux); s_mux = NULL; }
    free(s_pending); s_pending = NULL; s_pending_size = 0; s_write_failed = 0; s_pts = 0; s_in_fragment = 0; s_written = 0;
}
static void close_encoder(void) { close_mux(); clear_stream(); avcodec_free_context(&s_codec); av_frame_free(&s_frame); av_packet_free(&s_packet); }
static int collect(void *opaque, const uint8_t *data, int size) {
    uint8_t *next; (void)opaque;
    if (size < 0 || s_pending_size + (size_t)size > (1U << 20) || !(next = realloc(s_pending, s_pending_size + (size_t)size + 1))) { s_write_failed = 1; return AVERROR(ENOMEM); }
    s_pending = next; memcpy(s_pending + s_pending_size, data, (size_t)size); s_pending_size += (size_t)size;
    return size;
}
/* Fragmented MP4: moov is written with the first fragment (AC-3 needs a
 * packet for its dac3 box), and split off here as the init segment. */
static int open_mux(void) {
    AVStream *stream; AVDictionary *options = NULL; uint8_t *buffer; int rc;
    if (avformat_alloc_output_context2(&s_mux, NULL, "mp4", NULL) < 0 || !s_mux || !(stream = avformat_new_stream(s_mux, NULL))) return -1;
    if (avcodec_parameters_from_context(stream->codecpar, s_codec) < 0) return -1;
    stream->time_base = (AVRational){ 1, RATE };
    if (!(buffer = av_malloc(32768)) || !(s_mux->pb = avio_alloc_context(buffer, 32768, 1, NULL, NULL, collect, NULL))) { av_free(buffer); return -1; }
    /* Bit-exact: no encoder tag (udta); no edit list or btrt box, which strict MSE parsers refuse. */
    s_mux->flags |= AVFMT_FLAG_CUSTOM_IO | AVFMT_FLAG_BITEXACT; s_mux->strict_std_compliance = FF_COMPLIANCE_EXPERIMENTAL;
    av_dict_set(&options, "movflags", "empty_moov+delay_moov+default_base_moof+frag_custom", 0);
    av_dict_set(&options, "use_editlist", "0", 0);
    av_dict_set(&options, "write_btrt", "0", 0);
    rc = avformat_write_header(s_mux, &options); av_dict_free(&options);
    return rc < 0 ? -1 : 0;
}
static size_t box_offset(const uint8_t *data, size_t size, const char *type) {
    size_t at = 0;
    while (at + 8 <= size) {
        size_t box = (size_t)data[at] << 24 | (size_t)data[at + 1] << 16 | (size_t)data[at + 2] << 8 | data[at + 3];
        if (!memcmp(data + at + 4, type, 4)) return at;
        if (box < 8) break;
        at += box;
    }
    return size;
}
static void put32(uint8_t *p, size_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static size_t get32(const uint8_t *p) { return (size_t)p[0] << 24 | (size_t)p[1] << 16 | (size_t)p[2] << 8 | p[3]; }
/* Variant 1: the muxer writes AC-3 only as an 'ac-3' entry; some players read
 * AC-3 only from an 'mp4a' entry with an MPEG-4 descriptor (object type 0xA5).
 * Rewrites moov/trak/mdia/minf/stbl/stsd/ac-3 in place of the init segment. */
static uint8_t *ac3_in_mp4a(const uint8_t *in, size_t size, size_t *out_size) {
    static const char *path[] = { "moov", "trak", "mdia", "minf", "stbl", "stsd" };
    static const uint8_t esds[35] = { 0, 0, 0, 35, 'e', 's', 'd', 's', 0, 0, 0, 0,
        0x03, 21, 0, 0, 0,                                   /* ES descriptor, ES_ID 0 */
        0x04, 13, 0xA5, 0x15, 0, 0x18, 0, 0, 0x06, 0xD6, 0, 0, 0x06, 0xD6, 0, /* AC-3, audio stream, 6144-byte buffer, 448 kb/s max and average */
        0x06, 1, 0x02 };                                     /* SL config */
    size_t parents[6], at = 0, end = size, entry, old, fresh, i; uint8_t *out;
    for (i = 0; i < 6; ++i) {
        at = at + box_offset(in + at, end - at, path[i]);
        if (at >= end || get32(in + at) > end - at) return NULL;
        parents[i] = at; end = at + get32(in + at); at += 8;
    }
    entry = parents[5] + 16; /* stsd: full box header and entry count */
    if (entry + 36 > end || memcmp(in + entry + 4, "ac-3", 4)) return NULL;
    old = get32(in + entry); fresh = 36 + sizeof(esds);
    if (old < 36 || entry + old > end || !(out = malloc(size - old + fresh))) return NULL;
    memcpy(out, in, entry + 36); memcpy(out + entry + 4, "mp4a", 4); put32(out + entry, fresh);
    memcpy(out + entry + 36, esds, sizeof(esds));
    memcpy(out + entry + fresh, in + entry + old, size - entry - old);
    for (i = 0; i < 6; ++i) put32(out + parents[i], get32(in + parents[i]) - old + fresh);
    *out_size = size - old + fresh;
    return out;
}
static int flush_fragment(void) {
    size_t split = 0; struct { uint8_t *data; size_t size; } part;
    if (av_write_frame(s_mux, NULL) < 0) return -1;
    avio_flush(s_mux->pb);
    /* With delay_moov the first flush writes only ftyp and moov. */
    if (!g_init && box_offset(s_pending, s_pending_size, "moof") == s_pending_size) {
        if (av_write_frame(s_mux, NULL) < 0) return -1;
        avio_flush(s_mux->pb);
    }
    if (s_write_failed || !s_pending_size) return -1;
    pthread_mutex_lock(&g_stream_lock);
    if (!g_init) {
        split = box_offset(s_pending, s_pending_size, "moof");
        if (split == s_pending_size || !(g_init = malloc(split))) { pthread_mutex_unlock(&g_stream_lock); return -1; }
        memcpy(g_init, s_pending, split); g_init_size = split;
        if (s_format == AC3 && s_variant == 1) {
            size_t n; uint8_t *patched = ac3_in_mp4a(g_init, split, &n);
            if (!patched) { free(g_init); g_init = NULL; g_init_size = 0; pthread_mutex_unlock(&g_stream_lock); return -1; }
            free(g_init); g_init = patched; g_init_size = n;
        }
        g_mime = s_format == DTS ? "dts" : s_variant == 2 ? "eac3" : s_variant == 1 ? "ac3-mp4a" : "ac3";
        ++g_generation;
    }
    part.size = s_pending_size - split;
    if (!(part.data = malloc(part.size))) { pthread_mutex_unlock(&g_stream_lock); return -1; }
    memcpy(part.data, s_pending + split, part.size);
    ++g_latest;
    free(g_parts[g_latest % PARTS].data);
    g_parts[g_latest % PARTS].data = part.data; g_parts[g_latest % PARTS].size = part.size; g_parts[g_latest % PARTS].seq = g_latest;
    pthread_mutex_unlock(&g_stream_lock);
    s_pending_size = 0; s_in_fragment = 0;
    return 0;
}
static int mux_packet(void) {
    s_packet->stream_index = 0;
    s_packet->pts = s_packet->dts = av_rescale_q(s_pts, (AVRational){ 1, RATE }, s_mux->streams[0]->time_base);
    s_packet->duration = av_rescale_q((int64_t)s_period, (AVRational){ 1, RATE }, s_mux->streams[0]->time_base);
    s_pts += (int64_t)s_period;
    if (av_write_frame(s_mux, s_packet) < 0) return -1;
    s_in_fragment += (int)s_period;
    return s_in_fragment >= FRAGMENT_FRAMES ? flush_fragment() : 0;
}
int airtizen_bitstream_stream(unsigned *generation, unsigned long long *start, unsigned long long *latest, char *codec, size_t codec_size) {
    int ok;
    pthread_mutex_lock(&g_stream_lock);
    ok = g_init != NULL && g_latest > 0;
    *generation = g_generation; *latest = g_latest; *start = g_latest > PARTS - 1 ? g_latest - (PARTS - 1) : 1;
    snprintf(codec, codec_size, "%s", g_mime);
    pthread_mutex_unlock(&g_stream_lock);
    return ok;
}
void airtizen_bitstream_position(unsigned generation, long long position_ms) {
    pthread_mutex_lock(&g_stream_lock);
    if (generation == g_generation && position_ms >= 0) { g_play_generation = generation; g_play_frame = (unsigned long long)position_ms * RATE / 1000; g_play_at = now_us(); }
    pthread_mutex_unlock(&g_stream_lock);
}
size_t airtizen_bitstream_tap(int16_t *dry, size_t frames, int16_t *front, size_t front_max, size_t *front_frames) {
    unsigned long long at, from; uint64_t now = now_us(); size_t i, n = 0;
    *front_frames = 0;
    pthread_mutex_lock(&g_stream_lock);
    /* A report older than half a second: paused, stalled or gone. */
    if (g_play_at && g_play_generation == g_generation && now - g_play_at < 500000 && g_init) {
        at = g_play_frame + (now - g_play_at) * RATE / 1000000;
        if (at > g_written) at = g_written;
        if (at >= frames && at + HISTORY - RATE / 2 > g_written) {
            for (i = 0; i < frames; ++i) dry[i] = g_hist_dry[(at - frames + i) % HISTORY];
            from = g_tapped > at || g_tapped + front_max < at ? at - (front_max < at ? front_max : at) : g_tapped;
            for (; from < at; ++from, ++*front_frames) { front[*front_frames * 2] = g_hist_front[from % HISTORY * 2]; front[*front_frames * 2 + 1] = g_hist_front[from % HISTORY * 2 + 1]; }
            g_tapped = at; n = frames;
        }
    }
    pthread_mutex_unlock(&g_stream_lock);
    return n;
}
size_t airtizen_bitstream_copy(int init, unsigned long long seq, uint8_t **data, unsigned *generation) {
    const uint8_t *from = NULL; size_t size = 0;
    *data = NULL;
    pthread_mutex_lock(&g_stream_lock);
    *generation = g_generation;
    if (init) { from = g_init; size = g_init_size; }
    else if (seq && g_parts[seq % PARTS].seq == seq) { from = g_parts[seq % PARTS].data; size = g_parts[seq % PARTS].size; }
    if (from && size && (*data = malloc(size))) memcpy(*data, from, size); else size = 0;
    pthread_mutex_unlock(&g_stream_lock);
    return size;
}
static int open_encoder(void) {
    const AVCodec *codec = avcodec_find_encoder(s_format == DTS ? AV_CODEC_ID_DTS : s_variant == 2 ? AV_CODEC_ID_EAC3 : AV_CODEC_ID_AC3);
    AVChannelLayout five = AV_CHANNEL_LAYOUT_5POINT1, two = { AV_CHANNEL_ORDER_NATIVE, 3, { AV_CH_LAYOUT_STEREO | AV_CH_LOW_FREQUENCY }, NULL };
    if (!codec || !(s_codec = avcodec_alloc_context3(codec)) || !(s_frame = av_frame_alloc()) || !(s_packet = av_packet_alloc())) return -1;
    s_codec->sample_rate = RATE;
    /* AC-3 has 2/0 + LFE; 4.1 and DTS 2.1 use 5.1 with silent channels. */
    if (av_channel_layout_copy(&s_codec->ch_layout, s_format == AC3 && !s_four ? &two : &five) < 0) return -1;
    if (s_format == AC3) { s_codec->sample_fmt = AV_SAMPLE_FMT_FLTP; s_codec->bit_rate = 448000; }
    else { s_codec->sample_fmt = AV_SAMPLE_FMT_S32; s_codec->bit_rate = 1411200; s_codec->strict_std_compliance = FF_COMPLIANCE_EXPERIMENTAL; }
    if (avcodec_open2(s_codec, codec, NULL) < 0) return -1;
    s_period = (size_t)s_codec->frame_size;
    if (s_period != (s_format == AC3 ? 1536U : 512U)) return -1;
    s_frame->nb_samples = s_codec->frame_size; s_frame->format = s_codec->sample_fmt;
    if (av_channel_layout_copy(&s_frame->ch_layout, &s_codec->ch_layout) < 0 || av_frame_get_buffer(s_frame, 0) < 0) return -1;
    return open_mux();
}

static void restart(void) {
    int i;
    memset(s_hist, 0, sizeof(s_hist)); memset(s_dry_hist, 0, sizeof(s_dry_hist)); memset(s_delay, 0, sizeof(s_delay)); memset(s_front_line, 0, sizeof(s_front_line)); memset(s_sub_line, 0, sizeof(s_sub_line)); memset(s_bass_line, 0, sizeof(s_bass_line));
    s_in = s_out_time = 0; s_fill = 0; s_delay_pos = 0; memset(s_lfe, 0, sizeof(s_lfe)); memset(s_hp, 0, sizeof(s_hp));
    for (i = 0; i < 2; ++i) lowpass(&s_sur_lp[i], 7000, M_SQRT1_2);
    s_tuning = 0;
}
/* Delay and crossover change while playing, without restarting the encoder. */
static void tune(void) {
    int delay_us, crossover, front_us, sub_us, flags, levels[3], slope, i; unsigned tuning; double top;
    /* Linkwitz-Riley: a Butterworth filter twice, of 1st, 2nd or 4th order. */
    static const double q12[4] = { 0.5, 0.5, 0.5, 0.5 }, q24[4] = { M_SQRT1_2, M_SQRT1_2, M_SQRT1_2, M_SQRT1_2 }, q48[4] = { 0.54119610, 1.30656296, 0.54119610, 1.30656296 };
    const double *q;
    pthread_mutex_lock(&g_lock); tuning = g_tuning; delay_us = g_delay_us; crossover = g_crossover; front_us = g_front_us; sub_us = g_sub_us; flags = g_flags; memcpy(levels, g_levels, sizeof(levels)); slope = g_slope; pthread_mutex_unlock(&g_lock);
    if (tuning == s_tuning) return;
    s_tuning = tuning;
    s_front_d = (unsigned)(((long)front_us * RATE + 500000) / 1000000) + (s_format == DTS ? DTS_LFE_DELAY : 0); s_sub_d = (unsigned)(((long)sub_us * RATE + 500000) / 1000000);
    /* The rears after the fronts; the right one 3 ms after the left, so the two do not fuse into one phantom. */
    s_delay_l = s_front_d + (unsigned)(((long)delay_us * RATE + 500000) / 1000000); s_delay_r = s_delay_l + RATE * 3 / 1000;
    /* Full-scale fronts cannot go up: raising them lowers the others instead, the same balance without clipping. */
    top = levels[0] > 0 ? levels[0] : 0;
    s_front_gain = (float)pow(10, (levels[0] - top) / 200);
    s_rear_gain = (float)pow(10, (levels[1] - top) / 200) * (flags & 1 ? -1.0f : 1.0f);
    s_sub_gain = (float)pow(10, (levels[2] - top) / 200) * (flags & 2 ? -1.0f : 1.0f) * (slope == 12 ? -1.0f : 1.0f); /* 12 dB halves are in antiphase */
    if (slope != s_slope) { memset(s_lfe, 0, sizeof(s_lfe)); memset(s_hp, 0, sizeof(s_hp)); }
    s_slope = slope; s_stages = slope == 12 ? 1 : slope / 12; q = slope == 12 ? q12 : slope == 24 ? q24 : q48;
    for (i = 0; i < 4; ++i) { biquad keep = s_lfe[i]; lowpass(&s_lfe[i], crossover, q[i]); s_lfe[i].z1 = keep.z1; s_lfe[i].z2 = keep.z2; }
    for (i = 0; i < 16; ++i) { biquad *f = &s_hp[i / 4][i % 4], keep = *f; highpass(f, i >= 8 && crossover < REAR_LOWEST ? REAR_LOWEST : crossover, q[i % 4]); f->z1 = keep.z1; f->z2 = keep.z2; }
}
void airtizen_bitstream_reset(void) { close_encoder(); s_version = 0; }

static int encode(airtizen_bitstream_sink sink, void *opaque) {
    size_t n, ch, channels = (size_t)s_codec->ch_layout.nb_channels;
    int rc;
    if (av_frame_make_writable(s_frame) < 0) return -1;
    if (s_format == AC3) {
        /* Native order: FL FR (FC) LFE (SL SR); 2.1 is FL FR LFE. */
        static const int two[3] = { 0, 1, 3 };
        for (ch = 0; ch < channels; ++ch) memcpy(s_frame->data[ch], s_buf[channels == 3 ? two[ch] : ch], s_period * sizeof(float));
    } else {
        int32_t *out = (int32_t *)s_frame->data[0];
        for (n = 0; n < s_period; ++n) for (ch = 0; ch < 6; ++ch) {
            double v = s_buf[ch][n] * 2147483648.0;
            out[n * 6 + ch] = v >= 2147483647.0 ? 2147483647 : v <= -2147483648.0 ? (int32_t)-2147483647 - 1 : (int32_t)v;
        }
    }
    if (avcodec_send_frame(s_codec, s_frame) < 0) return -1;
    pthread_mutex_lock(&g_stream_lock); g_written = s_written; pthread_mutex_unlock(&g_stream_lock);
    while ((rc = avcodec_receive_packet(s_codec, s_packet)) == 0) {
        int ok = mux_packet() == 0 && sink(s_dry, s_front, s_period, opaque) == 0;
        av_packet_unref(s_packet);
        if (!ok) return -1;
    }
    return rc == AVERROR(EAGAIN) ? 0 : -1;
}

static int16_t pcm16(double v) { v = floor(v * 32768.0 + 0.5); return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }

/* The six channels of one 48 kHz stereo sample: fronts, centre (silent), LFE, rears. */
static int s_route;
void airtizen_bitstream_route(int channels) { s_route = channels; }
static void mix(float l, float r, size_t i) {
    unsigned at = s_delay_pos, delay[4] = { s_front_d, s_front_d, s_delay_l, s_delay_r }, c;
    float main[4], bass, *line[4] = { s_front_line[0], s_front_line[1], s_delay[0], s_delay[1] };
    static const int out[4] = { 0, 1, 4, 5 };
    if (s_route) { /* test signal: the chosen channels, all at its own level, through the same filters */
        for (c = 0; c < 4; ++c) main[c] = s_route & (c < 2 ? 1 << c : 4 << (c - 1)) ? l : 0.0f;
        /* With both fronts the subwoofer matches the two of them, as with music. */
        bass = s_route & 4 ? l * ((s_route & 3) == 3 ? 2.0f : 1.0f) : 0.0f;
    } else {
        main[0] = l * HEADROOM; main[1] = r * HEADROOM; bass = main[0] + main[1];
        main[2] = s_four ? 0.5f * (float)run(&s_sur_lp[0], main[0] - 0.7f * main[1]) : 0.0f;
        main[3] = s_four ? 0.5f * (float)run(&s_sur_lp[1], main[1] - 0.7f * main[0]) : 0.0f;
    }
    /* Time alignment: every channel through its own delay line (0 = straight through). */
    for (c = 0; c < (s_four ? 4U : 2U); ++c) {
        line[c][at] = (float)cascade(s_hp[c], main[c]);
        s_buf[out[c]][i] = (c < 2 ? s_front_gain : s_rear_gain) * line[c][(at + DELAY_MAX - delay[c]) % DELAY_MAX];
    }
    if (!s_four) s_buf[4][i] = s_buf[5][i] = 0;
    s_buf[2][i] = 0;
    s_bass_line[at] = (float)(cascade(s_lfe, bass) * LFE_GAIN);
    if (s_format == DTS) {
        const double a = s_slope == 12 ? DTS_LFE_A_12 : DTS_LFE_A, m = 1 + 2 * a, taps[5] = { a * a, -2 * a * m, m * m + 2 * a * a, -2 * a * m, a * a };
        double v = 0;
        for (c = 0; c < 5; ++c) v += taps[c] * s_bass_line[(at + DELAY_MAX - c * DTS_LFE_TAP) % DELAY_MAX];
        s_sub_line[at] = (float)v;
    } else s_sub_line[at] = s_bass_line[at];
    s_buf[3][i] = s_sub_gain * s_sub_line[(at + DELAY_MAX - s_sub_d) % DELAY_MAX];
    s_delay_pos = (at + 1) % DELAY_MAX;
}
#ifdef AIRTIZEN_BITSTREAM_TEST
/* Test hook: the upmix alone, 4.1, at the current tuning. */
void airtizen_bitstream_test_clear(void) { restart(); tune(); }
void airtizen_bitstream_test_mix(float l, float r, float out[6]) { int c; s_four = 1; tune(); mix(l, r, 0); for (c = 0; c < 6; ++c) out[c] = s_buf[c][0]; }
#endif

/* One 48 kHz stereo sample (processed and dry) into the upmix and encoder. */
static int put(float l, float r, float dl, float dr, airtizen_bitstream_sink sink, void *opaque) {
    size_t i = s_fill;
    mix(l, r, i);
    s_front[i * 2] = pcm16(l); s_front[i * 2 + 1] = pcm16(r);
    s_dry[i * 2] = pcm16(dl); s_dry[i * 2 + 1] = pcm16(dr);
    /* Published per encoded frame (g_written), so readers never see a half-written one. */
    g_hist_dry[s_written % HISTORY] = pcm16(0.5 * (dl + dr));
    g_hist_front[s_written % HISTORY * 2] = s_front[i * 2]; g_hist_front[s_written % HISTORY * 2 + 1] = s_front[i * 2 + 1];
    ++s_written;
    if (++s_fill < s_period) return 0;
    s_fill = 0;
    return encode(sink, opaque);
}

int airtizen_bitstream_process(const int16_t *pcm, const int16_t *dry, size_t frames, unsigned channels, unsigned rate, airtizen_bitstream_sink sink, void *opaque) {
    unsigned version; size_t n, c;
    if (!pcm || !dry || !sink || (channels != 1 && channels != 2) || (rate != 44100 && rate != RATE)) return -1;
    pthread_mutex_lock(&g_lock);
    version = g_version;
    if (version != s_version || rate != s_rate) { s_format = g_format; s_four = g_four; s_variant = g_variant; }
    pthread_mutex_unlock(&g_lock);
    if (version != s_version || rate != s_rate || !s_codec) {
        close_encoder(); s_version = version; s_rate = rate; restart();
        if (s_format == PCM) return -1;
        if (open_encoder()) { close_encoder(); return -1; }
        if (!s_kernel_ready) kernel();
    }
    tune();
    for (n = 0; n < frames; ++n) {
        float x[2], d[2];
        for (c = 0; c < 2; ++c) { size_t from = n * channels + (channels == 2 ? c : 0); x[c] = pcm[from] / 32768.0f; d[c] = dry[from] / 32768.0f; }
        if (rate == RATE) { if (put(x[0], x[1], d[0], d[1], sink, opaque)) return -1; continue; }
        for (c = 0; c < 2; ++c) { s_hist[c][s_in % TAPS] = x[c]; s_dry_hist[c][s_in % TAPS] = d[c]; }
        /* Output m sits at input time m*147/160; it needs input up to floor+TAPS/2. */
        while (s_out_time / UP + TAPS / 2 == s_in) {
            const float *h = s_kernel[s_out_time % UP];
            float y[2] = { 0, 0 }; size_t k;
            for (k = 0; k < TAPS; ++k) { size_t at = (size_t)((s_in - k) % TAPS); y[0] += h[k] * s_hist[0][at]; y[1] += h[k] * s_hist[1][at]; }
            {
                size_t at = (size_t)((s_in - TAPS / 2) % TAPS); /* the visualizer's copy: nearest sample */
                if (put(y[0], y[1], s_dry_hist[0][at], s_dry_hist[1][at], sink, opaque)) return -1;
            }
            s_out_time += DOWN;
        }
        ++s_in;
    }
    return 0;
}
