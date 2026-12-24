#include "audio_queue.h"
#include <assert.h>
#include <math.h>
#include <string.h>
int main(void){
    airtizen_audio_queue q;int16_t mono[]={10,-20,30},stereo[8],input[AIRTIZEN_AUDIO_FRAMES*2];unsigned i;
    airtizen_audio_queue_init(&q);
    assert(airtizen_audio_queue_write(&q,mono,sizeof(mono))<0);
    airtizen_audio_queue_open(&q,1);
    assert(airtizen_audio_queue_write(&q,mono,1)<0);
    assert(airtizen_audio_queue_write(&q,mono,sizeof(mono))==sizeof(mono));
    memset(stereo,127,sizeof(stereo));airtizen_audio_queue_render(&q,stereo,sizeof(stereo));
    for(i=0;i<3;++i)assert(stereo[i*2]==mono[i] && stereo[i*2+1]==mono[i]);
    /* A short gap counts as an underrun once the audio returns; a pause (0.5 s
     * or more of silence) does not. */
    assert(stereo[6]==0 && stereo[7]==0 && q.underruns==0 && q.starved==1);
    assert(airtizen_audio_queue_write(&q,mono,sizeof(mono))==sizeof(mono));
    airtizen_audio_queue_render(&q,stereo,3*4);assert(q.underruns==1 && q.starved==0);
    {static int16_t quiet[22050*2];airtizen_audio_queue_render(&q,quiet,sizeof(quiet));}
    assert(airtizen_audio_queue_write(&q,mono,sizeof(mono))==sizeof(mono));
    airtizen_audio_queue_render(&q,stereo,3*4);assert(q.underruns==1 && q.starved==0);
    airtizen_audio_queue_open(&q,2);
    for(i=0;i<AIRTIZEN_AUDIO_FRAMES*2;++i)input[i]=(int16_t)i;
    assert(airtizen_audio_queue_write(&q,input,sizeof(input))==sizeof(input));
    assert(airtizen_audio_queue_write(&q,input,4)==0); /* Never overwrite queued audio. */
    airtizen_audio_queue_render(&q,stereo,sizeof(stereo));assert(!memcmp(stereo,input,sizeof(stereo)));
    assert(airtizen_audio_queue_write(&q,input,16)==16); /* Wrap-around. */
    {
        /* Stereo bulk copies across the ring end keep every sample in order. */
        static int16_t out[AIRTIZEN_AUDIO_FRAMES*2];int16_t wrap[24],got[24];unsigned k;
        airtizen_audio_queue_open(&q,2);
        assert(airtizen_audio_queue_write(&q,input,(AIRTIZEN_AUDIO_FRAMES-3)*4)==(AIRTIZEN_AUDIO_FRAMES-3)*4);
        airtizen_audio_queue_render(&q,out,(AIRTIZEN_AUDIO_FRAMES-3)*4);
        assert(!memcmp(out,input,(AIRTIZEN_AUDIO_FRAMES-3)*4));
        for(k=0;k<24;++k)wrap[k]=(int16_t)(1000+k);
        assert(airtizen_audio_queue_write(&q,wrap,sizeof(wrap))==sizeof(wrap)); /* starts 3 frames before the end */
        airtizen_audio_queue_render(&q,got,sizeof(got));
        assert(!memcmp(got,wrap,sizeof(wrap)) && q.count==0);
        /* Mono still duplicates each sample to both channels across the end. */
        airtizen_audio_queue_open(&q,1);
        assert(airtizen_audio_queue_write(&q,input,(AIRTIZEN_AUDIO_FRAMES-2)*2)==(AIRTIZEN_AUDIO_FRAMES-2)*2);
        airtizen_audio_queue_render(&q,out,(AIRTIZEN_AUDIO_FRAMES-2)*4);
        assert(airtizen_audio_queue_write(&q,wrap,8)==8);
        airtizen_audio_queue_render(&q,got,16);
        for(k=0;k<4;++k)assert(got[k*2]==wrap[k] && got[k*2+1]==wrap[k]);
    }
    {
        /* Visualizer: a played 1 kHz tone lights the band holding 1 kHz; silence after close lights none. */
        static int16_t tone[1024*2],sink[1024*2];uint8_t levels[AIRTIZEN_LEVEL_BANDS];unsigned k,best=0;
        airtizen_audio_queue_open(&q,2);
        for(k=0;k<1024;++k)tone[k*2]=tone[k*2+1]=(int16_t)(16000*sin(2*3.14159265*1000*k/44100.0));
        assert(airtizen_audio_queue_write(&q,tone,sizeof(tone))==sizeof(tone));
        airtizen_audio_queue_render(&q,sink,sizeof(sink));
        assert(airtizen_audio_queue_levels(&q,44100,levels));
        for(k=1;k<AIRTIZEN_LEVEL_BANDS;++k)if(levels[k]>levels[best])best=k;
        assert(50*pow(320,best/32.0)<=1000 && 1000<50*pow(320,(best+1)/32.0) && levels[best]>40 && levels[0]<levels[best]/2);
        /* The visualizer follows the dry signal: silent output (EQ/volume) still shows the tone. */
        memset(sink,0,sizeof(sink));
        assert(airtizen_audio_queue_write_dry(&q,sink,tone,sizeof(tone))==sizeof(tone));
        airtizen_audio_queue_render(&q,sink,sizeof(sink));
        assert(airtizen_audio_queue_levels(&q,44100,levels) && levels[best]>40);
        assert(sink[0]==0 && sink[2047]==0);
        {
            /* Output meter: after a read resets it, a full-scale tone reads
             * 0.0 dBFS peak and -3.0 dBFS RMS; a second read finds nothing new. */
            int peak[2],rms[3];static int16_t full[512*2];unsigned j;
            airtizen_audio_queue_meter(&q,peak,rms);
            for(j=0;j<512;++j)full[j*2]=full[j*2+1]=(int16_t)(32767*sin(2*3.14159265*1000*j/44100.0));
            airtizen_audio_queue_write(&q,full,sizeof(full));airtizen_audio_queue_render(&q,sink,sizeof(full));
            assert(airtizen_audio_queue_meter(&q,peak,rms)==512 && peak[0]>=-1 && peak[1]>=-1 && rms[0]>=-32 && rms[0]<=-28 && rms[1]==rms[0] && rms[2]==rms[0]);
            assert(airtizen_audio_queue_meter(&q,peak,rms)==0);
            /* A bitstream plays: the meter reads what was fed (half scale), not the bursts. */
            for(j=0;j<512*2;++j)full[j]=16384;
            airtizen_audio_queue_meter_feed(&q,full,512);
            for(j=0;j<512*2;++j)full[j]=32767;
            airtizen_audio_queue_write(&q,full,sizeof(full));airtizen_audio_queue_render(&q,sink,sizeof(full));
            assert(airtizen_audio_queue_meter(&q,peak,rms)==512 && peak[0]==-60 && rms[0]==-60 && rms[1]==-60);
            airtizen_audio_queue_meter_feed(&q,NULL,0);
            airtizen_audio_queue_write(&q,full,sizeof(full));airtizen_audio_queue_render(&q,sink,sizeof(full));
            assert(airtizen_audio_queue_meter(&q,peak,rms)==512 && peak[0]==0);
        }
        airtizen_audio_queue_close(&q);
        assert(!airtizen_audio_queue_levels(&q,44100,levels));
    }
    airtizen_audio_queue_close(&q);memset(stereo,127,sizeof(stereo));airtizen_audio_queue_render(&q,stereo,sizeof(stereo));
    for(i=0;i<8;++i)assert(stereo[i]==0);
    airtizen_audio_queue_destroy(&q);return 0;
}
