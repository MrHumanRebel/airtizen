/* The mirroring decoder host through what iOS does while photos are browsed:
 * new parameter sets at every change between portrait and landscape, a still
 * picture after each, and stops. Bytes: 7 = parameter sets, 5 = keyframe, 1 = other. */
#include "ppapi_sim.h"
#include "video_host.h"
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
int main(){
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
 puts("PASS: photo changes, quick changes, late keyframe, stops and failures");
}
