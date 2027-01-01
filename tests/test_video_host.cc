/* The mirroring decoder host through what iOS does while photos are browsed:
 * new parameter sets at every change between portrait and landscape, a still
 * picture after each, and stops. Bytes: 7 = parameter sets, 5 = keyframe, 1 = other. */
#include "ppapi_sim.h"
#include "video_host.h"
#include "video_delay.h"
#include <assert.h>
#include <algorithm>
Sim sim;
extern "C" int airtizen_software_video(void){return 0;}
static int count(const char *state){return (int)std::count(sim.states.begin(),sim.states.end(),std::string(state));}
static uint8_t type(const uint8_t *d){return d[4]&31;}
static void configure(VideoHost &h,uint8_t version){uint8_t d[]={0,0,0,1,0x67,version,0,0,0,1,0x68,version};h.Configure(d,sizeof(d));}
static void frame(VideoHost &h,bool key){uint8_t d[]={0,0,0,1,(uint8_t)(key?0x65:0x41),9};h.Frame(d,sizeof(d));sim.run(1/30.);}
static void frames(VideoHost &h,int n,bool key){for(int i=0;i<n;++i)frame(h,key&&!i);}
static int shown;
static int normal(const uint8_t *d,size_t,bool *picture){*picture=type(d)!=7;shown+=*picture;return PP_OK;}
static bool alive(VideoHost &h){int before=shown;frames(h,30,false);return shown>=before+25&&!count("error");}
static std::vector<std::pair<double,uint64_t> > passed;
static void pass(const uint8_t *,size_t,uint64_t pts,bool config){passed.push_back(std::make_pair(sim.now,config?1000:pts));}
static void delays(){
 uint8_t b[]={1};sim=Sim();passed.clear();VideoDelay d(&pass);
 d.Put(b,1,1,false);assert(passed.size()==1&&passed[0].first==sim.now); /* off: at once */
 d.Set(0.2);double start=sim.now;d.Put(b,1,0,true);
 for(uint64_t i=2;i<12;++i){d.Put(b,1,i,false);sim.run(0.033);}
 sim.run(1);assert(passed.size()==12&&passed[1].second==1000);
 for(size_t i=2;i<12;++i){double late=passed[i].first-(start+(i-2)*0.033);assert(passed[i].second==i&&late>=0.198&&late<0.205);}
 /* Shorter or off while frames wait: none lost, none overtaken. */
 for(uint64_t i=20;i<24;++i)d.Put(b,1,i,false);
 d.Set(0);d.Put(b,1,24,false);assert(passed.size()==17&&passed[12].second==20&&passed[16].second==24);
 /* The stream ended: what waits is gone. */
 d.Set(0.5);d.Put(b,1,30,false);d.Clear();sim.run(1);assert(passed.size()==17);
 d.Put(b,1,31,false);sim.run(0.6);assert(passed.size()==18&&passed[17].second==31);
}
int main(){
 delays();
 pp::Instance instance;
 {/* Many still photos: the decoder gives a picture out only when the next data arrives. */
  sim=Sim();bool held=false;sim.decode=[&](const uint8_t *d,size_t,bool *p){*p=held;held=type(d)!=7;shown+=*p;return (int)PP_OK;};
  VideoHost h(&instance);h.Enable(true);configure(h,1);frames(h,90,true);
  for(int photo=0;photo<12;++photo){configure(h,(uint8_t)(2+photo%2));frame(h,true);sim.run(4);}
  printf("still photos: %d decoders, %d rebuilds, %d errors\n",sim.decoders,count("rebuild"),count("error"));
  assert(sim.decoders==1);assert(alive(h));
 }
 {/* Every change upsets the decoder once: each may be repaired, however many. */
  sim=Sim();int config=0;sim.decode=[&](const uint8_t *d,size_t n,bool *p){static int failed=0;if(type(d)==7)config=d[5];if(type(d)==5&&config>1&&failed!=config){failed=config;return (int)PP_ERROR_FAILED;}return normal(d,n,p);};
  VideoHost h(&instance);h.Enable(true);configure(h,1);frames(h,90,true);
  for(int photo=0;photo<9;++photo){configure(h,(uint8_t)(2+photo));frames(h,20,true);sim.run(1);}
  printf("one failure per change: %d rebuilds, %d errors\n",count("rebuild"),count("error"));
  assert(alive(h));
 }
 {/* A decoder that never works still ends in the page's fallback. */
  sim=Sim();sim.decode=[](const uint8_t *,size_t,bool *){return (int)PP_ERROR_FAILED;};
  VideoHost h(&instance);h.Enable(true);configure(h,1);frames(h,300,true);assert(count("error")==1);
 }
 {/* Quick changes while the decoder still starts: one decoder is enough. */
  sim=Sim();sim.start_delay=0.5;sim.decode=normal;
  VideoHost h(&instance);h.Enable(true);
  for(int i=0;i<8;++i){configure(h,(uint8_t)(1+i%2));frame(h,true);}
  sim.run(1);printf("changes while starting: %d decoders\n",sim.decoders);
  assert(sim.decoders==1);assert(alive(h));
 }
 {/* A stop and a new start while the decoder still starts. */
  sim=Sim();sim.start_delay=0.5;bool early=false;sim.decode=[&](const uint8_t *d,size_t n,bool *p){early=early||sim.now<1.5;return normal(d,n,p);};
  VideoHost h(&instance);h.Enable(true);configure(h,1);frame(h,true);h.Reset();sim.run(0.1);configure(h,1);frames(h,60,true);
  assert(!early);assert(sim.decoders==1);assert(alive(h));
 }
 {/* Late keyframe: nothing to show yet is no reason to replace the decoder. */
  sim=Sim();sim.decode=normal;
  VideoHost h(&instance);h.Enable(true);configure(h,1);frames(h,90,true);
  configure(h,2);sim.run(1.6);frames(h,30,true);assert(sim.decoders==1);assert(alive(h));
 }
 {/* A stop between two photos, then the same parameter sets, and a decoder that went silent. */
  sim=Sim();bool silent=false;int dead=0;sim.decode=[&](const uint8_t *d,size_t n,bool *p){if(silent&&sim.decoders==dead)return (int)PP_OK;return normal(d,n,p);};
  VideoHost h(&instance);h.Enable(true);configure(h,1);frames(h,90,true);
  h.Reset();sim.run(0.5);silent=true;dead=sim.decoders;configure(h,1);frames(h,5,true);sim.run(4);
  assert(alive(h));
 }
 {/* A failed decoder without a keyframe to start from waits for the next one. */
  sim=Sim();bool good=true;sim.decode=[&](const uint8_t *d,size_t n,bool *p){if(type(d)==5)good=true;if(!good&&type(d)==1)return (int)PP_ERROR_FAILED;return normal(d,n,p);};
  VideoHost h(&instance);h.Enable(true);configure(h,1);frames(h,90,true);
  configure(h,2);good=false;frames(h,200,false);assert(!count("error"));
  frames(h,30,true);assert(alive(h));
 }
 {/* A stop that lasts frees the decoder; the next session gets a new one. */
  sim=Sim();sim.decode=normal;
  VideoHost h(&instance);h.Enable(true);configure(h,1);frames(h,90,true);h.Reset();sim.run(5);assert(count("idle")>=1);
  configure(h,1);frames(h,30,true);assert(sim.decoders==2);assert(alive(h));
 }
 /* One photo watched for long, then a swipe to the next without new parameter
  * sets or a keyframe, and a still picture again. The decoder stops working
  * after a pause: it no longer answers (0), or gives no more pictures (1). The
  * sender is silent meanwhile (pause 0), or repeats the picture (1). */
 for(int kind=0;kind<4;++kind){
  sim=Sim();int dead=0,seen=0;bool key=false;
  sim.decode=[&](const uint8_t *d,size_t n,bool *p){
   if(seen!=sim.decoders){seen=sim.decoders;key=false;}
   if(sim.decoders==dead)return kind&1?(int)PP_OK:(int)PP_OK_COMPLETIONPENDING;
   key=key||type(d)==5;int r=normal(d,n,p);if(!key&&*p){*p=false;--shown;}return r;};
  VideoHost h(&instance);h.Enable(true);configure(h,1);frames(h,90,true);
  for(int photo=0;photo<(kind&2?3:8);++photo){
   if(kind&2)frames(h,900,false);else sim.run(60);
   dead=sim.decoders;frames(h,20,false);int before=shown;sim.run(kind&2?12:4);
   if(shown<before+1){printf("kind %d, photo %d: the picture stays frozen\n",kind,photo);assert(!"frozen");break;}
  }
  assert(alive(h));
 }
 {/* A healthy decoder is left alone after long views, also when many frames come at once. */
  sim=Sim();sim.decode=normal;VideoHost h(&instance);h.Enable(true);configure(h,1);frames(h,90,true);
  for(int photo=0;photo<5;++photo){sim.run(60);for(int i=0;i<60;++i){uint8_t d[]={0,0,0,1,0x41,9};h.Frame(d,sizeof(d));}sim.run(3);}
  assert(sim.decoders==1);assert(!count("rebuild"));assert(alive(h));
 }
 {/* Long use with one keyframe, more than is kept, then a decoder that stops: the picture must move again. */
  sim=Sim();int dead=0,seen=0;bool key=false;
  sim.decode=[&](const uint8_t *d,size_t n,bool *p){
   if(seen!=sim.decoders){seen=sim.decoders;key=false;}
   if(sim.decoders==dead)return (int)PP_OK;
   key=key||type(d)==5;int r=normal(d,n,p);if(!key&&*p){*p=false;--shown;}return r;};
  VideoHost h(&instance);h.Enable(true);configure(h,1);frames(h,8000,true);
  dead=sim.decoders;frames(h,60,false);sim.run(3);assert(sim.decoders==2);assert(alive(h));
 }
 {/* Leaving Photos: a short animation, then a still screen. Its first picture comes, the rest do not. */
  sim=Sim();int after=-1,dead=0;
  sim.decode=[&](const uint8_t *d,size_t n,bool *p){if(type(d)==5&&after==0)after=1;else if(after>0&&sim.decoders==dead)return (int)PP_OK;return normal(d,n,p);};
  VideoHost h(&instance);h.Enable(true);configure(h,1);frames(h,90,true);
  after=0;dead=sim.decoders;configure(h,2);frames(h,10,true);int before=shown;sim.run(4);
  assert(shown>before);assert(sim.decoders==2);assert(alive(h));
 }
 {/* A decoder that always holds pictures back is healthy: still pictures must not replace it. */
  sim=Sim();int fed=0;sim.decode=[&](const uint8_t *d,size_t,bool *p){*p=type(d)!=7&&++fed>4;shown+=*p;return (int)PP_OK;};
  VideoHost h(&instance);h.Enable(true);configure(h,1);frames(h,90,true);
  for(int i=0;i<10;++i){frames(h,10,false);sim.run(5);}
  assert(sim.decoders==1);
 }
 /* The TV is still freeing the old decoder: the new one never starts (0), or fails for a second (1). */
 for(int kind=0;kind<2;++kind){
  sim=Sim();bool broken=false;double freed=0;
  sim.decode=[&](const uint8_t *d,size_t n,bool *p){if(broken){broken=false;freed=sim.now+1;return (int)PP_ERROR_FAILED;}return normal(d,n,p);};
  sim.start=[&]{return !freed||sim.now>freed?(int)PP_OK:kind?(int)PP_ERROR_FAILED:(int)PP_OK_COMPLETIONPENDING;};
  VideoHost h(&instance);h.Enable(true);configure(h,1);frames(h,90,true);
  broken=true;frames(h,20,false);sim.run(7);assert(!count("error"));assert(alive(h));
 }
 /* A slow GPU still reads a picture after its swap is reported: the decoder must
  * not write to it yet. And keeping it must not starve a decoder with few pictures,
  * also through bursts, a stop and a new start. */
 for(int pool=1;pool<=6;++pool){
  sim=Sim();sim.pool=pool;sim.gpu_lag=0.012;sim.decode=normal;
  VideoHost h(&instance);h.Enable(true);configure(h,1);frames(h,200,true);
  for(int i=0;i<20;++i){for(int k=0;k<4;++k){uint8_t d[]={0,0,0,1,0x41,9};h.Frame(d,sizeof(d));}sim.run(0.133);}
  int before=sim.torn,pictures=shown;frames(h,90,false);pictures=shown-pictures;h.Reset();sim.run(0.5);configure(h,1);frames(h,60,true);
  for(int i=0;i<12;++i){h.Reset();sim.run(0.003*i);configure(h,(uint8_t)(1+i%2));frames(h,20,true);}
  printf("%d pictures: %d torn, %d of 90 out, %d decoders, %d playing\n",pool,sim.torn,pictures,sim.decoders,count("playing"));
  assert(!before&&!sim.torn);assert(sim.decoders==1);assert(alive(h));assert(count("playing")>(pool>1?10:5)); /* one picture: slow, but it goes on */
 }
 puts("PASS: photo changes, quick changes, late keyframe, long views, stops and failures");
}
