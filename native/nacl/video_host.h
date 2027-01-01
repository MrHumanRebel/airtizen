/* Direct PPAPI hardware H.264 presentation for legacy Tizen.
 * GL presentation follows Chromium Pepper47 video_decode's BSD example.
 * Copyright (c) 2014 The Chromium Authors. All rights reserved.
 * The original example is distributed under the Chromium BSD license.
 */
#ifndef AIRTIZEN_VIDEO_HOST_H
#define AIRTIZEN_VIDEO_HOST_H
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <ppapi/c/ppb_opengles2.h>
#include <ppapi/c/pp_errors.h>
#include <ppapi/cpp/video_decoder.h>
#include <ppapi/cpp/core.h>
#include <ppapi/cpp/graphics_3d.h>
#include <ppapi/cpp/instance.h>
#include <ppapi/cpp/module.h>
#include <ppapi/cpp/var.h>
#include <ppapi/utility/completion_callback_factory.h>
#include <pthread.h>
#include <deque>
#include <vector>
#include <stdio.h>
#include <string.h>
#include <new>
#include <unistd.h>
#include "airtizen_h264.h"
class VideoHost {
 struct Packet {std::vector<uint8_t> bytes;double received;};
 public:
 explicit VideoHost(pp::Instance *instance):instance_(instance),dispatch_(this),callbacks_(this),enabled_(false),closing_(false),posted_(false),configure_(false),reset_(false),failed_(false),ready_(false),decoding_(false),painting_(false),pending_(false),queued_bytes_(0),gl_(NULL),program_(0),target_(0),buffer_(0),scale_(-1),offset_(-1),next_id_(0),frames_(0),dropped_(0),last_ms_(0),sum_ms_(0),decoded_(0),pictures_(0),heartbeats_(0),rebuild_(false),switched_(true),replayable_(false),history_bytes_(0),switch_token_(0),switch_id_(0),rebuilds_(0),open_(false),draining_(false),drain_waits_(0),waiting_(false),pace_(0.01),painted_at_(0),fit_(FIT_ZOOM),decode_at_(0),paint_at_(0),picture_at_(0),fed_(0),park_token_(0),parked_(false),starting_(false),replayed_(false),need_key_(false),checking_(false),catching_up_(false),rebuilt_at_(0),kept_(false),kept_id_(0) {
  pthread_mutex_init(&mutex_,NULL);memset(received_,0,sizeof(received_));
 }
 ~VideoHost(){Shutdown();pthread_mutex_destroy(&mutex_);}
 void Enable(bool enabled) {
  pthread_mutex_lock(&mutex_);enabled_=enabled;reset_=true;configure_=false;failed_=false;ClearLocked();config_.clear();PostLocked();pthread_mutex_unlock(&mutex_);
 }
 void Configure(const uint8_t *data,size_t size) {
  if(!data || !size || size>65536)return;
  pthread_mutex_lock(&mutex_);
  if(enabled_&&!closing_) {
   try {config_.assign(data,data+size);ClearLocked();configure_=true;reset_=false;failed_=false;PostLocked();}catch(const std::bad_alloc&){failed_=true;PostLocked();}
  }
  pthread_mutex_unlock(&mutex_);
 }
 void Frame(const uint8_t *data,size_t size) {
  if(!data || !size || size>2U*1024U*1024U)return;
  pthread_mutex_lock(&mutex_);
  if(need_key_&&HasIdr(data,size))need_key_=false;
  if(enabled_&&!closing_&&!failed_&&!reset_&&!need_key_) {
   /* iOS sends one keyframe at the start of a stream and does not repeat it,
    * so dropping compressed frames and waiting for the next keyframe froze
    * the picture for good after any short stall. The backlog is kept and
    * decoded faster than real time instead; late pictures are skipped when
    * painting, so the latency recovers by itself. */
   if(queue_.size()>=(catching_up_?4200U:600U) || queued_bytes_+size>48U*1024U*1024U){
    /* The decoder is far behind: restart from the newest keyframe if there is
     * one, otherwise go on with this frame. Brief artefacts beat a freeze. */
    size_t keep=queue_.size();
    if(!HasIdr(data,size))for(size_t i=queue_.size();i-->1;)if(HasIdr(&queue_[i].bytes[0],queue_[i].bytes.size())){keep=i;break;}
    for(size_t i=0;i<keep;++i){queued_bytes_-=queue_.front().bytes.size();queue_.pop_front();++dropped_;}
   }
   try {Packet p;p.bytes.assign(data,data+size);p.received=pp::Module::Get()->core()->GetTimeTicks();RememberLocked(p);queue_.push_back(p);queued_bytes_+=size;PostLocked();}catch(const std::bad_alloc&){failed_=true;PostLocked();}
  }
  pthread_mutex_unlock(&mutex_);
 }
 /* Software decoding: hold the network reader back while frames wait here. The
  * connection slows down and the sender skips frames, instead of the delay
  * growing by seconds. At most 250 ms, so a stuck decoder blocks nothing. */
 void Wait() {
  for(int i=0;i<50;++i) {
   pthread_mutex_lock(&mutex_);bool behind=enabled_&&!closing_&&!failed_&&queue_.size()>2;pthread_mutex_unlock(&mutex_);
   if(!behind)return;
   usleep(5000);
  }
 }
 void Reset() {pthread_mutex_lock(&mutex_);reset_=true;configure_=false;ClearLocked();config_.clear();PostLocked();pthread_mutex_unlock(&mutex_);}
 /* How pictures squarer than the screen (an iPad in landscape) are shown:
  * whole with bars at the sides, cropped to fill, or stretched to fill.
  * Every other shape is shown whole: a Mac (1.54 and wider) would lose its
  * menu bar. */
 enum Fit {FIT_ORIGINAL,FIT_ZOOM,FIT_STRETCH};
 void SetFit(Fit fit){fit_=fit;}
 /* Drawn size w x h on the 1920x1080 screen, and the share of the picture's
  * height that is visible. */
 static void Layout(int width,int height,Fit fit,int *w,int *h,float *visible) {
  double aspect=(double)width/height,screen=1920.0/1080;
  *w=1920;*h=1080;*visible=1;
  if(aspect>=screen){*h=(int)(1920.0/aspect);return;}
  if(fit==FIT_ORIGINAL||aspect<1.2||aspect>1.53){*w=(int)(1080.0*aspect);return;}
  if(fit==FIT_ZOOM)*visible=(float)(aspect/screen);
 }
 /* Pause between painted frames (seconds), so the page can draw as well. */
 void SetPace(double seconds){pace_=seconds;}
 void Shutdown() {
  pthread_mutex_lock(&mutex_);closing_=true;enabled_=false;ClearLocked();pthread_mutex_unlock(&mutex_);
  dispatch_.CancelAll();CloseDecoder();
 }
 private:
 static bool HasIdr(const uint8_t *data,size_t size) {
  for(size_t i=0;i+3<size;++i) if(!data[i]&&!data[i+1]&&data[i+2]==1&&(data[i+3]&31)==5)return true;
  return false;
 }
 void ClearLocked(){queue_.clear();queued_bytes_=0;history_.clear();history_bytes_=0;replayable_=false;need_key_=false;catching_up_=false;}
 /* Access units since the last keyframe, so a rebuilt decoder can start from
  * that keyframe: the sender does not repeat it. Two minutes of them, because
  * a photo may be watched for long; frames of a still picture are tiny. */
 void RememberLocked(const Packet &p) {
  bool key=HasIdr(&p.bytes[0],p.bytes.size());
  if(key){history_.clear();history_bytes_=0;replayable_=true;}
  if(!replayable_)return;
  /* Longer than that: keep the keyframe and the newer half. A decoder started
   * from it shows brief artefacts; without any keyframe it froze for good. */
  while(history_.size()>1&&(history_.size()>=3600||history_bytes_+p.bytes.size()>24U*1024U*1024U)){
   size_t half=history_.size()/2;
   for(size_t i=1;i<=half;++i)history_bytes_-=history_[i].bytes.size();
   history_.erase(history_.begin()+1,history_.begin()+1+half);
  }
  history_.push_back(p);history_bytes_+=p.bytes.size();
 }
 /* A decoder that stopped answering, for example after a long pause. Only
  * when the stream can be replayed: otherwise a new one could show nothing. */
 /* Frames given to the decoder since its last picture. One that holds some back
  * still gives a picture for each. Leaving Photos may bring only a few frames
  * before the screen is still again, so a few without a picture are too many. */
 bool Overdue() {return fed_>(!pictures_?30U:switched_?3U:16U);}
 bool Stuck() {
  double now=pp::Module::Get()->core()->GetTimeTicks();bool replayable;
  /* One that has shown pictures answers in milliseconds; a new one may be slow. */
  if(!((decoding_&&now-decode_at_>(pictures_?1:2))||(painting_&&now-paint_at_>2)||(Overdue()&&now-picture_at_>1)))return false;
  pthread_mutex_lock(&mutex_);replayable=replayable_;pthread_mutex_unlock(&mutex_);
  return replayable;
 }
 /* Frames alone cannot trigger that check: after a swipe to the next photo the
  * sender is silent again. So it runs for as long as an answer is due. */
 void Check(int32_t result) {
  checking_=false;
  if(result==PP_ERROR_ABORTED||!ready_||(Stuck()&&Rebuild(0)))return;
  if(decoding_||painting_||Overdue())CheckLater();
 }
 void CheckLater() {
  if(checking_)return;
  checking_=true;pp::Module::Get()->core()->CallOnMainThread(500,callbacks_.NewCallback(&VideoHost::Check));
 }
 /* Recreate the decoder with the current parameter sets and replay the stream
  * from its keyframe. False when this keeps failing. */
 bool Rebuild(int code) {
  bool posted=false;double now=pp::Module::Get()->core()->GetTimeTicks();
  if(now-rebuilt_at_>10)rebuilds_=0; /* the last one helped */
  if(current_config_.empty()||rebuilds_>=4)return false;
  pthread_mutex_lock(&mutex_);
  if(enabled_&&!closing_) {
   try {
    if(!configure_) {
     config_=current_config_;configure_=true;
     if(replayable_){queue_=history_;queued_bytes_=history_bytes_;catching_up_=true;}
     else if(!airtizen_software_video()){
      /* Without its keyframe the stream only makes a new decoder fail again. */
      queue_.clear();queued_bytes_=0;need_key_=true;
     }
    }
    /* The TV may still be freeing the last decoder: wait longer each time. */
    rebuild_=true;posted=true;PostLocked(rebuilds_*500);
   }catch(const std::bad_alloc&){posted=false;}
  }
  pthread_mutex_unlock(&mutex_);
  if(posted){++rebuilds_;rebuilt_at_=now;ready_=false;Message("rebuild",code);}
  return posted;
 }
 void PostLocked(int delay=0){if(!posted_){posted_=true;pp::Module::Get()->core()->CallOnMainThread(delay,dispatch_.NewCallback(&VideoHost::Pump));}}
 void Message(const char *state,int code=0) {
  char text[512];size_t queued;pthread_mutex_lock(&mutex_);queued=queue_.size();pthread_mutex_unlock(&mutex_);
  snprintf(text,sizeof(text),"{\"type\":\"airtizen-native-video\",\"state\":\"%s\",\"code\":%d,\"frames\":%u,\"droppedPictures\":%u,\"queuedFrames\":%u,\"lastMs\":%.3f,\"averageMs\":%.3f,\"decoded\":%u,\"pictures\":%u,\"ready\":%d,\"decoding\":%d,\"painting\":%d}",state,code,frames_,dropped_,(unsigned)queued,last_ms_,frames_?sum_ms_/frames_:0,decoded_,pictures_,(int)ready_,(int)decoding_,(int)painting_);
  instance_->PostMessage(pp::Var(text));
 }
 void Error(int code) {if(Rebuild(code))return;pthread_mutex_lock(&mutex_);failed_=true;queue_.clear();queued_bytes_=0;pthread_mutex_unlock(&mutex_);ready_=false;Message("error",code);}
 /* Destroying the decoder or its graphics context while the TV still shows or
  * decodes one of its pictures can hang the whole app. Stop feeding it, hand
  * back every picture, and close only once nothing is in flight (at most half
  * a second, for a decoder that no longer answers). True: not ready to close. */
 bool Drain() {
  if(!open_)return false;
  ready_=false;draining_=true;
  if(pending_){pending_=false;decoder_.RecyclePicture(next_picture_);++dropped_;}
  if((painting_||decoding_||kept_)&&drain_waits_<25) {
   ++drain_waits_;pp::Module::Get()->core()->CallOnMainThread(20,dispatch_.NewCallback(&VideoHost::Pump));return true;
  }
  return false;
 }
 /* The idle time after a stop is over; a new session cancels this. */
 void Release(int32_t result,uint32_t token) {
  if(result==PP_ERROR_ABORTED||token!=park_token_||!parked_||closing_)return;
  if((painting_||decoding_||kept_)&&drain_waits_<25){++drain_waits_;pp::Module::Get()->core()->CallOnMainThread(20,dispatch_.NewCallback(&VideoHost::Release,token));return;}
  CloseDecoder();rebuilds_=0;current_config_.clear();Message("idle");
 }
 void CloseDecoder() {
  callbacks_.CancelAll();draining_=false;drain_waits_=0;waiting_=false;parked_=false;++park_token_;
  if(!open_)return;
  Message("closing");
  open_=false;ready_=false;starting_=checking_=false;decoding_=false;painting_=false;pending_=false;kept_=false;
  decoder_=pp::VideoDecoder();instance_->BindGraphics(pp::Graphics3D());graphics_=pp::Graphics3D();program_=target_=buffer_=0;
  Message("closed");
 }
 void Pump(int32_t=0) {
  std::vector<uint8_t> config;bool reset=false,configure=false,failed=false,enabled=false;
  pthread_mutex_lock(&mutex_);posted_=false;
  if(closing_){pthread_mutex_unlock(&mutex_);return;}
  enabled=enabled_;reset=reset_;reset_=false;configure=configure_;configure_=false;failed=failed_;
  bool rebuild=rebuild_;rebuild_=false;
  if(configure)config=config_;
  pthread_mutex_unlock(&mutex_);
  if(reset&&enabled&&!configure&&open_&&!parked_) {
   /* The sender stopped. Destroying a decoder that worked a moment ago can
    * hang the TV app, so the page hides the picture now and the decoder goes
    * once it has been idle for a while. */
   Drain();parked_=true;drain_waits_=0;Message("parked");
   pp::Module::Get()->core()->CallOnMainThread(3000,dispatch_.NewCallback(&VideoHost::Release,++park_token_));return;
  }
  if(reset&&enabled&&!configure&&parked_)return;
  bool wait=false;
  if(configure&&parked_&&!rebuild) {
   /* A new session soon after a stop: go on with the same decoder. */
   wait=Drain();
   if(!wait){parked_=false;++park_token_;draining_=false;drain_waits_=0;ready_=!starting_;frames_=0;sum_ms_=0;current_config_.clear(); /* so that Watch checks it */}
  }
  /* Changes in quick succession while the decoder still starts: it takes the
   * newest parameter sets first (config_), so it need not be replaced. */
  if(configure&&starting_&&!rebuild&&!reset&&enabled&&pp::Module::Get()->core()->GetTimeTicks()-picture_at_<3){current_config_=config;return;}
  if(wait||((reset||!enabled||(configure&&(rebuild||!ready_)))&&Drain())) {
   /* Try again shortly with the same request, unless a newer one came in. */
   pthread_mutex_lock(&mutex_);
   if(reset&&!configure_)reset_=true;
   if(configure&&!reset_){configure_=true;rebuild_=rebuild_||rebuild;}
   pthread_mutex_unlock(&mutex_);return;
  }
  if(reset||!enabled){CloseDecoder();rebuilds_=0;current_config_.clear();Message("idle");return;}
  if(failed){Error(PP_ERROR_NOMEMORY);return;}
  /* New SPS/PPS while the decoder runs (iOS sends them on rotation or a
   * resolution change, e.g. opening photos): the running decoder takes them
   * in-band. Tearing it down each time made the TV create hardware decoders
   * faster than it frees them, and mirroring froze. If the decoder fails or
   * shows no picture of the new stream (see Watch), it is rebuilt. Each change
   * may be repaired anew: photos bring many, with few frames in between. */
  if(configure && ready_ && !rebuild){
   if(config!=current_config_){
    current_config_.swap(config);switched_=replayed_=false;switch_id_=next_id_+1;rebuilds_=0;picture_at_=pp::Module::Get()->core()->GetTimeTicks();fed_=0;
    pp::Module::Get()->core()->CallOnMainThread(1000,callbacks_.NewCallback(&VideoHost::Watch,++switch_token_));
   }
   configure=false;
  }
  if(configure){
   current_config_=config;switched_=true;picture_at_=pp::Module::Get()->core()->GetTimeTicks();fed_=0;
   CloseDecoder();frames_=dropped_=0;sum_ms_=last_ms_=0;decoded_=pictures_=0;heartbeats_=0;
   open_=true;
   gl_=static_cast<const PPB_OpenGLES2*>(pp::Module::Get()->GetBrowserInterface(PPB_OPENGLES2_INTERFACE));
   if(!gl_){Error(PP_ERROR_NOINTERFACE);return;}
   int32_t attributes[]={PP_GRAPHICS3DATTRIB_ALPHA_SIZE,0,PP_GRAPHICS3DATTRIB_DEPTH_SIZE,0,PP_GRAPHICS3DATTRIB_STENCIL_SIZE,0,PP_GRAPHICS3DATTRIB_WIDTH,1920,PP_GRAPHICS3DATTRIB_HEIGHT,1080,PP_GRAPHICS3DATTRIB_NONE};
   graphics_=pp::Graphics3D(instance_,attributes);
   if(graphics_.is_null()||!instance_->BindGraphics(graphics_)){Error(PP_ERROR_FAILED);return;}
   static const float vertices[]={-1,-1,-1,1,1,-1,1,1, 0,1,0,0,1,1,1,0};
   PP_Resource c=graphics_.pp_resource();gl_->GenBuffers(c,1,&buffer_);gl_->BindBuffer(c,GL_ARRAY_BUFFER,buffer_);gl_->BufferData(c,GL_ARRAY_BUFFER,sizeof(vertices),vertices,GL_STATIC_DRAW);
   decoder_=pp::VideoDecoder(instance_);if(decoder_.is_null()){Error(PP_ERROR_NOINTERFACE);return;}
   decoder_.Initialize(graphics_,PP_VIDEOPROFILE_H264HIGH,airtizen_software_video()?PP_HARDWAREACCELERATION_WITHFALLBACK:PP_HARDWAREACCELERATION_ONLY,0,callbacks_.NewCallback(&VideoHost::Initialized));starting_=true;
   Message("initializing");
   pp::Module::Get()->core()->CallOnMainThread(2000,callbacks_.NewCallback(&VideoHost::Heartbeat));return;
  }
  if(ready_&&Stuck()&&Rebuild(0))return;
  if(!ready_||decoding_)return;
  Packet packet;
  pthread_mutex_lock(&mutex_);
  if(!config_.empty()){packet.bytes.swap(config_);packet.received=pp::Module::Get()->core()->GetTimeTicks();}
  else if(!queue_.empty()){packet=queue_.front();queued_bytes_-=packet.bytes.size();queue_.pop_front();}
  pthread_mutex_unlock(&mutex_);
  if(packet.bytes.empty())return;
  double now=pp::Module::Get()->core()->GetTimeTicks();
  if(now-decode_at_>0.5)picture_at_=now; /* after a pause, the next picture is due from now */
  decoding_=true;decode_at_=now;CheckLater();++fed_;uint32_t id=++next_id_;received_[id%128]=packet.received;
  decoder_.Decode(id,(uint32_t)packet.bytes.size(),&packet.bytes[0],callbacks_.NewCallback(&VideoHost::Decoded));
 }
 void Initialized(int32_t result) {
  starting_=false;if(result!=PP_OK){Error(result);return;}ready_=true;Message("decoder-ready");
  decoder_.GetPicture(callbacks_.NewCallbackWithOutput(&VideoHost::Picture));Pump();
 }
 void Decoded(int32_t result) {decoding_=false;if(result==PP_ERROR_ABORTED||draining_)return;if(result!=PP_OK){Error(result);return;}if(++decoded_<=3)Message("decoded");Pump();}
 void Picture(int32_t result,PP_VideoPicture picture) {
  if(result==PP_ERROR_ABORTED)return;
  if(draining_){if(result==PP_OK){decoder_.RecyclePicture(picture);decoder_.GetPicture(callbacks_.NewCallbackWithOutput(&VideoHost::Picture));}return;}
  if(result!=PP_OK){Error(result);return;}
  picture_at_=pp::Module::Get()->core()->GetTimeTicks();fed_=0;
  /* Pictures of the old stream may still follow the switch. */
  if(!switched_&&picture.decode_id>switch_id_){switched_=true;Message("switched");}
  if(++pictures_<=2)Message("picture");
  /* A rebuilt decoder runs through the past first: show only where it ends. */
  pthread_mutex_lock(&mutex_);if(queue_.size()<=30)catching_up_=false;bool past=catching_up_;pthread_mutex_unlock(&mutex_);
  if(past){decoder_.RecyclePicture(picture);decoder_.GetPicture(callbacks_.NewCallbackWithOutput(&VideoHost::Picture));return;}
  if(pending_){decoder_.RecyclePicture(next_picture_);++dropped_;}
  next_picture_=picture;pending_=true;PaintNext();
  if(ready_)decoder_.GetPicture(callbacks_.NewCallbackWithOutput(&VideoHost::Picture));
 }
 void Watch(int32_t result,uint32_t token) {
  if(result==PP_ERROR_ABORTED||token!=switch_token_||!ready_||switched_)return;
  /* No picture of the new stream after 1 s. Its keyframe may still be on the
   * way: wait. A still photo is one frame, which a decoder may hold back until
   * the next: send it the stream again. Only then replace the decoder. */
  bool replayable;
  pthread_mutex_lock(&mutex_);replayable=replayable_;
  if(replayable&&!replayed_) try {
   queue_=history_;queued_bytes_=history_bytes_;config_=current_config_;PostLocked();
  }catch(const std::bad_alloc&){}
  pthread_mutex_unlock(&mutex_);
  if(replayable&&replayed_){Rebuild(0);return;}
  if(replayable){replayed_=true;Message("replay");}
  pp::Module::Get()->core()->CallOnMainThread(1000,callbacks_.NewCallback(&VideoHost::Watch,token));
 }
 /* Diagnostics while no frame has been shown: which stage is stuck. */
 void Heartbeat(int32_t result) {
  if(result==PP_ERROR_ABORTED||frames_||closing_)return;
  Message("waiting");
  /* The TV never answered the start of this decoder: try another one. */
  if(starting_&&heartbeats_&&!airtizen_software_video()&&Rebuild(0))return;
  if(++heartbeats_<10)pp::Module::Get()->core()->CallOnMainThread(2000,callbacks_.NewCallback(&VideoHost::Heartbeat));
 }
 bool Program(GLenum target) {
  if(program_&&target_==target)return true;
  PP_Resource c=graphics_.pp_resource();if(program_)gl_->DeleteProgram(c,program_);
  const char *vertex="attribute vec2 p;attribute vec2 t;uniform vec2 scale;uniform vec2 offset;varying vec2 uv;void main(){gl_Position=vec4(p,0.,1.);uv=offset+t*scale;}";
  const char *fragment2d="precision mediump float;varying vec2 uv;uniform sampler2D tex;void main(){gl_FragColor=texture2D(tex,uv);}";
  const char *fragmentExternal="#extension GL_OES_EGL_image_external : require\nprecision mediump float;varying vec2 uv;uniform samplerExternalOES tex;void main(){gl_FragColor=texture2D(tex,uv);}";
  const char *fragmentRect="#extension GL_ARB_texture_rectangle : require\nprecision mediump float;varying vec2 uv;uniform sampler2DRect tex;void main(){gl_FragColor=texture2DRect(tex,uv);}";
  const char *sources[]={vertex,target==GL_TEXTURE_EXTERNAL_OES?fragmentExternal:target==GL_TEXTURE_RECTANGLE_ARB?fragmentRect:fragment2d};
  program_=gl_->CreateProgram(c);
  for(int i=0;i<2;++i){GLuint shader=gl_->CreateShader(c,i?GL_FRAGMENT_SHADER:GL_VERTEX_SHADER);gl_->ShaderSource(c,shader,1,sources+i,NULL);gl_->CompileShader(c,shader);GLint ok=0;gl_->GetShaderiv(c,shader,GL_COMPILE_STATUS,&ok);if(!ok){gl_->DeleteShader(c,shader);Error(PP_ERROR_FAILED);return false;}gl_->AttachShader(c,program_,shader);gl_->DeleteShader(c,shader);}
  gl_->LinkProgram(c,program_);GLint linked=0;gl_->GetProgramiv(c,program_,GL_LINK_STATUS,&linked);if(!linked){Error(PP_ERROR_FAILED);return false;}
  gl_->UseProgram(c,program_);gl_->BindBuffer(c,GL_ARRAY_BUFFER,buffer_);
  GLint p=gl_->GetAttribLocation(c,program_,"p"),t=gl_->GetAttribLocation(c,program_,"t");
  gl_->EnableVertexAttribArray(c,p);gl_->VertexAttribPointer(c,p,2,GL_FLOAT,GL_FALSE,0,NULL);
  gl_->EnableVertexAttribArray(c,t);gl_->VertexAttribPointer(c,t,2,GL_FLOAT,GL_FALSE,0,reinterpret_cast<void*>(8*sizeof(float)));
  gl_->Uniform1i(c,gl_->GetUniformLocation(c,program_,"tex"),0);target_=target;
  scale_=gl_->GetUniformLocation(c,program_,"scale");offset_=gl_->GetUniformLocation(c,program_,"offset");return true;
 }
 void Paint(const PP_VideoPicture& picture) {
  if(!Program(picture.texture_target)){decoder_.RecyclePicture(picture);return;}
  int width=picture.visible_rect.size.width,height=picture.visible_rect.size.height;
  if(width<=0||height<=0||picture.texture_size.width<=0||picture.texture_size.height<=0){decoder_.RecyclePicture(picture);Error(PP_ERROR_BADARGUMENT);return;}
  PP_Resource c=graphics_.pp_resource();gl_->UseProgram(c,program_);
  float sx=(float)width/picture.texture_size.width,sy=(float)height/picture.texture_size.height;
  float ox=(float)picture.visible_rect.point.x/picture.texture_size.width,oy=(float)picture.visible_rect.point.y/picture.texture_size.height;
  if(picture.texture_target==GL_TEXTURE_RECTANGLE_ARB){sx=width;sy=height;ox=picture.visible_rect.point.x;oy=picture.visible_rect.point.y;}
  int w,h;float visible;Layout(width,height,fit_,&w,&h,&visible);
  oy+=sy*(1-visible)/2;sy*=visible;
  gl_->Uniform2f(c,scale_,sx,sy);gl_->Uniform2f(c,offset_,ox,oy);
  /* Every frame clears and checks for errors (as in 2.4.0): with either
   * skipped, the TV showed one or two mirrored frames and then froze. */
  gl_->Viewport(c,0,0,1920,1080);gl_->ClearColor(c,0,0,0,1);gl_->Clear(c,GL_COLOR_BUFFER_BIT);
  gl_->Viewport(c,(1920-w)/2,(1080-h)/2,w,h);gl_->ActiveTexture(c,GL_TEXTURE0);gl_->BindTexture(c,picture.texture_target,picture.texture_id);gl_->DrawArrays(c,GL_TRIANGLE_STRIP,0,4);
  if(gl_->GetError(c)!=GL_NO_ERROR){decoder_.RecyclePicture(picture);Error(PP_ERROR_FAILED);return;}
  painting_=true;paint_at_=pp::Module::Get()->core()->GetTimeTicks();current_picture_=picture;graphics_.SwapBuffers(callbacks_.NewCallback(&VideoHost::Painted));
 }
 /* The swap is reported when the page has the frame, but the GPU may still be
  * reading the picture. This API has no fence, and the TV's decoder writes to a
  * returned picture at once: the screen then mixed two frames, with green where
  * the colours were missing. So a picture goes back one swap later, or after
  * 50 ms: a decoder that waits for this one must not wait for ever. */
 void Keep(const PP_VideoPicture *picture) {
  PP_VideoPicture last=kept_picture_;bool back=kept_;
  kept_=picture!=NULL;
  if(picture){kept_picture_=*picture;pp::Module::Get()->core()->CallOnMainThread(50,callbacks_.NewCallback(&VideoHost::Kept,++kept_id_));}
  if(back)decoder_.RecyclePicture(last);
 }
 void Kept(int32_t result,uint32_t id) {if(result!=PP_ERROR_ABORTED&&kept_&&id==kept_id_)Keep(NULL);}
 void Painted(int32_t result) {
  painting_=false;if(result==PP_ERROR_ABORTED)return;if(draining_){Keep(&current_picture_);return;}if(result!=PP_OK){Error(result);return;}
  last_ms_=1000*(pp::Module::Get()->core()->GetTimeTicks()-received_[current_picture_.decode_id%128]);sum_ms_+=last_ms_;++frames_;if(frames_==60)rebuilds_=0;
  Keep(&current_picture_);if(frames_==1||frames_%30==0)Message("playing");
  painted_at_=pp::Module::Get()->core()->GetTimeTicks();PaintNext();
 }
 /* Paint the newest picture, but not before the pause since the last one. */
 void PaintNext() {
  if(!pending_||painting_||waiting_||draining_)return;
  double left=painted_at_+pace_-pp::Module::Get()->core()->GetTimeTicks();
  if(left>0.001&&left<=1){waiting_=true;pp::Module::Get()->core()->CallOnMainThread((int32_t)(left*1000)+1,callbacks_.NewCallback(&VideoHost::PaintLater));return;}
  PP_VideoPicture next=next_picture_;pending_=false;Paint(next);
 }
 void PaintLater(int32_t result){waiting_=false;if(result!=PP_ERROR_ABORTED)PaintNext();}
 pp::Instance *instance_;pp::CompletionCallbackFactory<VideoHost> dispatch_,callbacks_;
 pthread_mutex_t mutex_;bool enabled_,closing_,posted_,configure_,reset_,failed_,ready_,decoding_,painting_,pending_;size_t queued_bytes_;
 std::deque<Packet> queue_,history_;std::vector<uint8_t> config_,current_config_;bool rebuild_,switched_,replayable_;size_t history_bytes_;uint32_t switch_token_,switch_id_;int rebuilds_;bool open_,draining_;int drain_waits_;bool waiting_;double pace_,painted_at_;Fit fit_;double decode_at_,paint_at_,picture_at_;uint32_t fed_,park_token_;bool parked_,starting_,replayed_,need_key_,checking_,catching_up_;double rebuilt_at_;pp::Graphics3D graphics_;pp::VideoDecoder decoder_;
 const PPB_OpenGLES2 *gl_;GLuint program_,target_,buffer_;GLint scale_,offset_;uint32_t next_id_,frames_,dropped_;double received_[128],last_ms_,sum_ms_;uint32_t decoded_,pictures_,heartbeats_;
 PP_VideoPicture current_picture_,next_picture_,kept_picture_;bool kept_;uint32_t kept_id_;
};
#endif
