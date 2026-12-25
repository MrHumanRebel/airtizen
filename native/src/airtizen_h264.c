#include "airtizen_h264.h"
#include <string.h>

static int software_video;
void airtizen_software_video_set(int enabled) { software_video = enabled != 0; }
int airtizen_software_video(void) { return software_video; }
/* Measured on a 2016 TV: 13-23 fps at 1920x1080. A phone held upright sends far
 * smaller pictures. A Mac keeps to the rate it was given, so the TV can follow. */
unsigned airtizen_software_video_fps(const char *model) { return model && !strncmp(model, "iP", 2) ? 24 : 15; }

/* ---- Low-latency SPS rewrite ------------------------------------------------
 * Without VUI bitstream_restriction a decoder must assume max_num_reorder_frames
 * equals the whole DPB and may hold several decoded pictures before output.
 * AirPlay mirroring sends no B-frames, so declare zero reordering. Every other
 * syntax element is copied bit-for-bit. */
typedef struct { const uint8_t *data; size_t bits, pos; int error; } bit_reader;
typedef struct { uint8_t *data; size_t capacity, pos; int error; } bit_writer;
static unsigned rbit(bit_reader *r) {
    unsigned v;
    if (r->pos >= r->bits) { r->error = 1; return 0; }
    v = (r->data[r->pos >> 3] >> (7 - (r->pos & 7))) & 1; ++r->pos; return v;
}
static void wbit(bit_writer *w, unsigned v) {
    if ((w->pos >> 3) >= w->capacity) { w->error = 1; return; }
    if (!(w->pos & 7)) w->data[w->pos >> 3] = 0;
    if (v) w->data[w->pos >> 3] |= (uint8_t)(0x80 >> (w->pos & 7));
    ++w->pos;
}
static uint32_t rbits(bit_reader *r, bit_writer *w, unsigned n) {
    uint32_t v = 0; unsigned b;
    while (n--) { b = rbit(r); if (w) wbit(w, b); v = (v << 1) | b; }
    return v;
}
static uint32_t rue(bit_reader *r, bit_writer *w) {
    unsigned zeros = 0; uint32_t v;
    while (!r->error && !rbits(r, w, 1)) if (++zeros > 31) { r->error = 1; return 0; }
    v = zeros ? rbits(r, w, zeros) : 0;
    return (uint32_t)((1ULL << zeros) - 1 + v);
}
static void wue(bit_writer *w, uint32_t v) {
    uint64_t x = (uint64_t)v + 1; int n = 0, i;
    while ((x >> n) > 1) ++n;
    for (i = 0; i < n; ++i) wbit(w, 0);
    for (i = n; i >= 0; --i) wbit(w, (unsigned)((x >> i) & 1));
}
static void scaling_list(bit_reader *r, bit_writer *w, int size) {
    int last = 8, next = 8, j;
    for (j = 0; j < size && !r->error; ++j) {
        if (next) { uint32_t code = rue(r, w); int32_t delta = (code & 1) ? (int32_t)((code + 1) / 2) : -(int32_t)(code / 2); next = (last + delta + 256) % 256; }
        last = next ? next : last;
    }
}
static void hrd(bit_reader *r, bit_writer *w) {
    uint32_t count = rue(r, w), i;
    if (count > 31) { r->error = 1; return; }
    rbits(r, w, 8);
    for (i = 0; i <= count && !r->error; ++i) { rue(r, w); rue(r, w); rbits(r, w, 1); }
    rbits(r, w, 20);
}
size_t airtizen_h264_sps_low_latency(const uint8_t *nal, size_t size, uint8_t *out, size_t capacity) {
    uint8_t rbsp[512], packed[600];
    size_t length = 0, i, used, zeros;
    bit_reader r; bit_writer w;
    uint32_t profile, refs, chroma = 1, vui, restriction, mv = 1, bytes_denom = 2, bits_denom = 1, mv_h = 16, mv_v = 16;
    if (!nal || !out || size < 4 || size > sizeof(rbsp) || (nal[0] & 31) != 7) return 0;
    for (i = 1, zeros = 0; i < size; ++i) { /* strip emulation prevention */
        if (zeros >= 2 && nal[i] == 3) { zeros = 0; continue; }
        zeros = nal[i] ? 0 : zeros + 1; rbsp[length++] = nal[i];
    }
    r.data = rbsp; r.bits = length * 8; r.pos = 0; r.error = 0;
    w.data = packed; w.capacity = sizeof(packed); w.pos = 0; w.error = 0;
    profile = rbits(&r, &w, 8); rbits(&r, &w, 16); rue(&r, &w);
    if (profile == 100 || profile == 110 || profile == 122 || profile == 244 || profile == 44 || profile == 83 ||
        profile == 86 || profile == 118 || profile == 128 || profile == 138 || profile == 139 || profile == 134 || profile == 135) {
        chroma = rue(&r, &w); if (chroma == 3) rbits(&r, &w, 1);
        rue(&r, &w); rue(&r, &w); rbits(&r, &w, 1);
        if (rbits(&r, &w, 1)) for (i = 0; i < (chroma == 3 ? 12U : 8U); ++i) if (rbits(&r, &w, 1)) scaling_list(&r, &w, i < 6 ? 16 : 64);
    }
    rue(&r, &w);
    switch (rue(&r, &w)) {
    case 0: rue(&r, &w); break;
    case 1: { uint32_t cycle; rbits(&r, &w, 1); rue(&r, &w); rue(&r, &w); cycle = rue(&r, &w);
        if (cycle > 255) return 0; for (i = 0; i < cycle; ++i) rue(&r, &w); break; }
    case 2: break;
    default: return 0;
    }
    refs = rue(&r, &w); rbits(&r, &w, 1); rue(&r, &w); rue(&r, &w);
    if (!rbits(&r, &w, 1)) rbits(&r, &w, 1);
    rbits(&r, &w, 1);
    if (rbits(&r, &w, 1)) { rue(&r, &w); rue(&r, &w); rue(&r, &w); rue(&r, &w); }
    vui = rbits(&r, NULL, 1); wbit(&w, 1);
    if (vui) {
        uint32_t nal_hrd, vcl_hrd;
        if (rbits(&r, &w, 1) && rbits(&r, &w, 8) == 255) rbits(&r, &w, 32);
        if (rbits(&r, &w, 1)) rbits(&r, &w, 1);
        if (rbits(&r, &w, 1)) {
            /* video_format, then video_full_range_flag: iPhones send full range,
             * which the software decoder refuses (PP_ERROR -15). Declared as
             * limited range the picture is only a little more contrasty. */
            unsigned full_range;
            rbits(&r, &w, 3); full_range = rbits(&r, NULL, 1); wbit(&w, software_video ? 0 : full_range);
            if (rbits(&r, &w, 1)) rbits(&r, &w, 24);
        }
        if (rbits(&r, &w, 1)) { rue(&r, &w); rue(&r, &w); }
        if (rbits(&r, &w, 1)) { rbits(&r, &w, 32); rbits(&r, &w, 32); rbits(&r, &w, 1); }
        nal_hrd = rbits(&r, &w, 1); if (nal_hrd) hrd(&r, &w);
        vcl_hrd = rbits(&r, &w, 1); if (vcl_hrd) hrd(&r, &w);
        if (nal_hrd || vcl_hrd) rbits(&r, &w, 1);
        rbits(&r, &w, 1);
        restriction = rbits(&r, NULL, 1);
        if (restriction) {
            mv = rbits(&r, NULL, 1); bytes_denom = rue(&r, NULL); bits_denom = rue(&r, NULL);
            mv_h = rue(&r, NULL); mv_v = rue(&r, NULL); rue(&r, NULL); rue(&r, NULL);
        }
    } else {
        for (i = 0; i < 8; ++i) wbit(&w, 0); /* no aspect/overscan/signal/chroma/timing/hrd/pic_struct */
    }
    if (r.error || refs > 16) return 0;
    wbit(&w, 1); wbit(&w, mv); wue(&w, bytes_denom); wue(&w, bits_denom); wue(&w, mv_h); wue(&w, mv_v);
    wue(&w, 0); wue(&w, refs ? refs : 1);
    wbit(&w, 1); while (w.pos & 7) wbit(&w, 0); /* rbsp_trailing_bits */
    if (w.error) return 0;
    if (capacity < 1) return 0;
    out[0] = nal[0]; used = 1;
    for (i = 0, zeros = 0; i < (w.pos >> 3); ++i) { /* re-insert emulation prevention */
        if (zeros >= 2 && packed[i] <= 3) { if (used >= capacity) return 0; out[used++] = 3; zeros = 0; }
        if (used >= capacity) return 0;
        out[used++] = packed[i]; zeros = packed[i] ? 0 : zeros + 1;
    }
    return used;
}
size_t airtizen_h264_config(const uint8_t *data,size_t size,uint8_t *out,size_t capacity) {
    size_t position=6,used=0;unsigned group,count,i;
    if (!data || !out || size<7 || data[0]!=1 || (data[4]&3)!=3) return 0;
    count=data[5]&31;if(!count)return 0;
    for(group=0;group<2;++group) {
        for(i=0;i<count;++i) {
            size_t length;
            if(position+2>size)return 0;
            length=((size_t)data[position]<<8)|data[position+1];position+=2;
            if(!length || length>size-position || used+4+length>capacity || (data[position]&31)!=(group?8:7))return 0;
            {
                size_t rewritten=0;
                if(used+4>capacity)return 0;
                memcpy(out+used,"\0\0\0\1",4);used+=4;
                if(!group)rewritten=airtizen_h264_sps_low_latency(data+position,length,out+used,capacity-used);
                if(rewritten)used+=rewritten;
                else {memcpy(out+used,data+position,length);used+=length;}
                position+=length;
            }
        }
        if(!group) { if(position>=size)return 0;count=data[position++];if(!count)return 0; }
    }
    return used;
}
int airtizen_h264_frame(uint8_t *data,size_t size) {
    size_t position=0;
    if(!data || size<5)return -1;
    /* Validate every length before modifying the access unit. */
    while(position<size) {
        uint32_t length;
        if(size-position<4)return -1;
        length=((uint32_t)data[position]<<24)|((uint32_t)data[position+1]<<16)|((uint32_t)data[position+2]<<8)|data[position+3];
        if(!length || length>size-position-4)return -1;
        position+=4+length;
    }
    position=0;
    while(position<size) {
        uint32_t length=((uint32_t)data[position]<<24)|((uint32_t)data[position+1]<<16)|((uint32_t)data[position+2]<<8)|data[position+3];
        memcpy(data+position,"\0\0\0\1",4);position+=4+length;
    }
    return 0;
}
