/* Holds the mirrored picture back by a fixed time, for a TV whose sound comes
 * later than its picture. Without a delay everything passes straight through.
 * Times are set on arrival, so the rhythm of the frames stays as it was. */
#ifndef AIRTIZEN_VIDEO_DELAY_H
#define AIRTIZEN_VIDEO_DELAY_H
#include <ppapi/cpp/core.h>
#include <ppapi/cpp/module.h>
#include <ppapi/utility/completion_callback_factory.h>
#include <pthread.h>
#include <stdint.h>
#include <deque>
#include <new>
#include <vector>
class VideoDelay {
 struct Item {std::vector<uint8_t> bytes;uint64_t pts;bool config;double due;};
 public:
 typedef void (*Sink)(const uint8_t *data,size_t size,uint64_t pts,bool config);
 explicit VideoDelay(Sink sink):sink_(sink),callbacks_(this),delay_(0),bytes_(0),posted_(false) {pthread_mutex_init(&mutex_,NULL);}
 ~VideoDelay() {callbacks_.CancelAll();pthread_mutex_destroy(&mutex_);}
 void Set(double seconds) {
  pthread_mutex_lock(&mutex_);delay_=seconds;double latest=Now()+seconds;
  for(size_t i=0;i<items_.size();++i)if(items_[i].due>latest)items_[i].due=latest;
  DeliverLocked();pthread_mutex_unlock(&mutex_);
 }
 /* The sink runs under the lock, so that nothing overtakes a waiting frame. */
 void Put(const uint8_t *data,size_t size,uint64_t pts,bool config) {
  if(!data||!size)return;
  pthread_mutex_lock(&mutex_);
  if(delay_<=0&&items_.empty())sink_(data,size,pts,config);
  else try {
   items_.push_back(Item());Item &item=items_.back();item.pts=pts;item.config=config;item.due=Now()+delay_;
   item.bytes.assign(data,data+size);bytes_+=size;
   while(bytes_>32U*1024U*1024U)FrontLocked();
   if(!posted_)DeliverLocked();
  }catch(const std::bad_alloc&){if(!items_.empty()&&items_.back().bytes.empty())items_.pop_back();}
  pthread_mutex_unlock(&mutex_);
 }
 void Clear() {pthread_mutex_lock(&mutex_);items_.clear();bytes_=0;pthread_mutex_unlock(&mutex_);}
 private:
 static double Now() {return pp::Module::Get()->core()->GetTimeTicks();}
 void FrontLocked() {
  Item &item=items_.front();
  sink_(&item.bytes[0],item.bytes.size(),item.pts,item.config);
  bytes_-=item.bytes.size();items_.pop_front();
 }
 void DeliverLocked() {
  double now=Now();
  while(!items_.empty()&&items_.front().due<=now+0.001)FrontLocked();
  if(items_.empty()||posted_)return;
  posted_=true;pp::Module::Get()->core()->CallOnMainThread((int32_t)((items_.front().due-now)*1000)+1,callbacks_.NewCallback(&VideoDelay::Due));
 }
 void Due(int32_t) {pthread_mutex_lock(&mutex_);posted_=false;DeliverLocked();pthread_mutex_unlock(&mutex_);}
 Sink sink_;pp::CompletionCallbackFactory<VideoDelay> callbacks_;pthread_mutex_t mutex_;
 double delay_;std::deque<Item> items_;size_t bytes_;bool posted_;
};
#endif
