/* WGT-embedded receiver: PPAPI owns lifecycle/audio; nacl_io supplies sockets. */
#include "airtizen_runtime.h"
#include "airtizen_core.h"
#include "airtizen_control_http.h"
#include "airtizen_mdns.h"
#include "airtizen_capabilities.h"
#include "airtizen_video.h"
#include "audio_queue.h"
#include "airtizen_bitstream.h"
#include "video_host.h"
#include "es_video_host.h"
#include "video_delay.h"
#include <nacl_io/nacl_io.h>
#include <ppapi/cpp/audio.h>
#include <ppapi/cpp/video_decoder.h>
#include <ppapi/c/ppb_video_decoder.h>
#include <ppapi/c/pp_graphics_3d.h>
#include <ppapi/cpp/audio_config.h>
#include <ppapi/cpp/core.h>
#include <ppapi/cpp/instance.h>
#include <ppapi/cpp/module.h>
#include <ppapi/cpp/var.h>
#include <ppapi/utility/completion_callback_factory.h>
#include <pthread.h>
#include <atomic>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <string>

/* nacl_io (scripts/prepare-nacl-tcp.py): receive buffer of accepted connections. */
extern "C" size_t airtizen_tcp_accept_buffer;

namespace {
class AudioHost {
 public:
  explicit AudioHost(pp::Instance *instance):instance_(instance),callbacks_(this),
      rate_(0),channels_(0),desired_(0),result_(-1),opened_(false),closing_(false),pending_(false) {
    pthread_mutex_init(&mutex_,NULL);pthread_cond_init(&condition_,NULL);airtizen_audio_queue_init(&queue_);
  }
  ~AudioHost(){Shutdown();airtizen_audio_queue_destroy(&queue_);pthread_cond_destroy(&condition_);pthread_mutex_destroy(&mutex_);}
  int Open(int rate,int channels,int bits) {
    if((rate!=44100 && rate!=48000) || (channels!=1 && channels!=2) || bits!=16)return -1;
    pthread_mutex_lock(&mutex_);
    if(closing_){pthread_mutex_unlock(&mutex_);return -1;}
    if(opened_ && rate==rate_ && channels==channels_){pthread_mutex_unlock(&mutex_);return 0;}
    if(rate!=rate_ || audio_.is_null()) {
      desired_=rate;pending_=true;
      pp::Module::Get()->core()->CallOnMainThread(0,callbacks_.NewCallback(&AudioHost::Configure));
      while(pending_ && !closing_)pthread_cond_wait(&condition_,&mutex_);
      if(closing_ || result_){pthread_mutex_unlock(&mutex_);return -1;}
    }
    channels_=channels;opened_=true;airtizen_audio_queue_open(&queue_,channels);
    pthread_mutex_unlock(&mutex_);return 0;
  }
  int Write(const void *pcm,const void *dry,size_t bytes){return airtizen_audio_queue_write_dry(&queue_,pcm,dry,bytes);}
  int Levels(uint8_t *levels){
    /* Dolby Digital / DTS: the TV's media player plays; follow its position. */
    static int16_t dry[AIRTIZEN_AUDIO_TAP],front[2400*2];size_t frames=0;
    if(airtizen_bitstream_tap(dry,AIRTIZEN_AUDIO_TAP,front,2400,&frames)){
      airtizen_audio_queue_tap_set(&queue_,dry);airtizen_audio_queue_meter_feed(&queue_,front,frames);
      return airtizen_audio_queue_levels(&queue_,48000,levels);
    }
    return rate_ && airtizen_audio_queue_levels(&queue_,rate_,levels);
  }
  size_t Meter(int peak[2],int rms[3]){return airtizen_audio_queue_meter(&queue_,peak,rms);}
  void MeterFeed(const int16_t *stereo,size_t frames){airtizen_audio_queue_meter_feed(&queue_,stereo,frames);}
  unsigned long Underruns(){pthread_mutex_lock(&queue_.mutex);unsigned long n=(unsigned long)queue_.underruns;pthread_mutex_unlock(&queue_.mutex);return n;}
  void Close(){pthread_mutex_lock(&mutex_);opened_=false;airtizen_audio_queue_close(&queue_);pthread_mutex_unlock(&mutex_);}
  void Shutdown(){
    pthread_mutex_lock(&mutex_);closing_=true;pending_=false;pthread_cond_broadcast(&condition_);pthread_mutex_unlock(&mutex_);
    callbacks_.CancelAll();
    if(!audio_.is_null()){audio_.StopPlayback();audio_=pp::Audio();}
    airtizen_audio_queue_close(&queue_);
  }
 private:
  static void Render(void *samples,uint32_t bytes,PP_TimeDelta,void *opaque) {
    airtizen_audio_queue_render(&static_cast<AudioHost*>(opaque)->queue_,samples,bytes);
  }
  void Configure(int32_t) {
    pthread_mutex_lock(&mutex_);
    if(closing_){pthread_mutex_unlock(&mutex_);return;}
    int rate=desired_;pthread_mutex_unlock(&mutex_);
    if(!audio_.is_null())audio_.StopPlayback();
    PP_AudioSampleRate sample_rate=static_cast<PP_AudioSampleRate>(rate);
    uint32_t frames=pp::AudioConfig::RecommendSampleFrameCount(instance_,sample_rate,512);
    pp::AudioConfig config(instance_,sample_rate,frames);
    audio_=pp::Audio(instance_,config,&AudioHost::Render,this);
    int result=audio_.is_null() || !audio_.StartPlayback() ? -1:0;
    pthread_mutex_lock(&mutex_);result_=result;if(!result)rate_=rate;pending_=false;
    pthread_cond_broadcast(&condition_);pthread_mutex_unlock(&mutex_);
  }
  pp::Instance *instance_;pp::CompletionCallbackFactory<AudioHost> callbacks_;pp::Audio audio_;
  airtizen_audio_queue queue_;pthread_mutex_t mutex_;pthread_cond_t condition_;
  int rate_,channels_,desired_,result_;bool opened_,closing_,pending_;
};
AudioHost *audio_host;
VideoHost *video_host;
std::atomic<EsVideoHost *> es_video_host(NULL);
void ShowVideo(const uint8_t *data,size_t size,uint64_t pts_us,bool config) {
  EsVideoHost *es=es_video_host.load();
  if(config){if(es)es->Configure(data,size);else if(video_host)video_host->Configure(data,size);}
  else if(es)es->Frame(data,size,pts_us);else if(video_host)video_host->Frame(data,size);
}
VideoDelay *video_delay;

class ReceiverInstance:public pp::Instance {
 public:
  explicit ReceiverInstance(PP_Instance instance):pp::Instance(instance),audio_(this),started_(false),video_callbacks_(this),video_(this),es_video_(this,&ReceiverInstance::OnEsFallback,this),delay_(&ShowVideo),use_es_(false),video_enabled_(false),video_fit_(VideoHost::FIT_ZOOM),status_callbacks_(this),last_post_(0),levels_on_(false),levels_loop_(false),levels_lit_(false){}
  virtual bool Init(uint32_t argc,const char *argn[],const char *argv[]) {
    if(audio_host)return false; /* The core deliberately owns one receiver. */
    std::string address,id,token;name_="AirTizen TV";bool legacy_tv=false;
    for(uint32_t i=0;i<argc;++i) {
      if(!strcmp(argn[i],"receiver-ip"))address=argv[i];
      else if(!strcmp(argn[i],"receiver-token"))token=argv[i];
      else if(!strcmp(argn[i],"receiver-id"))id=argv[i];
      else if(!strcmp(argn[i],"receiver-name"))name_=argv[i];
      else if(!strcmp(argn[i],"receiver-software-video")&&!strcmp(argv[i],"1"))legacy_tv=true;
    }
    if(legacy_tv) {
      if(EsVideoHost::Available()) {
        /* Tizen 2.4 lacks hardware PPB_VideoDecoder, but Samsung's ESPlayer
         * decodes 1080p H.264 in hardware; keep software VideoHost as fallback. */
        use_es_=true;
      } else {
        airtizen_software_video_set(1);
        airtizen_tcp_accept_buffer=65536;
      }
    }
    if(airtizen_control_http_set_token(token.c_str()))return false;
    if(airtizen_mdns_set_network(address.c_str(),id.c_str()))return false;
    if(airtizen_discovery_set_profile("native"))return false;
    if(nacl_io_init_ppapi(pp_instance(),pp::Module::Get()->get_browser_interface()))return false;
    audio_host=&audio_;video_host=&video_;video_delay=&delay_;es_video_host.store(use_es_?&es_video_:NULL);
    if(pthread_create(&worker_,NULL,&ReceiverInstance::Start,this)){audio_host=NULL;es_video_host.store(NULL);return false;}
    started_=true;
    pp::Module::Get()->core()->CallOnMainThread(500,status_callbacks_.NewCallback(&ReceiverInstance::PushStatus));
    return true;
  }
  virtual void HandleMessage(const pp::Var& message) {
    if(!message.is_string())return;
    /* The page asks for visualizer levels only while one is on screen. */
    if(message.AsString()=="airtizen-levels-on"){levels_on_=true;if(!levels_loop_){levels_loop_=true;PushLevels(PP_OK);}return;}
    if(message.AsString()=="airtizen-levels-off"){levels_on_=false;return;}
    /* While the direct decoder presents video, fallback fMP4 is built lazily. */
    if(message.AsString()=="airtizen-video-on"){video_enabled_=true;airtizen_video_set_lazy(1);if(use_es_)es_video_.Enable(true);else video_.Enable(true);return;}
    if(message.AsString()=="airtizen-video-off"){video_enabled_=false;delay_.Clear();if(use_es_)es_video_.Enable(false);video_.Enable(false);airtizen_video_set_lazy(0);return;}
    if(!message.AsString().compare(0,21,"airtizen-video-delay-")) {
      int ms=atoi(message.AsString().c_str()+21);
      delay_.Set((ms<0?0:ms>1000?1000:ms)/1000.0);return;
    }
    if(message.AsString()=="airtizen-video-pace-menu"){video_.SetPace(0.12);return;}
    if(message.AsString()=="airtizen-video-pace-full"){video_.SetPace(0.01);return;}
    if(message.AsString()=="airtizen-video-fit-original"){video_fit_=VideoHost::FIT_ORIGINAL;es_video_.SetFit(video_fit_);video_.SetFit(video_fit_);return;}
    if(message.AsString()=="airtizen-video-fit-zoom"){video_fit_=VideoHost::FIT_ZOOM;es_video_.SetFit(video_fit_);video_.SetFit(video_fit_);return;}
    if(message.AsString()=="airtizen-video-fit-stretch"){video_fit_=VideoHost::FIT_STRETCH;es_video_.SetFit(video_fit_);video_.SetFit(video_fit_);return;}
    if(message.AsString()!="airtizen-probe-video")return;
    if(!pp::Module::Get()->GetBrowserInterface(PPB_VIDEODECODER_INTERFACE)) {
      PostMessage(pp::Var("airtizen-video-probe:interface-unavailable"));return;
    }
    int32_t attributes[]={PP_GRAPHICS3DATTRIB_WIDTH,16,PP_GRAPHICS3DATTRIB_HEIGHT,16,PP_GRAPHICS3DATTRIB_NONE};
    probe_graphics_=pp::Graphics3D(this,attributes);
    probe_decoder_=pp::VideoDecoder(this);
    if(probe_graphics_.is_null() || probe_decoder_.is_null()) {
      PostMessage(pp::Var("airtizen-video-probe:resource-unavailable"));return;
    }
    probe_decoder_.Initialize(probe_graphics_,PP_VIDEOPROFILE_H264HIGH,PP_HARDWAREACCELERATION_ONLY,0,
      video_callbacks_.NewCallback(&ReceiverInstance::ProbeVideoDone));
  }
  virtual ~ReceiverInstance(){
    status_callbacks_.CancelAll();
    video_callbacks_.CancelAll();probe_decoder_=pp::VideoDecoder();probe_graphics_=pp::Graphics3D();
    if(video_delay==&delay_)video_delay=NULL;
    if(es_video_host.load()==&es_video_)es_video_host.store(NULL);
    es_video_.Shutdown();
    video_.Shutdown();if(video_host==&video_)video_host=NULL;
    audio_.Shutdown();
    if(started_){pthread_join(worker_,NULL);airtizen_runtime_stop();airtizen_control_http_stop();}
    if(audio_host==&audio_)audio_host=NULL;
  }
 private:
  static void OnEsFallback(void *opaque, int code) {
    static_cast<ReceiverInstance*>(opaque)->SwitchToSoftwareVideo(code);
  }
  void SwitchToSoftwareVideo(int code) {
    if(!use_es_)return;
    use_es_=false;
    es_video_host.store(NULL);
    airtizen_software_video_set(1);
    airtizen_tcp_accept_buffer=65536;
    std::vector<uint8_t> avcc;
    std::deque<std::vector<uint8_t> > frames;
    es_video_.TakeReplay(avcc,frames);
    char note[96];
    snprintf(note,sizeof(note),"ESPlayer hardware video failed (code=%d); falling back to software decoder",code);
    airtizen_core_note(note);
    video_.SetFit(video_fit_);
    if(video_enabled_) {
      video_.Enable(true);
      if(!avcc.empty()) {
        std::vector<uint8_t> annexb(avcc.size()+2048);
        size_t n=airtizen_h264_config(&avcc[0],avcc.size(),&annexb[0],annexb.size());
        if(n) {
          video_.Configure(&annexb[0],n);
          for(size_t i=0;i<frames.size();++i)
            if(!frames[i].empty())video_.Frame(&frames[i][0],frames[i].size());
        }
      }
    }
  }
  /* Push status to the page when something visible changed, instead of the
   * page polling over HTTP. A short "same" heartbeat every 2 s tells the page
   * that the push channel is alive. Runs on the main thread, never blocks. */
  void PushStatus(int32_t result) {
    if(result==PP_ERROR_ABORTED)return;
    const char *json=airtizen_runtime_status_notify_json();
    double now=pp::Module::Get()->core()->GetTimeTicks();
    if(json && last_status_!=json){last_status_=json;PostMessage(pp::Var(std::string("airtizen-status:")+json));last_post_=now;}
    else if(now-last_post_>=2.0){PostMessage(pp::Var("airtizen-status-same"));last_post_=now;}
    pp::Module::Get()->core()->CallOnMainThread(200,status_callbacks_.NewCallback(&ReceiverInstance::PushStatus));
  }
  /* 20 times a second: one line of 32 band levels, '0'+level each; a single
   * silent line when the music stops, then nothing until it plays again. */
  void PushLevels(int32_t result) {
    if(result==PP_ERROR_ABORTED)return;
    if(!levels_on_){levels_loop_=false;return;}
    uint8_t levels[AIRTIZEN_LEVEL_BANDS];char text[16+AIRTIZEN_LEVEL_BANDS+40]="airtizen-levels:";
    int peak[2],rms[3];
    bool lit=audio_.Levels(levels)!=0;
    audio_.Meter(peak,rms); /* read every time: the meter covers the last 50 ms */
    if(lit || levels_lit_) {
      for(int k=0;k<AIRTIZEN_LEVEL_BANDS;++k)text[16+k]=static_cast<char>('0'+(lit?levels[k]:0));
      /* Output meter after EQ and volume, tenths of dBFS: "|peak left,peak right,rms,rms left,rms right". */
      if(lit)snprintf(text+16+AIRTIZEN_LEVEL_BANDS,40,"|%d,%d,%d,%d,%d",peak[0],peak[1],rms[0],rms[1],rms[2]);
      else text[16+AIRTIZEN_LEVEL_BANDS]=0;
      PostMessage(pp::Var(text));
    }
    levels_lit_=lit;
    pp::Module::Get()->core()->CallOnMainThread(50,status_callbacks_.NewCallback(&ReceiverInstance::PushLevels));
  }
  void ProbeVideoDone(int32_t result) {
    char text[80];snprintf(text,sizeof(text),"airtizen-video-probe:initialize=%d",(int)result);
    PostMessage(pp::Var(text));probe_decoder_=pp::VideoDecoder();probe_graphics_=pp::Graphics3D();
  }
  static void *Start(void *opaque){
    ReceiverInstance *self=static_cast<ReceiverInstance*>(opaque);
    if(airtizen_control_http_start(45110)==0)airtizen_runtime_start(self->name_.c_str());
    return NULL;
  }
  AudioHost audio_;pthread_t worker_;bool started_;std::string name_;
  pp::CompletionCallbackFactory<ReceiverInstance> video_callbacks_;pp::Graphics3D probe_graphics_;pp::VideoDecoder probe_decoder_;VideoHost video_;EsVideoHost es_video_;VideoDelay delay_;bool use_es_,video_enabled_;VideoHost::Fit video_fit_;
  pp::CompletionCallbackFactory<ReceiverInstance> status_callbacks_;std::string last_status_;double last_post_;
  bool levels_on_,levels_loop_,levels_lit_;
};
class ReceiverModule:public pp::Module {
 public: virtual pp::Instance *CreateInstance(PP_Instance instance){return new ReceiverInstance(instance);}
};
}
extern "C" void airtizen_nacl_video_configure(const uint8_t *data,size_t size){if(video_delay)video_delay->Put(data,size,0,true);}
extern "C" void airtizen_nacl_video_frame(const uint8_t *data,size_t size,uint64_t pts_us){if(video_delay)video_delay->Put(data,size,pts_us,false);}
extern "C" void airtizen_nacl_video_wait(void){if(!es_video_host.load() && video_host)video_host->Wait();}
extern "C" void airtizen_nacl_video_reset(void){if(video_delay)video_delay->Clear();EsVideoHost *es=es_video_host.load();if(es)es->Reset();else if(video_host)video_host->Reset();}
extern "C" uint64_t airtizen_nacl_now_us(void){return static_cast<uint64_t>(pp::Module::Get()->core()->GetTimeTicks()*1000000.0);}
extern "C" int airtizen_audio_open(int rate,int channels,int bits){return audio_host?audio_host->Open(rate,channels,bits):-1;}
extern "C" int airtizen_audio_write(const void *pcm,const void *dry,size_t bytes){return audio_host?audio_host->Write(pcm,dry,bytes):-1;}
extern "C" void airtizen_audio_close(void){if(audio_host)audio_host->Close();}
extern "C" void airtizen_audio_meter(const int16_t *stereo,size_t frames){if(audio_host)audio_host->MeterFeed(stereo,frames);}
extern "C" unsigned long airtizen_audio_underruns(void){return audio_host?audio_host->Underruns():0;}
namespace pp {Module *CreateModule(){return new ReceiverModule();}}
