/* Hardware H.264 mirroring presentation for Tizen 2.4 via Samsung ESPlayer.
 * Uses PPB_MediaPlayer_Samsung;1.0 + PPB_ESDataSource_Samsung;1.0 so 2016 TVs
 * without hardware PPB_VideoDecoder still decode 1080p in hardware.
 */
#ifndef AIRTIZEN_ES_VIDEO_HOST_H
#define AIRTIZEN_ES_VIDEO_HOST_H
#include <ppapi/c/pp_errors.h>
#include <ppapi/c/samsung/ppb_media_data_source_samsung.h>
#include <ppapi/c/samsung/ppb_media_player_samsung.h>
#include <ppapi/cpp/core.h>
#include <ppapi/cpp/instance.h>
#include <ppapi/cpp/module.h>
#include <ppapi/cpp/samsung/buffering_listener_samsung.h>
#include <ppapi/cpp/samsung/elementary_stream_listener_samsung.h>
#include <ppapi/cpp/samsung/es_data_source_samsung.h>
#include <ppapi/cpp/samsung/media_events_listener_samsung.h>
#include <ppapi/cpp/samsung/media_player_samsung.h>
#include <ppapi/cpp/var.h>
#include <ppapi/utility/completion_callback_factory.h>
#include <pthread.h>
#include <algorithm>
#include <deque>
#include <memory>
#include <new>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "airtizen_h264.h"
#include "video_host.h"

