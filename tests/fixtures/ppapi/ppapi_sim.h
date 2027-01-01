/* The parts of PPAPI and GLES that video_host.h uses, on a virtual clock. The
 * decoder, its pictures and SwapBuffers behave as the test tells them to. */
#pragma once
#include <functional>
#include <map>
#include <memory>
#include <stdint.h>
#include <stdlib.h>
#include <string>
#include <utility>
#include <vector>
enum {PP_OK=0,PP_OK_COMPLETIONPENDING=-1,PP_ERROR_FAILED=-2,PP_ERROR_ABORTED=-3,PP_ERROR_BADARGUMENT=-4,PP_ERROR_NOINTERFACE=-6,PP_ERROR_NOMEMORY=-8};
enum {PP_VIDEOPROFILE_H264HIGH,PP_HARDWAREACCELERATION_ONLY,PP_HARDWAREACCELERATION_WITHFALLBACK};
enum {PP_GRAPHICS3DATTRIB_ALPHA_SIZE,PP_GRAPHICS3DATTRIB_DEPTH_SIZE,PP_GRAPHICS3DATTRIB_STENCIL_SIZE,PP_GRAPHICS3DATTRIB_WIDTH,PP_GRAPHICS3DATTRIB_HEIGHT,PP_GRAPHICS3DATTRIB_NONE};
enum {GL_TEXTURE_2D,GL_TEXTURE_EXTERNAL_OES,GL_TEXTURE_RECTANGLE_ARB,GL_FRAGMENT_SHADER,GL_VERTEX_SHADER,GL_COMPILE_STATUS,GL_LINK_STATUS,GL_ARRAY_BUFFER,GL_STATIC_DRAW,GL_FLOAT,GL_FALSE,GL_COLOR_BUFFER_BIT,GL_TEXTURE0,GL_TRIANGLE_STRIP,GL_NO_ERROR=0};
typedef unsigned GLenum,GLuint;typedef int GLint,PP_Resource;
struct PP_Size {int width,height;};struct PP_Point {int x,y;};struct PP_Rect {PP_Point point;PP_Size size;};
struct PP_VideoPicture {uint32_t decode_id,texture_id,texture_target;PP_Size texture_size;PP_Rect visible_rect;};
#define PPB_OPENGLES2_INTERFACE "gl"
struct GlCall {template<class... A> int operator()(A...) const {return 0;}};
struct GlStatus {void operator()(PP_Resource,GLuint,int,GLint *ok) const {*ok=1;}};
struct GlBind {void operator()(PP_Resource,GLenum,GLuint texture) const;};
struct PPB_OpenGLES2 {GlCall GenBuffers,BindBuffer,BufferData,DeleteProgram,CreateProgram,CreateShader,ShaderSource,CompileShader,DeleteShader,AttachShader,LinkProgram,UseProgram,GetAttribLocation,EnableVertexAttribArray,VertexAttribPointer,GetUniformLocation,Uniform1i,Uniform2f,Viewport,ClearColor,Clear,ActiveTexture,DrawArrays,GetError;GlBind BindTexture;GlStatus GetShaderiv,GetProgramiv;};
struct Sim {
 double now;uint64_t order;std::map<std::pair<double,uint64_t>,std::function<void()> > tasks;std::vector<std::string> states;
 int decoders;double start_delay;
 std::function<int(const uint8_t *,size_t,bool *)> decode; /* result; *picture: one comes out */
 std::function<int()> start; /* result of starting a decoder; PENDING: no answer, ever */
 /* The pictures a decoder has to write to (0: any number). The GPU reads one
  * until gpu_lag after its swap is reported; written before that, it is torn. */
 int pool,torn;double gpu_lag;uint32_t bound;std::map<uint32_t,double> read_until;
 Sim():now(1),order(0),decoders(0),start_delay(0.05),pool(0),torn(0),gpu_lag(0),bound(0){}
 void at(double delay,std::function<void()> f){tasks[std::make_pair(now+delay,order++)]=f;}
 void run(double seconds){double until=now+seconds;while(!tasks.empty()&&tasks.begin()->first.first<=until){std::function<void()> f=tasks.begin()->second;now=tasks.begin()->first.first;tasks.erase(tasks.begin());f();}now=until;}
};
extern Sim sim;
inline void GlBind::operator()(PP_Resource,GLenum,GLuint texture) const {sim.bound=texture;}
namespace pp {
struct Var {std::string text;Var(const char *t):text(t){}};
struct Graphics3D;
struct Instance {
 void PostMessage(const Var &v){size_t a=v.text.find("\"state\":\"")+9;sim.states.push_back(v.text.substr(a,v.text.find('"',a)-a));}
 bool BindGraphics(const Graphics3D &){return true;}
};
typedef std::function<void(int32_t)> CompletionCallback;
template<class T> struct CompletionCallbackWithOutput {std::function<void(int32_t,T)> f;};
struct Core {double GetTimeTicks(){return sim.now;}void CallOnMainThread(int32_t ms,const CompletionCallback &f){sim.at(ms/1000.0,[f]{f(0);});}};
struct Module {static Module *Get(){static Module m;return &m;}Core *core(){static Core c;return &c;}const void *GetBrowserInterface(const char *){static PPB_OpenGLES2 gl;return &gl;}};
template<class T> struct CompletionCallbackFactory {
 T *object;std::shared_ptr<int> live;
 explicit CompletionCallbackFactory(T *o):object(o),live(new int(0)){}
 void CancelAll(){live.reset(new int(0));}
 CompletionCallback NewCallback(void (T::*m)(int32_t)){std::weak_ptr<int> w=live;T *o=object;return [w,o,m](int32_t r){if(w.lock())(o->*m)(r);};}
 template<class A> CompletionCallback NewCallback(void (T::*m)(int32_t,A),A a){std::weak_ptr<int> w=live;T *o=object;return [w,o,m,a](int32_t r){if(w.lock())(o->*m)(r,a);};}
 template<class O> CompletionCallbackWithOutput<O> NewCallbackWithOutput(void (T::*m)(int32_t,O)){std::weak_ptr<int> w=live;T *o=object;CompletionCallbackWithOutput<O> c;c.f=[w,o,m](int32_t r,O v){if(w.lock())(o->*m)(r,v);};return c;}
};
struct Graphics3D {
 bool null;Graphics3D():null(true){}Graphics3D(Instance *,const int32_t *):null(false){}
 bool is_null() const {return null;}PP_Resource pp_resource() const {return 1;}
 int32_t SwapBuffers(const CompletionCallback &f){sim.read_until[sim.bound]=sim.now+0.016+sim.gpu_lag;sim.at(0.016,[f]{f(0);});return PP_OK_COMPLETIONPENDING;}
};
struct VideoDecoder {
 struct State {std::vector<uint32_t> free,waiting;std::vector<PP_VideoPicture> ready;std::function<void(int32_t,PP_VideoPicture)> wanted;};
 std::shared_ptr<State> state;
 VideoDecoder(){}explicit VideoDecoder(Instance *):state(new State){++sim.decoders;for(int i=1;i<=sim.pool;++i)state->free.push_back(i);}
 static void Write(const std::shared_ptr<State> &s,uint32_t id){
  uint32_t texture=1;
  if(sim.pool){if(s->free.empty()){s->waiting.push_back(id);return;}texture=s->free.front();s->free.erase(s->free.begin());if(sim.read_until[texture]>sim.now)++sim.torn;}
  PP_VideoPicture p={id,texture,GL_TEXTURE_2D,{1920,1088},{{0,0},{1920,1080}}};s->ready.push_back(p);Deliver(s);
 }
 bool is_null() const {return !state;}
 int32_t Initialize(const Graphics3D &,int,int,uint32_t,const CompletionCallback &f){int result=sim.start?sim.start():(int)PP_OK;if(result!=PP_OK_COMPLETIONPENDING)sim.at(sim.start_delay,[f,result]{f(result);});return PP_OK_COMPLETIONPENDING;}
 static void Deliver(const std::shared_ptr<State> &s){if(!s->wanted||s->ready.empty())return;std::function<void(int32_t,PP_VideoPicture)> f=s->wanted;s->wanted=nullptr;PP_VideoPicture p=s->ready.front();s->ready.erase(s->ready.begin());f(PP_OK,p);}
 int32_t Decode(uint32_t id,uint32_t size,const void *data,const CompletionCallback &f){
  bool picture=false;int result=sim.decode(static_cast<const uint8_t *>(data),size,&picture);std::shared_ptr<State> s=state;
  if(result!=PP_OK_COMPLETIONPENDING)sim.at(0.002,[f,result]{f(result);}); /* else: no answer, ever */
  if(result==PP_OK&&picture)sim.at(0.01,[s,id]{Write(s,id);});
  return PP_OK_COMPLETIONPENDING;
 }
 int32_t GetPicture(const CompletionCallbackWithOutput<PP_VideoPicture> &c){state->wanted=c.f;std::shared_ptr<State> s=state;sim.at(0,[s]{Deliver(s);});return PP_OK_COMPLETIONPENDING;}
 void RecyclePicture(const PP_VideoPicture &p){
  if(!sim.pool)return;
  for(size_t i=0;i<state->free.size();++i)if(state->free[i]==p.texture_id)abort(); /* given back twice */
  state->free.push_back(p.texture_id);
  if(!state->waiting.empty()){uint32_t id=state->waiting.front();state->waiting.erase(state->waiting.begin());std::shared_ptr<State> s=state;sim.at(0.001,[s,id]{Write(s,id);});}
 }
};
}
