#include "audio_queue.h"
#include <math.h>
#include <string.h>
void airtizen_audio_queue_init(airtizen_audio_queue *q) {
    memset(q,0,sizeof(*q));pthread_mutex_init(&q->mutex,NULL);
}
void airtizen_audio_queue_destroy(airtizen_audio_queue *q) {pthread_mutex_destroy(&q->mutex);}
void airtizen_audio_queue_open(airtizen_audio_queue *q,unsigned channels) {
    pthread_mutex_lock(&q->mutex);q->read_frame=q->count=0;q->rendered_frames=q->underruns=0;q->starved=0;
    q->channels=channels;q->open=channels==1 || channels==2;pthread_mutex_unlock(&q->mutex);
}
void airtizen_audio_queue_close(airtizen_audio_queue *q) {
    pthread_mutex_lock(&q->mutex);q->open=0;q->count=q->read_frame=0;memset(q->tap,0,sizeof(q->tap));pthread_mutex_unlock(&q->mutex);
}
int airtizen_audio_queue_write(airtizen_audio_queue *q,const void *pcm,size_t bytes) {
    return airtizen_audio_queue_write_dry(q,pcm,pcm,bytes);
}
int airtizen_audio_queue_write_dry(airtizen_audio_queue *q,const void *pcm,const void *dry,size_t bytes) {
    const char *in=pcm;size_t frames,i;int result;
    if(!pcm || !dry)return -1;
    pthread_mutex_lock(&q->mutex);
    if(!q->open || bytes%(q->channels*2)){pthread_mutex_unlock(&q->mutex);return -1;}
    frames=bytes/(q->channels*2);if(frames>AIRTIZEN_AUDIO_FRAMES-q->count)frames=AIRTIZEN_AUDIO_FRAMES-q->count;
    if(q->channels==2) {
        /* Stereo is already in the queue layout: copy in at most two runs
         * around the ring end. memcpy permits an unaligned input buffer. */
        size_t start=(q->read_frame+q->count)%AIRTIZEN_AUDIO_FRAMES,first=AIRTIZEN_AUDIO_FRAMES-start;
        if(first>frames)first=frames;
        memcpy(&q->samples[start*2],in,first*4);
        if(frames>first)memcpy(&q->samples[0],in+first*4,(frames-first)*4);
    } else for(i=0;i<frames;++i) {
        size_t index=(q->read_frame+q->count+i)%AIRTIZEN_AUDIO_FRAMES;
        /* memcpy permits an unaligned input RTP decoder buffer. */
        memcpy(&q->samples[index*2],(const char*)in+i*q->channels*2,2);
        memcpy(&q->samples[index*2+1],(const char*)in+(i*q->channels+(q->channels==2))*2,2);
    }
    for(i=0;i<frames;++i) {
        int16_t s[2];size_t index=(q->read_frame+q->count+i)%AIRTIZEN_AUDIO_FRAMES;
        memcpy(s,(const char*)dry+i*q->channels*2,q->channels*2);
        q->dry[index]=q->channels==2?(int16_t)((s[0]+s[1])/2):s[0];
    }
    q->count+=frames;result=(int)(frames*q->channels*2);pthread_mutex_unlock(&q->mutex);return result;
}
void airtizen_audio_queue_render(airtizen_audio_queue *q,void *output,size_t bytes) {
    size_t frames=bytes/4,i;int16_t *out=output;
    memset(output,0,bytes);pthread_mutex_lock(&q->mutex);
    if(!q->open){pthread_mutex_unlock(&q->mutex);return;}
    if(frames>q->count){q->starved+=frames-q->count;frames=q->count;}
    else if(q->starved){if(q->starved<22050)++q->underruns;q->starved=0;}
    {
        /* Two runs at most around the ring end. */
        size_t first=AIRTIZEN_AUDIO_FRAMES-q->read_frame;if(first>frames)first=frames;
        memcpy(out,q->samples+q->read_frame*2,first*4);
        if(frames>first)memcpy(out+first*2,q->samples,(frames-first)*4);
    }
    if(!q->meter_fed){
    for(i=0;i<frames;++i){int l=out[i*2]<0?-out[i*2]:out[i*2],r=out[i*2+1]<0?-out[i*2+1]:out[i*2+1];
        if(l>q->out_peak[0])q->out_peak[0]=l;if(r>q->out_peak[1])q->out_peak[1]=r;
        q->out_square_lr[0]+=(double)out[i*2]*out[i*2];q->out_square_lr[1]+=(double)out[i*2+1]*out[i*2+1];}
    q->out_frames+=frames;
    }
    /* The visualizer hears exactly what plays now, before EQ and volume. */
    for(i=0;i<bytes/4;++i){q->tap[q->tap_pos]=i<frames?q->dry[(q->read_frame+i)%AIRTIZEN_AUDIO_FRAMES]:0;q->tap_pos=(q->tap_pos+1)%AIRTIZEN_AUDIO_TAP;}
    q->read_frame=(q->read_frame+frames)%AIRTIZEN_AUDIO_FRAMES;q->count-=frames;q->rendered_frames+=frames;
    pthread_mutex_unlock(&q->mutex);
}
void airtizen_audio_queue_tap_set(airtizen_audio_queue *q,const int16_t *mono) {
    pthread_mutex_lock(&q->mutex);memcpy(q->tap,mono,sizeof(q->tap));q->tap_pos=0;pthread_mutex_unlock(&q->mutex);
}
void airtizen_audio_queue_meter_feed(airtizen_audio_queue *q,const int16_t *s,size_t frames) {
    size_t i;
    pthread_mutex_lock(&q->mutex);
    q->meter_fed=s!=NULL;
    for(i=0;s && i<frames;++i){int l=s[i*2]<0?-s[i*2]:s[i*2],r=s[i*2+1]<0?-s[i*2+1]:s[i*2+1];
        if(l>q->out_peak[0])q->out_peak[0]=l;if(r>q->out_peak[1])q->out_peak[1]=r;
        q->out_square_lr[0]+=(double)s[i*2]*s[i*2];q->out_square_lr[1]+=(double)s[i*2+1]*s[i*2+1];}
    if(s)q->out_frames+=frames;
    pthread_mutex_unlock(&q->mutex);
}
static int tenths(double linear){double db=20.0*log10(linear/32767.0);return linear<=0||db<-99.9?-999:(int)floor(db*10.0+0.5);}
size_t airtizen_audio_queue_meter(airtizen_audio_queue *q,int peak[2],int rms[3]) {
    size_t frames;
    pthread_mutex_lock(&q->mutex);
    frames=q->out_frames;
    peak[0]=tenths(q->out_peak[0]);peak[1]=tenths(q->out_peak[1]);
    rms[0]=frames?tenths(sqrt((q->out_square_lr[0]+q->out_square_lr[1])/(2.0*frames))):-999;
    rms[1]=frames?tenths(sqrt(q->out_square_lr[0]/frames)):-999;rms[2]=frames?tenths(sqrt(q->out_square_lr[1]/frames)):-999;
    q->out_peak[0]=q->out_peak[1]=0;q->out_square_lr[0]=q->out_square_lr[1]=0;q->out_frames=0;
    pthread_mutex_unlock(&q->mutex);
    return frames;
}
/* Hann-windowed 1024-point FFT on the main thread, ~20 times a second. */
int airtizen_audio_queue_levels(airtizen_audio_queue *q,unsigned rate,uint8_t *levels) {
    enum {N=AIRTIZEN_AUDIO_TAP};
    static float re[N],im[N];size_t i,j,k,len;int any=0;
    pthread_mutex_lock(&q->mutex);
    /* Paused or stopped: no FFT for a silent tap. */
    for(i=0;i<N && !q->tap[i];++i){}
    if(i==N){pthread_mutex_unlock(&q->mutex);memset(levels,0,AIRTIZEN_LEVEL_BANDS);return 0;}
    for(i=0;i<N;++i)re[i]=q->tap[(q->tap_pos+i)%N]*(0.5f-0.5f*cosf(6.2831853f*i/N));
    pthread_mutex_unlock(&q->mutex);
    memset(im,0,sizeof(im));
    for(i=1,j=0;i<N;++i){size_t bit=N>>1;for(;j&bit;bit>>=1)j^=bit;j^=bit;if(i<j){float t=re[i];re[i]=re[j];re[j]=t;}}
    for(len=2;len<=N;len<<=1){
        float a=-6.2831853f/len,wr=cosf(a),wi=sinf(a);
        for(i=0;i<N;i+=len){float cr=1,ci=0;for(k=0;k<len/2;++k){
            size_t u=i+k,v=u+len/2;float tr=re[v]*cr-im[v]*ci,ti=re[v]*ci+im[v]*cr,n;
            re[v]=re[u]-tr;im[v]=im[u]-ti;re[u]+=tr;im[u]+=ti;n=cr*wr-ci*wi;ci=cr*wi+ci*wr;cr=n;}}
    }
    for(k=0;k<AIRTIZEN_LEVEL_BANDS;++k){
        /* 50 Hz to 16 kHz, log spaced; +3 dB/octave tilt so music's falling highs still move. */
        float lo=50.0f*powf(320.0f,(float)k/AIRTIZEN_LEVEL_BANDS),hi=lo*powf(320.0f,1.0f/AIRTIZEN_LEVEL_BANDS),peak=0,db;
        size_t b0=(size_t)(lo*N/rate),b1=(size_t)(hi*N/rate);
        if(b0<1)b0=1;if(b1<=b0)b1=b0+1;if(b1>N/2)b1=N/2;
        for(i=b0;i<b1;++i){float m=re[i]*re[i]+im[i]*im[i];if(m>peak)peak=m;}
        db=10.0f*log10f(peak/((32768.0f*N/4)*(32768.0f*N/4))+1e-12f)+3.0f*log2f(sqrtf(lo*hi)/1000.0f);
        levels[k]=db<=-60?0:db>=0?63:(uint8_t)((db+60)*63/60);
        any|=levels[k];
    }
    return any!=0;
}