class EsVideoHost : public pp::MediaEventsListener_Samsung,
                    public pp::BufferingListener_Samsung,
                    public pp::ElementaryStreamListener_Samsung {
  struct Packet {
    std::vector<uint8_t> bytes;
    uint64_t src_pts_us;
    bool key;
  };
 public:
  typedef void (*FallbackFn)(void *, int);

  static bool Available() {
    pp::Module *m = pp::Module::Get();
    return m &&
           m->GetBrowserInterface(PPB_MEDIAPLAYER_SAMSUNG_INTERFACE_1_0) &&
           m->GetBrowserInterface(PPB_ESDATASOURCE_SAMSUNG_INTERFACE_1_0) &&
           m->GetBrowserInterface(PPB_ELEMENTARYSTREAM_SAMSUNG_INTERFACE_1_0) &&
           m->GetBrowserInterface(PPB_VIDEOELEMENTARYSTREAM_SAMSUNG_INTERFACE_1_0);
  }

  EsVideoHost(pp::Instance *instance, FallbackFn fallback, void *fallback_ctx)
      : instance_(instance),
        fallback_(fallback),
        fallback_ctx_(fallback_ctx),
        dispatch_(this),
        callbacks_(this),
        enabled_(false),
        shutting_down_(false),
        posted_(false),
        configure_(false),
        reset_(false),
        failed_(false),
        open_(false),
        closing_(false),
        pending_open_(false),
        rebuild_delay_(false),
        notify_fallback_(false),
        ever_played_(false),
        fallback_code_(0),
        rebuilds_(0),
        pause_attempts_(0),
        attached_(false),
        play_started_(false),
        buffering_(false),
        paused_refill_(false),
        pause_confirmed_(false),
        pause_supported_(true),
        need_(true),
        append_pending_(false),
        appending_(false),
        has_pts_(false),
        has_pos_(false),
        has_idr_(false),
        pending_is_primer_(false),
        queued_bytes_(0),
        raw_bytes_(0),
        pending_profile_(100),
        profile_(100),
        pending_width_(0),
        pending_height_(0),
        width_(0),
        height_(0),
        fit_(VideoHost::FIT_ZOOM),
        packets_(0),
        dropped_(0),
        prime_count_(0),
        heartbeats_(0),
        buffering_pct_(0),
        motion_streak_(0),
        pause_gen_(0),
        last_wall_(0),
        last_pts_(0),
        last_src_s_(0),
        pending_pts_(0),
        pending_src_s_(0),
        pending_wall_(0),
        pending_src_dt_(0),
        pending_wall_dt_(0),
        last_refill_(0),
        pause_start_(0),
        pause_base_pts_(0),
        pause_target_s_(0.80),
        submitted_(0),
        position_(0),
        pos_wall_(0),
        last_report_wall_(0),
        last_ms_(0),
        sum_ms_(0),
        ms_samples_(0) {
    pthread_mutex_init(&mutex_, NULL);
  }

  virtual ~EsVideoHost() {
    Shutdown();
    pthread_mutex_destroy(&mutex_);
  }

  void Enable(bool enabled) {
    pthread_mutex_lock(&mutex_);
    enabled_ = enabled;
    reset_ = true;
    configure_ = false;
    failed_ = false;
    ClearQueueLocked();
    pending_config_.clear();
    PostLocked();
    pthread_mutex_unlock(&mutex_);
  }

  void Configure(const uint8_t *data, size_t size) {
    if (!data || !size || size > 65536) return;
    uint8_t avcc[65536];
    unsigned prof = 0, w = 0, h = 0;
    size_t avcc_len = airtizen_h264_config_avcc(data, size, avcc, sizeof(avcc), &prof, &w, &h);
    pthread_mutex_lock(&mutex_);
    if (enabled_ && !shutting_down_) {
      if (!avcc_len) {
        failed_ = true;
        PostLocked();
      } else {
        try {
          pending_config_.assign(avcc, avcc + avcc_len);
          pending_profile_ = prof;
          pending_width_ = (int)w;
          pending_height_ = (int)h;
          ClearQueueLocked();
          configure_ = true;
          reset_ = false;
          failed_ = false;
          PostLocked();
        } catch (const std::bad_alloc &) {
          failed_ = true;
          PostLocked();
        }
      }
    }
    pthread_mutex_unlock(&mutex_);
  }

  void Frame(const uint8_t *data, size_t size, uint64_t pts_us) {
    if (!data || !size || size > 2U * 1024U * 1024U) return;
    std::vector<uint8_t> avcc;
    int is_key = 0;
    try {
      /* 3-byte start codes can expand to 4-byte AVCC lengths; reserve headroom. */
      avcc.resize(size + 256);
    } catch (const std::bad_alloc &) {
      return;
    }
    size_t avcc_len = airtizen_h264_annexb_to_avcc(data, size, &avcc[0], avcc.size(), &is_key);
    if (!avcc_len) return;
    avcc.resize(avcc_len);

    pthread_mutex_lock(&mutex_);
    if (enabled_ && !shutting_down_ && !failed_ && !reset_) {
      if (is_key) has_idr_ = true;
      if (has_idr_) {
        if (queue_.size() >= 300 || queued_bytes_ + avcc_len > 32U * 1024U * 1024U) {
          size_t keep = queue_.size(), first = 0;
          if (!is_key) {
            for (size_t i = queue_.size(); i-- > 1;) {
              if (queue_[i].key) { keep = i; break; }
            }
            /* iOS does not repeat its keyframe, so waiting for the next one would
             * freeze the picture. Keep an IDR the player has not had yet and go
             * on: brief artefacts beat a freeze. */
            if (keep == queue_.size() && queue_.front().key) first = 1;
          }
          for (size_t i = first; i < keep; ++i) queued_bytes_ -= queue_[i].bytes.size();
          queue_.erase(queue_.begin() + first, queue_.begin() + keep);
          dropped_ += (uint32_t)(keep - first);
        }
        try {
          Packet p;
          p.bytes.swap(avcc);
          p.src_pts_us = pts_us;
          p.key = is_key != 0;
          queue_.push_back(p);
          queued_bytes_ += p.bytes.size();
          RememberRawLocked(data, size, is_key != 0);
          PostLocked();
        } catch (const std::bad_alloc &) {
          failed_ = true;
          PostLocked();
        }
      }
    }
    pthread_mutex_unlock(&mutex_);
  }

  void Reset() {
    pthread_mutex_lock(&mutex_);
    reset_ = true;
    configure_ = false;
    ClearQueueLocked();
    pending_config_.clear();
    PostLocked();
    pthread_mutex_unlock(&mutex_);
  }

  void SetFit(VideoHost::Fit fit) {
    fit_ = fit;
    pp::Module::Get()->core()->CallOnMainThread(0, dispatch_.NewCallback(&EsVideoHost::ApplyDisplayRectCb));
  }

  void Shutdown() {
    pthread_mutex_lock(&mutex_);
    shutting_down_ = true;
    enabled_ = false;
    ClearQueueLocked();
    pthread_mutex_unlock(&mutex_);
    dispatch_.CancelAll();
    ReleasePlayer();
  }

  /* Copy retained avcC config + Annex-B frames since last IDR for software fallback. */
  void TakeReplay(std::vector<uint8_t> &avcc, std::deque<std::vector<uint8_t> > &frames) {
    pthread_mutex_lock(&mutex_);
    avcc = avcc_.empty() ? pending_config_ : avcc_;
    frames = raw_history_;
    pthread_mutex_unlock(&mutex_);
  }

  /* pp::ElementaryStreamListener_Samsung */
  virtual void OnNeedData(int32_t) {
    need_ = true;
    CheckPauseRefillDone();
    AppendNext();
  }
  virtual void OnEnoughData() { need_ = false; }
  virtual void OnSeekData(PP_TimeTicks) {
    need_ = true;
    CheckPauseRefillDone();
    AppendNext();
  }

  /* pp::MediaEventsListener_Samsung */
  virtual void OnTimeUpdate(PP_TimeTicks time) {
    if (!open_ || closing_) return;
    double now = pp::Module::Get()->core()->GetTimeTicks();
    position_ = time;
    pos_wall_ = now;
    has_pos_ = true;
    last_ms_ = (submitted_ - position_) * 1000.0;
    sum_ms_ += last_ms_;
    ++ms_samples_;
    if (last_ms_ >= 280.0 && !paused_refill_) pause_attempts_ = 0;
    if (play_started_ && (last_report_wall_ == 0.0 || now - last_report_wall_ >= 0.95)) {
      last_report_wall_ = now;
      Message("playing");
    }
  }
  virtual void OnEnded() {
    if (!open_ || closing_) return;
    Message("ended");
  }
  virtual void OnError(PP_MediaPlayerError error) {
    if (!open_ || closing_) return;
    Fail((int)error);
  }

  /* pp::BufferingListener_Samsung */
  virtual void OnBufferingStart() {
    if (!open_ || closing_) return;
    buffering_ = true;
    buffering_pct_ = 0;
    if (!play_started_) Message("buffering", 0);
  }
  virtual void OnBufferingProgress(uint32_t percent) {
    if (!open_ || closing_) return;
    buffering_pct_ = percent;
  }
  virtual void OnBufferingComplete() {
    if (!open_ || closing_) return;
    buffering_ = false;
    buffering_pct_ = 100;
    pos_wall_ = pp::Module::Get()->core()->GetTimeTicks();
    if (!play_started_) {
      play_started_ = true;
      pp::CompletionCallback cb = callbacks_.NewCallback(&EsVideoHost::PlayDone);
      cb.MayForce(player_.Play(cb));
      Message("playing");
    }
  }

 private:
  void ClearQueueLocked() {
    queue_.clear();
    queued_bytes_ = 0;
    raw_history_.clear();
    raw_bytes_ = 0;
    has_idr_ = false;
  }

  void RememberRawLocked(const uint8_t *data, size_t size, bool key) {
    if (key) {
      raw_history_.clear();
      raw_bytes_ = 0;
    }
    if (raw_history_.empty() && !key) return;
    if (raw_history_.size() >= 180 || raw_bytes_ + size > 12U * 1024U * 1024U) {
      raw_history_.clear();
      raw_bytes_ = 0;
      return;
    }
    raw_history_.push_back(std::vector<uint8_t>(data, data + size));
    raw_bytes_ += size;
  }

  void PostLocked() {
    if (!posted_) {
      posted_ = true;
      pp::Module::Get()->core()->CallOnMainThread(0, dispatch_.NewCallback(&EsVideoHost::Pump));
    }
  }

  void Message(const char *state, int code = 0) {
    char text[512];
    size_t queued = 0;
    pthread_mutex_lock(&mutex_);
    queued = queue_.size();
    pthread_mutex_unlock(&mutex_);
    double avg = ms_samples_ ? (sum_ms_ / ms_samples_) : last_ms_;
    snprintf(text, sizeof(text),
             "{\"type\":\"airtizen-native-video\",\"backend\":\"esplayer\",\"state\":\"%s\",\"code\":%d,"
             "\"frames\":%u,\"droppedPictures\":%u,\"queuedFrames\":%u,\"lastMs\":%.3f,\"averageMs\":%.3f,"
             "\"decoded\":%u,\"pictures\":%u,\"ready\":%d,\"decoding\":%d,\"painting\":%d,"
             "\"buffering\":%u,\"width\":%d,\"height\":%d}",
             state, code, play_started_ ? packets_ : 0U, dropped_, (unsigned)queued, last_ms_, avg,
             packets_, play_started_ ? packets_ : 0U, (int)attached_, (int)append_pending_,
             (int)play_started_, buffering_pct_, width_, height_);
    instance_->PostMessage(pp::Var(text));
  }

  void ReleasePlayer() {
    callbacks_.CancelAll();
    pp::MediaEventsListener_Samsung::AttachTo(NULL);
    pp::BufferingListener_Samsung::AttachTo(NULL);
    stream_.reset();
    source_.reset();
    player_ = pp::MediaPlayer_Samsung();
    open_ = false;
    closing_ = false;
    attached_ = false;
    play_started_ = false;
    buffering_ = false;
    paused_refill_ = false;
    pause_confirmed_ = false;
    need_ = true;
    append_pending_ = false;
    appending_ = false;
    has_pts_ = false;
    has_pos_ = false;
    prime_count_ = 0;
    heartbeats_ = 0;
    buffering_pct_ = 0;
    motion_streak_ = 0;
    last_refill_ = 0;
    pause_start_ = 0;
    pause_base_pts_ = 0;
    pause_attempts_ = 0;
    pending_packet_.bytes.clear();
    last_idr_.clear();
  }

  void ClosePlayer() {
    if (closing_) return;
    if (!open_ || player_.is_null()) {
      ReleasePlayer();
      return;
    }
    int32_t stop_timeout_ms = play_started_ ? 2500 : 1200;
    closing_ = true;
    attached_ = false;
    append_pending_ = false;
    paused_refill_ = false;
    pause_confirmed_ = false;
    callbacks_.CancelAll();
    pp::CompletionCallback cb = callbacks_.NewCallback(&EsVideoHost::Closed);
    cb.MayForce(player_.Stop(cb));
    if (closing_) {
      pp::Module::Get()->core()->CallOnMainThread(stop_timeout_ms, callbacks_.NewCallback(&EsVideoHost::Closed));
    }
  }

  void OpenPlayerCb(int32_t result) {
    if (result == PP_ERROR_ABORTED || shutting_down_ || open_ || closing_) return;
    OpenPlayer();
  }

  void Closed(int32_t) {
    if (!closing_) return;
    bool reopen = pending_open_ && !shutting_down_;
    bool delay = rebuild_delay_;
    bool do_fallback = notify_fallback_ && !shutting_down_;
    int code = fallback_code_;
    pending_open_ = false;
    rebuild_delay_ = false;
    notify_fallback_ = false;
    ReleasePlayer();
    if (do_fallback) {
      if (fallback_) fallback_(fallback_ctx_, code);
    } else if (reopen) {
      if (delay) {
        pp::Module::Get()->core()->CallOnMainThread(250, callbacks_.NewCallback(&EsVideoHost::OpenPlayerCb));
      } else {
        OpenPlayer();
      }
    } else if (!shutting_down_) {
      Message("idle");
    }
  }

  void SeedRebuildQueueLocked() {
    for (size_t i = queue_.size(); i-- > 0;) {
      if (queue_[i].key) {
        for (size_t j = 0; j < i; ++j) {
          queued_bytes_ -= queue_.front().bytes.size();
          queue_.pop_front();
        }
        has_idr_ = true;
        return;
      }
    }
    std::deque<Packet> seeded;
    size_t seeded_bytes = 0;
    if (!raw_history_.empty()) {
      for (size_t i = 0; i < raw_history_.size(); ++i) {
        const std::vector<uint8_t> &raw = raw_history_[i];
        std::vector<uint8_t> avcc(raw.size() + 256);
        int is_key = 0;
        size_t n = airtizen_h264_annexb_to_avcc(&raw[0], raw.size(), &avcc[0], avcc.size(), &is_key);
        if (!n) continue;
        avcc.resize(n);
        Packet p;
        p.bytes.swap(avcc);
        p.src_pts_us = (uint64_t)i * 33333ULL;
        p.key = is_key != 0;
        seeded_bytes += p.bytes.size();
        seeded.push_back(p);
      }
    } else if (!last_idr_.empty()) {
      Packet p;
      p.bytes = last_idr_;
      p.src_pts_us = 0;
      p.key = true;
      seeded_bytes = p.bytes.size();
      seeded.push_back(p);
      for (size_t i = 0; i < queue_.size() && seeded.size() < 300; ++i) {
        seeded_bytes += queue_[i].bytes.size();
        seeded.push_back(queue_[i]);
      }
    }
    if (!seeded.empty()) {
      queue_.swap(seeded);
      queued_bytes_ = seeded_bytes;
      has_idr_ = true;
    }
  }

  void Fail(int code, bool retry = true) {
    bool can_rebuild = retry && ((ever_played_ && rebuilds_ < 3) ||
                       (!ever_played_ && attached_ && code == PP_ERROR_TIMEDOUT && rebuilds_ < 2));
    if (can_rebuild && !avcc_.empty() && open_ && !closing_ && !shutting_down_) {
      ++rebuilds_;
      Message("es-rebuild", code);
      pthread_mutex_lock(&mutex_);
      try { SeedRebuildQueueLocked(); } catch (const std::bad_alloc &) {}
      pthread_mutex_unlock(&mutex_);
      pending_open_ = true;
      rebuild_delay_ = true;
      ClosePlayer();
      return;
    }
    pthread_mutex_lock(&mutex_);
    failed_ = true;
    enabled_ = false;
    pthread_mutex_unlock(&mutex_);
    Message("es-error", code);
    pending_open_ = false;
    rebuild_delay_ = false;
    if (open_ && !player_.is_null()) {
      notify_fallback_ = true;
      fallback_code_ = code;
      ClosePlayer();
    } else {
      ReleasePlayer();
      if (fallback_ && !shutting_down_) fallback_(fallback_ctx_, code);
    }
  }

  void ApplyDisplayRectCb(int32_t result) {
    if (result != PP_ERROR_ABORTED) ApplyDisplayRect();
  }

  void DisplayRectDone(int32_t) {
    /* Layout calls during state transitions must not kill hardware decoding. */
  }

  void ApplyDisplayRect() {
    if (!open_ || closing_ || player_.is_null() || width_ <= 0 || height_ <= 0) return;
    int w = 1920, h = 1080;
    float visible = 1.0f;
    /* The hardware plane cannot crop: zoom would stretch an iPad, so show it whole. */
    VideoHost::Layout(width_, height_, fit_ == VideoHost::FIT_ZOOM ? VideoHost::FIT_ORIGINAL : fit_, &w, &h, &visible);
    if (w < 16) w = 16;
    if (h < 16) h = 16;
    if (w > 1920) w = 1920;
    if (h > 1080) h = 1080;
    PP_Rect rect = {{(1920 - w) / 2, (1080 - h) / 2}, {w, h}};
    pp::CompletionCallback cb = callbacks_.NewCallback(&EsVideoHost::DisplayRectDone);
    cb.MayForce(player_.SetDisplayRect(rect, cb));
  }

  void OpenPlayer() {
    if (avcc_.empty() || width_ <= 0 || height_ <= 0) return;
    player_ = pp::MediaPlayer_Samsung(instance_);
    source_.reset(new pp::ESDataSource_Samsung(instance_));
    if (player_.is_null() || source_->is_null()) {
      Fail(PP_ERROR_NOINTERFACE);
      return;
    }
    pp::MediaEventsListener_Samsung::AttachTo(&player_);
    pp::BufferingListener_Samsung::AttachTo(&player_);
    open_ = true;
    closing_ = false;
    attached_ = false;
    play_started_ = false;
    buffering_ = true;
    paused_refill_ = false;
    pause_confirmed_ = false;
    need_ = true;
    append_pending_ = false;
    has_pts_ = false;
    has_pos_ = false;
    packets_ = 0;
    dropped_ = 0;
    prime_count_ = 0;
    heartbeats_ = 0;
    buffering_pct_ = 0;
    motion_streak_ = 0;
    last_wall_ = 0;
    last_pts_ = 0;
    last_src_s_ = 0;
    last_refill_ = 0;
    pause_start_ = 0;
    pause_base_pts_ = 0;
    pause_attempts_ = 0;
    pause_target_s_ = 0.80;
    submitted_ = 0;
    position_ = 0;
    pos_wall_ = 0;
    last_report_wall_ = 0;
    last_ms_ = 0;
    sum_ms_ = 0;
    ms_samples_ = 0;
    last_idr_.clear();

    pp::CompletionCallbackWithOutput<pp::VideoElementaryStream_Samsung> cb =
        callbacks_.NewCallbackWithOutput(&EsVideoHost::VideoAdded);
    cb.MayForce(source_->AddStream(cb, this));
    Message("initializing");
  }

  void VideoAdded(int32_t code, pp::VideoElementaryStream_Samsung stream) {
    if (code == PP_ERROR_ABORTED || closing_ || shutting_down_) return;
    if (code != PP_OK) { Fail(code); return; }
    stream.SetVideoCodecType(PP_VIDEOCODEC_TYPE_SAMSUNG_H264);
    stream.SetVideoCodecProfile(
        profile_ == 66 ? PP_VIDEOCODEC_PROFILE_SAMSUNG_H264_BASELINE :
        profile_ == 77 ? PP_VIDEOCODEC_PROFILE_SAMSUNG_H264_MAIN :
                         PP_VIDEOCODEC_PROFILE_SAMSUNG_H264_HIGH);
    PP_Size sz = {width_, height_};
    stream.SetVideoFrameSize(sz);
    stream.SetFrameRate(30, 1);
    stream.SetVideoFrameFormat(PP_VIDEOFRAME_FORMAT_SAMSUNG_I420);
    stream.SetCodecExtraData((uint32_t)avcc_.size(), &avcc_[0]);
    stream_.reset(new pp::VideoElementaryStream_Samsung(stream));
    pp::CompletionCallback cb = callbacks_.NewCallback(&EsVideoHost::Initialized);
    cb.MayForce(stream.InitializeDone(cb));
  }

  void Initialized(int32_t code) {
    if (code == PP_ERROR_ABORTED || closing_ || shutting_down_) return;
    if (code != PP_OK) { Fail(code); return; }
    ApplyDisplayRect();
    pp::CompletionCallback cb = callbacks_.NewCallback(&EsVideoHost::Attached);
    cb.MayForce(player_.AttachDataSource(*source_, cb));
  }

  void TrimStartupQueueLocked() {
    if (queue_.size() <= 16) return;
    size_t best_idr = 0;
    for (size_t i = queue_.size(); i-- > 1;) {
      if (queue_[i].key) {
        best_idr = i;
        break;
      }
    }
    for (size_t i = 0; i < best_idr; ++i) {
      queued_bytes_ -= queue_.front().bytes.size();
      queue_.pop_front();
    }
  }

  void Attached(int32_t code) {
    if (code == PP_ERROR_ABORTED || closing_ || shutting_down_) return;
    if (code != PP_OK) { Fail(code); return; }
    attached_ = true;
    pthread_mutex_lock(&mutex_);
    TrimStartupQueueLocked();
    pthread_mutex_unlock(&mutex_);
    Message("decoder-ready");
    pp::Module::Get()->core()->CallOnMainThread(2000, callbacks_.NewCallback(&EsVideoHost::Heartbeat));
    pp::Module::Get()->core()->CallOnMainThread(120, callbacks_.NewCallback(&EsVideoHost::PrimeCheck));
    CheckPauseRefillDone();
    AppendNext();
  }

  void PlayDone(int32_t code) {
    if (code == PP_ERROR_ABORTED || closing_ || shutting_down_) return;
    if (code != PP_OK) Fail(code);
  }

  void Heartbeat(int32_t result) {
    if (result == PP_ERROR_ABORTED || !open_ || closing_ || play_started_ || shutting_down_) return;
    Message("waiting");
    if (packets_ > 0) {
      ++heartbeats_;
      if ((buffering_pct_ == 0 && submitted_ >= 2.0 && heartbeats_ >= 2) || heartbeats_ >= 5) {
        Fail(PP_ERROR_TIMEDOUT);
        return;
      }
    }
    pp::Module::Get()->core()->CallOnMainThread(2000, callbacks_.NewCallback(&EsVideoHost::Heartbeat));
  }

  /* When mirroring starts on a static screen, iOS sends one IDR frame and
   * stops. Repeat that IDR at 30 fps only until initial buffering finishes so
   * the picture appears immediately rather than waiting for motion. */
  void PrimeCheck(int32_t result) {
    if (result == PP_ERROR_ABORTED || !open_ || closing_ || play_started_ || shutting_down_) return;
    if (attached_ && packets_ > 0 && !last_idr_.empty() && need_ && !append_pending_ && prime_count_ < 60) {
      double now = pp::Module::Get()->core()->GetTimeTicks();
      bool empty = false;
      pthread_mutex_lock(&mutex_);
      empty = queue_.empty();
      pthread_mutex_unlock(&mutex_);
      if (empty && now - last_wall_ >= 0.10) {
        Packet primer;
        primer.bytes = last_idr_;
        primer.src_pts_us = 0;
        primer.key = true;
        ++prime_count_;
        SubmitPacket(primer, true, 0);
      }
    }
    pp::Module::Get()->core()->CallOnMainThread(100, callbacks_.NewCallback(&EsVideoHost::PrimeCheck));
  }

  void StartPauseRefill(double now) {
    if (!open_ || closing_ || !play_started_ || buffering_ || paused_refill_ || !pause_supported_ || player_.is_null()) return;
    paused_refill_ = true;
    pause_confirmed_ = false;
    pause_start_ = now;
    pause_base_pts_ = submitted_;
    pause_target_s_ = pause_attempts_ == 0 ? 0.80 : 1.20;
    if (pause_attempts_ < 2) ++pause_attempts_;
    uint32_t gen = ++pause_gen_;
    pp::CompletionCallback cb = callbacks_.NewCallback(&EsVideoHost::PauseDone);
    cb.MayForce(player_.Pause(cb));
    int32_t timeout_ms = (int32_t)(pause_target_s_ * 1000.0) + 450;
    pp::Module::Get()->core()->CallOnMainThread(timeout_ms,
        callbacks_.NewCallback(&EsVideoHost::ResumeRefillTimeout, gen));
  }

  void PauseDone(int32_t code) {
    if (code == PP_ERROR_ABORTED || closing_ || shutting_down_) return;
    if (code != PP_OK) {
      pause_supported_ = false;
      paused_refill_ = false;
      pause_confirmed_ = false;
      last_refill_ = pp::Module::Get()->core()->GetTimeTicks();
      return;
    }
    if (!paused_refill_) return;
    pause_confirmed_ = true;
    pause_start_ = pp::Module::Get()->core()->GetTimeTicks();
    pause_base_pts_ = submitted_;
  }

  void ResumeRefillTimeout(int32_t result, uint32_t gen) {
    if (result == PP_ERROR_ABORTED || gen != pause_gen_) return;
    ResumeRefill();
  }

  void ResumeRefill() {
    if (!paused_refill_ || !open_ || closing_ || shutting_down_) return;
    paused_refill_ = false;
    pause_confirmed_ = false;
    last_refill_ = pp::Module::Get()->core()->GetTimeTicks();
    pos_wall_ = last_refill_;
    pp::CompletionCallback cb = callbacks_.NewCallback(&EsVideoHost::ResumeDone);
    cb.MayForce(player_.Play(cb));
    AppendNext();
  }

  void ResumeDone(int32_t code) {
    if (code == PP_ERROR_ABORTED || closing_ || shutting_down_) return;
    if (code != PP_OK) Fail(code);
  }

  void CheckPauseRefillDone() {
    if (!paused_refill_ || !pause_confirmed_) return;
    double now = pp::Module::Get()->core()->GetTimeTicks();
    size_t qsize = 0;
    pthread_mutex_lock(&mutex_);
    qsize = queue_.size();
    pthread_mutex_unlock(&mutex_);
    size_t target_q = pause_target_s_ > 1.0 ? 36U : 24U;
    if ((submitted_ - pause_base_pts_ >= pause_target_s_) ||
        qsize >= target_q ||
        (now - pause_start_ >= pause_target_s_ + 0.35)) {
      ResumeRefill();
    }
  }

  void ContinueAppend(int32_t result) {
    if (result != PP_ERROR_ABORTED) AppendNext();
  }

  void SubmitPacket(Packet &pkt, bool is_primer, size_t remaining_after) {
    static const double kDefaultDur = 1.0 / 30.0;
    static const double kLowLead = 0.22;
    static const double kMaxLead = 0.70;
    static const double kRefillCooldown = 3.0;
    static const double kCatchupStep = 0.008;

    double now = pp::Module::Get()->core()->GetTimeTicks();
    double src_s = (double)pkt.src_pts_us * 1e-6;
    double pts = 0.0;
    double dur = kDefaultDur;
    double src_dt = 0.0;
    double wall_dt = last_wall_ > 0.0 ? (now - last_wall_) : 0.0;

    if (!has_pts_) {
      pts = 0.0;
      dur = kDefaultDur;
    } else if (is_primer) {
      pts = last_pts_ + kDefaultDur;
      dur = kDefaultDur;
    } else if (!has_pos_ && remaining_after >= 12) {
      /* Drain startup backlog accumulated during OpenPlayer while keeping the
       * latest ~12 frames (~400 ms) at natural sender cadence. */
      pts = last_pts_ + kCatchupStep;
      dur = kCatchupStep;
    } else {
      src_dt = src_s - last_src_s_;
      if (src_dt <= 0.0 || src_dt > 0.25) {
        /* Pause, static photo, or clip change: keep timestamps contiguous so
         * static images render immediately and video wakes ESPlayer cleanly. */
        dur = kDefaultDur;
        pts = std::max(last_pts_ + kDefaultDur, position_ + kDefaultDur);
      } else {
        double step = src_dt;
        dur = std::min(0.10, std::max(0.015, step));
        pts = std::max(last_pts_ + step, position_ + step);
        if (play_started_ && has_pos_ && !buffering_ && !paused_refill_ &&
            remaining_after == 0 && (now - pos_wall_ < 1.5)) {
          double est_pos = position_ + std::max(0.0, now - pos_wall_);
          if (est_pos > submitted_) est_pos = submitted_;
          double lead = pts - est_pos;
          if (lead < kLowLead && last_ms_ < 200.0 && motion_streak_ >= 6 &&
              wall_dt > 0.0 && wall_dt <= 0.09 && pause_supported_ &&
              (now - last_refill_ >= kRefillCooldown)) {
            /* Samsung Tizen 2.4 video-only ESPlayer snaps its clock across PTS
             * gaps when starved (~100-145 ms) and keeps advancing its clock if
             * frames are held while playing. Briefly Pause() ESPlayer so its
             * internal clock stops while ~800-1200 ms of contiguous frames fill
             * the hardware buffer, then Play() smoothly without PTS jumps. */
            StartPauseRefill(now);
          } else if (lead > kMaxLead && (now - last_refill_ >= kRefillCooldown)) {
            double trimmed = std::max(last_pts_ + 0.015, pts - 0.002);
            dur = std::max(0.015, trimmed - last_pts_);
            pts = trimmed;
          }
        }
      }
    }

    if (!is_primer && pkt.key) last_idr_ = pkt.bytes;
    pending_packet_.bytes.swap(pkt.bytes);
    pending_packet_.src_pts_us = pkt.src_pts_us;
    pending_packet_.key = pkt.key;
    pending_pts_ = pts;
    pending_src_s_ = src_s;
    pending_wall_ = now;
    pending_src_dt_ = src_dt;
    pending_wall_dt_ = wall_dt;
    pending_is_primer_ = is_primer;
    append_pending_ = true;

    PP_ESPacket es;
    memset(&es, 0, sizeof(es));
    es.pts = pts;
    es.dts = pts;
    es.duration = dur;
    es.is_key_frame = PP_FromBool(pending_packet_.key);
    es.size = (uint32_t)pending_packet_.bytes.size();
    es.buffer = &pending_packet_.bytes[0];

    pp::CompletionCallback cb = callbacks_.NewCallback(&EsVideoHost::Appended);
    int32_t res = stream_->AppendPacket(es, cb);
    if (res != PP_OK_COMPLETIONPENDING) cb.Run(res);
  }

  void AppendNext() {
    if (!open_ || closing_ || !attached_ || !stream_.get() || appending_) return;
    appending_ = true;
    for (int burst = 0; burst < 24 && open_ && !closing_ && attached_ && need_ && !append_pending_; ++burst) {
      Packet next;
      size_t remaining = 0;
      pthread_mutex_lock(&mutex_);
      if (!queue_.empty()) {
        next.bytes.swap(queue_.front().bytes);
        next.src_pts_us = queue_.front().src_pts_us;
        next.key = queue_.front().key;
        queued_bytes_ -= next.bytes.size();
        queue_.pop_front();
        remaining = queue_.size();
      }
      pthread_mutex_unlock(&mutex_);
      if (next.bytes.empty()) break;
      SubmitPacket(next, false, remaining);
      if (append_pending_) break;
    }
    bool more = false;
    if (open_ && !closing_ && attached_ && need_ && !append_pending_) {
      pthread_mutex_lock(&mutex_);
      more = !queue_.empty();
      pthread_mutex_unlock(&mutex_);
    }
    appending_ = false;
    if (more) {
      pp::Module::Get()->core()->CallOnMainThread(0, callbacks_.NewCallback(&EsVideoHost::ContinueAppend));
    }
  }

  void Appended(int32_t code) {
    if (code == PP_ERROR_ABORTED || closing_ || shutting_down_) {
      pending_packet_.bytes.clear();
      append_pending_ = false;
      return;
    }
    if (code == PP_ERROR_NOQUOTA) {
      pthread_mutex_lock(&mutex_);
      queued_bytes_ += pending_packet_.bytes.size();
      queue_.push_front(pending_packet_);
      pthread_mutex_unlock(&mutex_);
      pending_packet_.bytes.clear();
      append_pending_ = false;
      need_ = false;
      return;
    }
    pending_packet_.bytes.clear();
    append_pending_ = false;
    if (code != PP_OK) {
      Fail(code);
      return;
    }
    bool had_pts = has_pts_;
    has_pts_ = true;
    last_pts_ = pending_pts_;
    if (!pending_is_primer_) {
      last_src_s_ = pending_src_s_;
      if (had_pts && play_started_) {
        if (pending_src_dt_ > 0.0 && pending_src_dt_ <= 0.10 &&
            pending_wall_dt_ > 0.0 && pending_wall_dt_ <= 0.09) {
          ++motion_streak_;
        } else {
          motion_streak_ = 0;
        }
      }
    }
    last_wall_ = pending_wall_;
    submitted_ = pending_pts_;
    ++packets_;
    if (play_started_ && packets_ >= 60) {
      ever_played_ = true;
      /* More than a rebuild can replay at once, so a lasting error still ends in software. */
      if (packets_ >= 600) rebuilds_ = 0;
    }
    if (packets_ <= 3) Message("decoded");
    CheckPauseRefillDone();
    if (need_ && !appending_) AppendNext();
  }

  void Pump(int32_t = 0) {
    std::vector<uint8_t> new_avcc;
    unsigned new_profile = 100;
    int new_w = 0, new_h = 0;
    bool reset = false, configure = false, failed = false, enabled = false;

    pthread_mutex_lock(&mutex_);
    posted_ = false;
    if (shutting_down_) { pthread_mutex_unlock(&mutex_); return; }
    enabled = enabled_;
    reset = reset_;
    reset_ = false;
    configure = configure_;
    configure_ = false;
    failed = failed_;
    if (failed && !enabled) { pthread_mutex_unlock(&mutex_); return; } /* handed over to the software decoder */
    if (configure) {
      new_avcc = pending_config_;
      new_profile = pending_profile_;
      new_w = pending_width_;
      new_h = pending_height_;
    }
    pthread_mutex_unlock(&mutex_);

    if (reset || !enabled) {
      pending_open_ = false;
      rebuild_delay_ = false;
      rebuilds_ = 0;
      avcc_.clear();
      if (open_) ClosePlayer();
      else {
        callbacks_.CancelAll();
        Message("idle");
      }
      return;
    }
    if (failed) {
      Fail(PP_ERROR_BADARGUMENT, false); /* failed_ refuses all frames: a reopened player would stay empty */
      return;
    }
    if (configure) {
      if (open_ && !closing_ && avcc_ == new_avcc) {
        /* Same SPS/PPS: keep running seamlessly. */
      } else {
        avcc_.swap(new_avcc);
        profile_ = new_profile;
        width_ = new_w;
        height_ = new_h;
        rebuild_delay_ = false;
        rebuilds_ = 0;
        if (open_ || closing_) {
          pending_open_ = true;
          ClosePlayer();
        } else {
          callbacks_.CancelAll();
          OpenPlayer();
        }
        return;
      }
    }
    CheckPauseRefillDone();
    AppendNext();
  }

  pp::Instance *instance_;
  FallbackFn fallback_;
  void *fallback_ctx_;
  pp::CompletionCallbackFactory<EsVideoHost> dispatch_, callbacks_;
  pthread_mutex_t mutex_;
  bool enabled_, shutting_down_, posted_, configure_, reset_, failed_;
  bool open_, closing_, pending_open_, rebuild_delay_, notify_fallback_, ever_played_;
  int fallback_code_, rebuilds_, pause_attempts_;
  bool attached_, play_started_, buffering_, paused_refill_, pause_confirmed_, pause_supported_, need_, append_pending_, appending_;
  bool has_pts_, has_pos_, has_idr_, pending_is_primer_;
  std::deque<Packet> queue_;
  size_t queued_bytes_;
  std::deque<std::vector<uint8_t> > raw_history_;
  size_t raw_bytes_;
  std::vector<uint8_t> pending_config_, avcc_, last_idr_;
  unsigned pending_profile_, profile_;
  int pending_width_, pending_height_, width_, height_;
  VideoHost::Fit fit_;
  Packet pending_packet_;
  pp::MediaPlayer_Samsung player_;
  std::unique_ptr<pp::ESDataSource_Samsung> source_;
  std::unique_ptr<pp::VideoElementaryStream_Samsung> stream_;
  uint32_t packets_, dropped_, prime_count_, heartbeats_, buffering_pct_, motion_streak_, pause_gen_;
  double last_wall_, last_pts_, last_src_s_, pending_pts_, pending_src_s_, pending_wall_;
  double pending_src_dt_, pending_wall_dt_, last_refill_, pause_start_, pause_base_pts_, pause_target_s_;
  double submitted_, position_, pos_wall_, last_report_wall_;
  double last_ms_, sum_ms_;
  uint32_t ms_samples_;
};
#endif
