/* Low-latency SPS rewrite: decoded pictures stay identical, reordering is 0. */
#include "airtizen_h264.h"
#include <libavcodec/avcodec.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t *load(size_t *size) {
    char path[1024]; FILE *file; uint8_t *raw;
    snprintf(path, sizeof(path), "%s/mirror-320x180.h264", AIRTIZEN_FIXTURE_DIR);
    file = fopen(path, "rb"); assert(file);
    fseek(file, 0, SEEK_END); *size = (size_t)ftell(file); rewind(file);
    raw = malloc(*size); assert(raw && fread(raw, 1, *size, file) == *size); fclose(file);
    return raw;
}
/* Returns a copy of the Annex-B stream with the SPS NAL replaced. */
static uint8_t *replace_sps(const uint8_t *raw, size_t size, const uint8_t *sps, size_t sps_size, size_t *out_size) {
    uint8_t *out = malloc(size + 256); size_t i = 0, used = 0;
    assert(out);
    while (i < size) {
        size_t start, end;
        if (i + 3 < size && !raw[i] && !raw[i + 1] && raw[i + 2] == 1) start = i + 3;
        else if (i + 4 < size && !raw[i] && !raw[i + 1] && !raw[i + 2] && raw[i + 3] == 1) start = i + 4;
        else { out[used++] = raw[i++]; continue; }
        memcpy(out + used, raw + i, start - i); used += start - i;
        for (end = start; end + 3 <= size && !(!raw[end] && !raw[end + 1] && (raw[end + 2] == 1 || (end + 3 < size && !raw[end + 2] && raw[end + 3] == 1))); ++end) {}
        if (end + 3 > size) end = size;
        if ((raw[start] & 31) == 7) { memcpy(out + used, sps, sps_size); used += sps_size; }
        else { memcpy(out + used, raw + start, end - start); used += end - start; }
        i = end;
    }
    *out_size = used; return out;
}
static const uint8_t *find_sps(const uint8_t *raw, size_t size, size_t *length) {
    size_t i, start = 0;
    for (i = 0; i + 4 < size; ++i) if (!raw[i] && !raw[i + 1] && raw[i + 2] == 1 && (raw[i + 3] & 31) == 7) { start = i + 3; break; }
    assert(start);
    for (i = start; i + 3 < size && !(!raw[i] && !raw[i + 1] && (raw[i + 2] == 1 || !raw[i + 2])); ++i) {}
    *length = i - start; return raw + start;
}
static enum AVColorRange decoded_range;
static unsigned decode(const uint8_t *stream, size_t size, uint32_t *checksum, int *reorder) {
    const AVCodec *h264 = avcodec_find_decoder(AV_CODEC_ID_H264);
    AVCodecContext *ctx = avcodec_alloc_context3(h264);
    AVCodecParserContext *parser = av_parser_init(AV_CODEC_ID_H264);
    AVPacket *packet = av_packet_alloc(); AVFrame *frame = av_frame_alloc();
    uint8_t *padded = av_mallocz(size + AV_INPUT_BUFFER_PADDING_SIZE);
    size_t left = size; const uint8_t *cursor = padded; unsigned frames = 0; int y, x, flush = 0;
    assert(h264 && ctx && parser && packet && frame && padded);
    memcpy(padded, stream, size);
    assert(avcodec_open2(ctx, h264, NULL) == 0);
    *checksum = 2166136261u;
#define DRAIN() while (avcodec_receive_frame(ctx, frame) == 0) { \
        for (y = 0; y < frame->height; ++y) for (x = 0; x < frame->width; ++x) \
            *checksum = (*checksum ^ frame->data[0][y * frame->linesize[0] + x]) * 16777619u; \
        ++frames; }
    (void)flush;
    while (left) {
        uint8_t *data = NULL; int data_size = 0, used, rc;
        used = av_parser_parse2(parser, ctx, &data, &data_size, cursor, (int)left, AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
        assert(used >= 0); cursor += used; left -= (size_t)used;
        if (!data_size) continue;
        packet->data = data; packet->size = data_size;
        while ((rc = avcodec_send_packet(ctx, packet)) == AVERROR(EAGAIN)) DRAIN();
        assert(rc == 0); DRAIN();
    }
    {
        uint8_t *data = NULL; int data_size = 0;
        av_parser_parse2(parser, ctx, &data, &data_size, NULL, 0, AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
        if (data_size) { packet->data = data; packet->size = data_size; assert(avcodec_send_packet(ctx, packet) == 0); DRAIN(); }
    }
    avcodec_send_packet(ctx, NULL); DRAIN();
    *reorder = ctx->has_b_frames; decoded_range = ctx->color_range;
    av_frame_free(&frame); av_packet_free(&packet); av_parser_close(parser); avcodec_free_context(&ctx); av_free(padded);
    return frames;
}

/* Test-only: the fixture SPS with its VUI removed (baseline profile syntax). */
typedef struct { const uint8_t *d; size_t pos; } reader;
static unsigned bit(reader *r) { unsigned v = (r->d[r->pos >> 3] >> (7 - (r->pos & 7))) & 1; ++r->pos; return v; }
static unsigned ue(reader *r) { unsigned z = 0, v = 0; while (!bit(r)) ++z; while (z--) v = (v << 1) | bit(r); return v; }
static size_t strip_vui(const uint8_t *sps, size_t size, uint8_t *out) {
    uint8_t rbsp[128], packed[128]; size_t n = 0, i, z = 0, bits, used = 1; reader r;
    for (i = 1; i < size; ++i) { if (z >= 2 && sps[i] == 3) { z = 0; continue; } z = sps[i] ? 0 : z + 1; rbsp[n++] = sps[i]; }
    assert(rbsp[0] == 66);
    r.d = rbsp; r.pos = 24; ue(&r); ue(&r);
    if (ue(&r) == 0) ue(&r);
    ue(&r); bit(&r); ue(&r); ue(&r); if (!bit(&r)) bit(&r); bit(&r);
    if (bit(&r)) { ue(&r); ue(&r); ue(&r); ue(&r); }
    assert(bit(&r) == 1); /* fixture has a VUI */
    bits = r.pos - 1;
    memset(packed, 0, sizeof(packed)); memcpy(packed, rbsp, (bits + 7) / 8);
    if (bits & 7) packed[bits >> 3] &= (uint8_t)(0xff << (8 - (bits & 7)));
    /* vui_parameters_present_flag = 0, then rbsp_stop_one_bit */
    packed[(bits + 1) >> 3] |= (uint8_t)(0x80 >> ((bits + 1) & 7));
    n = (bits + 2 + 7) / 8;
    out[0] = sps[0]; z = 0;
    for (i = 0; i < n; ++i) { if (z >= 2 && packed[i] <= 3) { out[used++] = 3; z = 0; } out[used++] = packed[i]; z = packed[i] ? 0 : z + 1; }
    return used;
}

/* Test-only: the bare SPS as an iPhone sends it, with a VUI declaring full range. */
static size_t add_full_range(const uint8_t *sps, size_t size, uint8_t *out) {
    static const char vui[] = "1" "0" "0" "1" "101" "1" "0" "0" "0" "0" "0" "0" "0" "1"; /* ... and the stop bit */
    size_t i, end = size * 8 - 1, pos;
    for (i = 0; i + 2 < size; ++i) assert(sps[i] || sps[i + 1] || sps[i + 2] > 3); /* nothing escaped */
    while (!((sps[end >> 3] >> (7 - (end & 7))) & 1)) --end; /* the stop bit; before it, vui_parameters_present_flag = 0 */
    memcpy(out, sps, size); memset(out + size, 0, 4); pos = end - 1;
    for (i = 0; vui[i]; ++i, ++pos) { out[pos >> 3] &= (uint8_t)~(0x80 >> (pos & 7)); if (vui[i] == '1') out[pos >> 3] |= (uint8_t)(0x80 >> (pos & 7)); }
    return (pos + 7) / 8;
}

int main(void) {
    size_t size, sps_size, rewritten, again, stream_size, i, n;
    uint8_t *raw = load(&size), out[600], twice[600], *stream;
    const uint8_t *sps = find_sps(raw, size, &sps_size);
    uint32_t original_sum, rewritten_sum; int original_reorder, rewritten_reorder;
    unsigned original_frames, rewritten_frames;

    uint8_t bare[128]; size_t bare_size;
    /* The x264 fixture already declares zero reordering: re-emitted unchanged. */
    rewritten = airtizen_h264_sps_low_latency(sps, sps_size, out, sizeof(out));
    assert(rewritten == sps_size && !memcmp(out, sps, sps_size));
    /* A sender SPS without VUI gains the restriction. */
    bare_size = strip_vui(sps, sps_size, bare);
    assert(bare_size < sps_size);
    {
        uint32_t bare_sum; int bare_reorder; size_t bare_stream_size;
        uint8_t *bare_stream = replace_sps(raw, size, bare, bare_size, &bare_stream_size);
        assert(decode(bare_stream, bare_stream_size, &bare_sum, &bare_reorder) == 30);
        printf("bare SPS decoder reorder delay %d\n", bare_reorder);
        free(bare_stream);
    }
    rewritten = airtizen_h264_sps_low_latency(bare, bare_size, out, sizeof(out));
    assert(rewritten > bare_size && out[0] == sps[0]);
    /* Idempotent: an SPS that already declares the restriction is re-emitted unchanged. */
    again = airtizen_h264_sps_low_latency(out, rewritten, twice, sizeof(twice));
    assert(again == rewritten && !memcmp(out, twice, rewritten));

    stream = replace_sps(raw, size, out, rewritten, &stream_size);
    original_frames = decode(raw, size, &original_sum, &original_reorder);
    rewritten_frames = decode(stream, stream_size, &rewritten_sum, &rewritten_reorder);
    printf("frames %u/%u checksum %08x/%08x reorder %d/%d\n", original_frames, rewritten_frames,
        original_sum, rewritten_sum, original_reorder, rewritten_reorder);
    assert(original_frames == 30 && rewritten_frames == original_frames);
    assert(original_sum == rewritten_sum);
    assert(rewritten_reorder == 0);

    /* Full range is kept for hardware decoders, and declared limited for the
     * software decoder of Tizen 2.4; the coded pictures do not change. */
    {
        uint8_t full[160], *full_stream; size_t full_size = add_full_range(bare, bare_size, full), used; int software;
        for (software = 0; software < 2; ++software) {
            uint32_t sum; int reorder;
            airtizen_software_video_set(software); assert(airtizen_software_video() == software);
            used = airtizen_h264_sps_low_latency(full, full_size, twice, sizeof(twice)); assert(used);
            full_stream = replace_sps(raw, size, twice, used, &stream_size);
            assert(decode(full_stream, stream_size, &sum, &reorder) == 30 && sum == original_sum && reorder == 0);
            assert(decoded_range == (software ? AVCOL_RANGE_MPEG : AVCOL_RANGE_JPEG));
            free(full_stream);
        }
        airtizen_software_video_set(0);
        assert(airtizen_software_video_fps("iPhone14,2") == 24 && airtizen_software_video_fps("iPad13,4") == 24);
        assert(airtizen_software_video_fps("MacBookPro18,3") == 15 && airtizen_software_video_fps(NULL) == 15);
    }

    /* avcC to Annex-B conversion applies the rewrite to the SPS only, and
     * round-tripping back to avcC preserves dimensions and profile for ESPlayer. */
    {
        uint8_t avcc[256], annexb[512], avcc2[512]; size_t pps_size, avcc2_size; const uint8_t *pps = NULL;
        unsigned prof = 0, w = 0, h = 0;
        for (i = 0; i + 4 < size; ++i) if (!raw[i] && !raw[i + 1] && raw[i + 2] == 1 && (raw[i + 3] & 31) == 8) { pps = raw + i + 3; break; }
        assert(pps);
        for (pps_size = 1; pps + pps_size + 3 < raw + size && !(!pps[pps_size] && !pps[pps_size + 1]); ++pps_size) {}
        avcc[0] = 1; avcc[1] = sps[1]; avcc[2] = sps[2]; avcc[3] = sps[3]; avcc[4] = 0xff; avcc[5] = 0xe1;
        avcc[6] = 0; avcc[7] = (uint8_t)bare_size; memcpy(avcc + 8, bare, bare_size); n = 8 + bare_size;
        avcc[n++] = 1; avcc[n++] = 0; avcc[n++] = (uint8_t)pps_size; memcpy(avcc + n, pps, pps_size); n += pps_size;
        i = airtizen_h264_config(avcc, n, annexb, sizeof(annexb));
        assert(i == 4 + rewritten + 4 + pps_size);
        assert(!memcmp(annexb + 4, out, rewritten) && !memcmp(annexb + 8 + rewritten, pps, pps_size));
        avcc2_size = airtizen_h264_config_avcc(annexb, i, avcc2, sizeof(avcc2), &prof, &w, &h);
        assert(avcc2_size > 11 && prof == 66 && w == 320 && h == 180);
        assert(avcc2[0] == 1 && avcc2[4] == 0xff && avcc2[5] == 0xe1);
        /* High-profile 1920x1080 SPS (coded 1920x1088, bottom crop 4 -> 1080). */
        {
            static const uint8_t sps1080[] = {
                0x67, 0x64, 0x00, 0x28, 0xac, 0xd9, 0x40, 0x78,
                0x02, 0x27, 0xe5, 0xc0, 0x44, 0x00, 0x00, 0x03,
                0x00, 0x04, 0x00, 0x00, 0x03, 0x00, 0xf0, 0x3c,
                0x60, 0xc6, 0x58
            };
            unsigned p1080 = 0, w1080 = 0, h1080 = 0;
            assert(airtizen_h264_sps_info(sps1080, sizeof(sps1080), &p1080, &w1080, &h1080) == 0);
            assert(p1080 == 100 && w1080 == 1920 && h1080 == 1080);
        }
        /* Annex-B access unit -> AVCC conversion detects IDR and round-trips via airtizen_h264_frame. */
        {
            uint8_t frame_in[18] = {0,0,0,1,0x65,0x88,0x84, 0,0,1,0x06,0x05,0x01};
            uint8_t frame_avcc[32]; int key = 0;
            size_t flen = airtizen_h264_annexb_to_avcc(frame_in, 13, frame_avcc, sizeof(frame_avcc), &key);
            assert(flen == 4 + 3 + 4 + 3 && key == 1);
            assert(airtizen_h264_frame(frame_avcc, flen) == 0);
            assert(!memcmp(frame_avcc, "\0\0\0\1\x65\x88\x84\0\0\0\1\x06\x05\x01", 14));
        }
    }

    /* Truncated or random input never crashes and is rejected or bounded. */
    for (n = 0; n < sps_size; ++n) {
        (void)airtizen_h264_sps_low_latency(sps, n, out, sizeof(out));
        (void)airtizen_h264_sps_info(sps, n, NULL, NULL, NULL);
    }
    srand(7);
    for (n = 0; n < 20000; ++n) {
        uint8_t junk[64]; size_t len = 4 + (size_t)rand() % 60;
        for (i = 0; i < len; ++i) junk[i] = (uint8_t)rand();
        junk[0] = 0x67;
        rewritten = airtizen_h264_sps_low_latency(junk, len, out, sizeof(out));
        assert(rewritten <= sizeof(out));
        (void)airtizen_h264_sps_info(junk, len, NULL, NULL, NULL);
    }
    free(stream); free(raw);
    puts("low-latency SPS ok");
    return 0;
}
