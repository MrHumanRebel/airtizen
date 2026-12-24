/* Exercise real AirTizen callbacks with deterministic donor/audio boundaries. */
#include "airtizen_core.h"
#include "airtizen_json.h"
#include "raop.h"
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include "airtizen_bitstream.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static raop_callbacks_t callbacks;
static int16_t received[16384];
static size_t received_bytes;
static int open_result, open_rate;
raop_t *raop_init(int clients, raop_callbacks_t *cb) { (void)clients; callbacks=*cb; return (raop_t *)1; }
void raop_get_public_key(raop_t *r, unsigned char key[32]) { (void)r; memset(key, 1, 32); }
int airtizen_mdns_set_public_key(const unsigned char key[32]) { assert(key[0] == 1); return 0; }
int airtizen_mdns_send_query(const unsigned char *packet, size_t size) { (void)packet;(void)size;return -1; }
void raop_set_log_level(raop_t *r,int l) { (void)r;(void)l; }
void raop_set_log_callback(raop_t *r,raop_log_callback_t cb,void *cls) { (void)r;(void)cb;(void)cls; }
int raop_start(raop_t *r,unsigned short *p) { (void)r;(void)p;return 1; }
void raop_stop(raop_t *r) { (void)r; }
void raop_destroy(raop_t *r) { (void)r; }
int airtizen_audio_open(int rate,int channels,int bits) { (void)channels;(void)bits;open_rate=rate;return open_result; }
int airtizen_audio_write(const void *data,const void *dry,size_t bytes) {
    (void)dry;
    size_t n=bytes>4?4:bytes; /* Real callback must handle partial device writes. */
    assert(received_bytes+n<=sizeof(received));
    memcpy((unsigned char *)received+received_bytes,data,n); received_bytes+=n; return (int)n;
}
static int closes;
void airtizen_audio_close(void) { ++closes; }
unsigned long airtizen_audio_underruns(void) { return 0; }
void airtizen_audio_meter(const int16_t *stereo, size_t frames) { (void)stereo; (void)frames; }
unsigned long raop_buffer_lost_packets;
int main(void) {
    char quoted[128], small[3], logs[10000];
    airtizen_core_state state;
    int16_t pcm[]={12000,-12000,32767,-32768};
    pcm_data_struct audio={0};
    h264_decode_struct video={0};
    assert(airtizen_json_quote(quoted,sizeof(quoted),"\"\\\n\001")>0);
    assert(strcmp(quoted,"\"\\\"\\\\\\u000a\\u0001\"")==0);
    assert(airtizen_json_quote(small,sizeof(small),"x")==-1);
    assert(airtizen_json_quote(quoted,sizeof(quoted),"\xff")==8);
    assert(strcmp(quoted,"\"\\ufffd\"")==0);
    assert(airtizen_json_quote(quoted,sizeof(quoted),"Árvíz")>0);
    assert(strcmp(quoted,"\"Árvíz\"")==0);
    assert(airtizen_core_start("Test")==0);
    callbacks.audio_format(NULL,2);
    airtizen_core_snapshot(&state);assert(strcmp(state.codec,"ALAC")==0);
    callbacks.connected(NULL,"Phone \"test\"",NULL);
    airtizen_core_snapshot(&state); assert(state.connected);
    callbacks.audio_set_volume(NULL,NULL,-6.0206f,NULL,NULL);
    audio.data=(unsigned short *)pcm; audio.data_len=sizeof(pcm);
    audio.sample_rate=44100; audio.channels=2; audio.bits_per_sample=16;
    callbacks.audio_process(NULL,&audio,"Phone",NULL);
    assert(received_bytes==sizeof(pcm));
    assert(abs(received[0]-6000)<=1 && abs(received[1]+6000)<=1);
    airtizen_core_snapshot(&state);
    assert(state.audio_bytes==sizeof(pcm) && state.sample_rate==44100);
    assert(strcmp(state.audio,"host_stub")==0);
    received_bytes=0;
    callbacks.audio_set_volume(NULL,NULL,-144,NULL,NULL);
    callbacks.audio_process(NULL,&audio,"Phone",NULL);
    assert(received[0]==0 && received[1]==0);
    callbacks.audio_set_volume(NULL,NULL,NAN,NULL,NULL);
    received_bytes=0; callbacks.audio_process(NULL,&audio,"Phone",NULL);
    assert(received[0]==0);
    {
        /* Fade: the last 2 s before the track's end fade out, the first 1 s after a FLUSH fades in;
         * Gapless and Off leave the samples alone. */
        static int16_t loud[1000 * 2]; int i, mode;
        callbacks.audio_set_volume(NULL,NULL,0,NULL,NULL);
        for (i = 0; i < 2000; ++i) loud[i] = 10000;
        audio.data=(unsigned short *)loud; audio.data_len=sizeof(loud);
        callbacks.audio_set_progress(NULL,NULL,1000,1000,1000 + 44100 * 60,"Phone",NULL); /* a 60 s track */
        for (mode = 0; mode < 3; ++mode) {
            airtizen_core_set_transition(mode);
            audio.pts = 1000 + 44100 * 59; received_bytes=0; /* 1 s before the end: half-way down */
            callbacks.audio_process(NULL,&audio,"Phone",NULL);
            assert(received_bytes==sizeof(loud));
            if (mode == AIRTIZEN_TRANSITION_FADE) assert(abs(received[0] - 5000) < 10 && received[1998] < received[0]);
            else assert(received[0] == 10000 && received[1998] == 10000);
            audio.pts = 1000 + 44100 * 30; received_bytes=0; /* mid-track: untouched */
            callbacks.audio_process(NULL,&audio,"Phone",NULL); assert(received[0] == 10000);
        }
        callbacks.audio_flush(NULL,NULL,"Phone",NULL); /* a skip: the next track fades in */
        callbacks.audio_set_progress(NULL,NULL,900000,900000,900000 + 44100 * 200,"Phone",NULL);
        audio.pts = 900000; received_bytes=0;
        callbacks.audio_process(NULL,&audio,"Phone",NULL);
        assert(received[0] == 0 && received[1998] > 0 && received[1998] < 100);
        for (i = 0; i < 44; ++i) { audio.pts += 1000; received_bytes=0; callbacks.audio_process(NULL,&audio,"Phone",NULL); }
        received_bytes=0; audio.pts += 1000; callbacks.audio_process(NULL,&audio,"Phone",NULL); /* past 1 s */
        assert(received[0] == 10000);
        airtizen_core_set_transition(AIRTIZEN_TRANSITION_OFF); audio.pts = 0;
        audio.data=(unsigned short *)pcm; audio.data_len=sizeof(pcm);
    }
    {
        /* Music as AC-3: the PCM output closes, the stream fills with fragments. */
        static int16_t music[2048 * 2]; int i;
        callbacks.audio_set_volume(NULL,NULL,0,NULL,NULL);
        for (i = 0; i < 2048 * 2; ++i) music[i] = (int16_t)(i * 37);
        assert(!airtizen_bitstream_set("ac3-2.1"));
        audio.data=(unsigned short *)music; audio.data_len=sizeof(music); received_bytes=0; open_rate=0; closes=0;
        for (i = 0; i < 10; ++i) callbacks.audio_process(NULL,&audio,"Phone",NULL); /* 0.46 s */
        assert(open_rate==0 && received_bytes==0 && closes==1);
        { unsigned g; unsigned long long first, last; char codec[8];
          assert(airtizen_bitstream_stream(&g,&first,&last,codec,sizeof(codec)) && last==1 && !strcmp(codec,"ac3")); }
        airtizen_core_snapshot(&state);assert(state.bitstream);
        /* A FLUSH (a track change, a skip): off, the output and the Dolby stream restart;
         * Gapless, both keep going. */
        { unsigned g, g2; unsigned long long first, last; char codec[8];
          assert(airtizen_bitstream_stream(&g,&first,&last,codec,sizeof(codec)));
          airtizen_core_set_transition(AIRTIZEN_TRANSITION_GAPLESS); assert(airtizen_core_transition() == AIRTIZEN_TRANSITION_GAPLESS); closes=0;
          callbacks.audio_flush(NULL,NULL,"Phone",NULL);
          assert(closes==0 && airtizen_bitstream_stream(&g2,&first,&last,codec,sizeof(codec)) && g2==g);
          airtizen_core_set_transition(AIRTIZEN_TRANSITION_OFF);
          callbacks.audio_flush(NULL,NULL,"Phone",NULL);
          assert(closes==1 && !airtizen_bitstream_stream(&g2,&first,&last,codec,sizeof(codec)));
          for (i = 0; i < 10; ++i) callbacks.audio_process(NULL,&audio,"Phone",NULL); }
        /* Mirroring audio (AAC-ELD) stays PCM at its own rate. */
        callbacks.audio_format(NULL,8); received_bytes=0;
        callbacks.audio_process(NULL,&audio,"Phone",NULL);
        assert(open_rate==44100 && received_bytes==sizeof(music) && received[5]==5*37);
        airtizen_core_snapshot(&state);assert(!state.bitstream);
        assert(!airtizen_bitstream_set("pcm")); callbacks.audio_format(NULL,2);
        audio.data=(unsigned short *)pcm; audio.data_len=sizeof(pcm);
    }
    video.data=(unsigned char *)pcm;video.data_len=sizeof(pcm);video.frame_type=1;
    callbacks.video_process(NULL,&video,"Phone",NULL);
    airtizen_core_snapshot(&state);assert(state.video_frames==1);
    assert(strcmp(state.last_error,"invalid_video_stream")==0);
    open_result=-1;callbacks.audio_process(NULL,&audio,"Phone",NULL);
    airtizen_core_snapshot(&state);assert(strcmp(state.last_error,"audio_open_failed")==0);
    open_result=0; audio.data_len=3;callbacks.audio_process(NULL,&audio,"Phone",NULL);
    airtizen_core_snapshot(&state);assert(strcmp(state.last_error,"invalid_pcm_format")==0);
    /* Developer mode off (the default): nothing is logged. */
    airtizen_core_logs_json(logs,sizeof(logs));assert(!strstr(logs,"audio_open_failed"));
    airtizen_core_set_logging(1);open_result=-1;audio.data_len=4;callbacks.audio_process(NULL,&audio,"Phone",NULL);open_result=0;
    airtizen_core_logs_json(logs,sizeof(logs));assert(strstr(logs,"audio_open_failed"));
    airtizen_core_set_logging(0);airtizen_core_logs_json(logs,sizeof(logs));assert(!strstr(logs,"audio_open_failed"));
    airtizen_core_stop();airtizen_core_snapshot(&state);assert(!state.running && !state.connected);
    puts("Core callbacks, partial writes, gain, mute, errors, JSON and logs passed");
    return 0;
}
