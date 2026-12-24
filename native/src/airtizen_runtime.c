#include "airtizen_runtime.h"
#include "airtizen_core.h"
#include "airtizen_eq.h"
#include "airtizen_bitstream.h"
#include "airtizen_testsignal.h"
#include "airtizen_mdns.h"
#include "airtizen_control_http.h"
#include "airtizen_json.h"
#include "airtizen_video.h"
#include "airtizen_playback.h"
#include "airtizen_photo.h"
#include "airtizen_metadata.h"
#include "airtizen_capabilities.h"
#include "airtizen_dacp.h"
#include "airtizen_dlna.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_started;
static char g_error[80];
static char g_receiver_name[49] = "AirTizen TV";
/* Each caller owns a separate status buffer; serializing never races a callback. */
static __thread char g_json[36864];

static int g_dlna_on = 1;
static int start_locked(const char *name) {
    int rc = 0;
    if (g_started) return 0;
    snprintf(g_receiver_name, sizeof(g_receiver_name), "%s", name);
    g_error[0] = 0;
    rc = airtizen_core_start(name);
    if (rc != 0) snprintf(g_error, sizeof(g_error), "raop_start_failed");
    else {
        rc = airtizen_mdns_start(name, NULL, 5000);
        if (rc != 0) {
            airtizen_core_stop();
            snprintf(g_error, sizeof(g_error), "%s", airtizen_mdns_last_error()[0] ? airtizen_mdns_last_error() : "mdns_start_failed");
        } else {
            char note[160]; struct in_addr address; g_started = 1;
            /* DLNA is extra: AirPlay keeps running when it cannot start. */
            if (g_dlna_on && (airtizen_mdns_address(&address) || airtizen_dlna_start(address))) airtizen_core_note("DLNA renderer not started");
            snprintf(note, sizeof(note), "Discovery profile=%s model=%s features=%s",
                airtizen_discovery_profile(), airtizen_discovery_model(), airtizen_discovery_features_txt());
            airtizen_core_note(note);
        }
    }
    return rc;
}
static void stop_locked(void) {
    if (g_started) { airtizen_dlna_stop(); airtizen_mdns_stop(); airtizen_core_stop(); airtizen_playback_stop(); airtizen_photo_reset(); g_started = 0; }
    g_error[0] = 0;
}
static int valid_name(const char *name) {
    size_t i;
    if (!name || !*name || strlen(name) > 48) return 0;
    for (i = 0; name[i]; ++i)
        if ((unsigned char)name[i] < 32 || (unsigned char)name[i] > 126 || name[i] == '.') return 0;
    return name[0] != ' ' && name[strlen(name) - 1] != ' ';
}
int airtizen_runtime_start(const char *device_name) {
    int rc;
    char name[49];
    pthread_mutex_lock(&g_lock);
    /* NULL keeps the current (possibly renamed) receiver name. */
    snprintf(name, sizeof(name), "%s", device_name && *device_name ? device_name : g_receiver_name);
    if (!valid_name(name)) { pthread_mutex_unlock(&g_lock); return -1; }
    rc = start_locked(name);
    pthread_mutex_unlock(&g_lock); return rc;
}
/* DLNA / UPnP renderer on or off; it follows the receiver while on. */
int airtizen_runtime_set_dlna(int on) {
    int rc = 0; struct in_addr address;
    pthread_mutex_lock(&g_lock);
    g_dlna_on = on;
    if (!on) airtizen_dlna_stop();
    else if (g_started && !airtizen_dlna_port()) rc = airtizen_mdns_address(&address) || airtizen_dlna_start(address) ? -1 : 0;
    pthread_mutex_unlock(&g_lock);
    return rc;
}
void airtizen_runtime_set_logging(int on) {
    pthread_mutex_lock(&g_lock); airtizen_core_set_logging(on); pthread_mutex_unlock(&g_lock);
}
int airtizen_runtime_rename(const char *name) {
    int rc = 0, was_started;
    if (!valid_name(name)) return -1;
    pthread_mutex_lock(&g_lock);
    if (strcmp(name, g_receiver_name)) {
        was_started = g_started;
        stop_locked(); /* goodbye for the old name, then advertise the new one */
        snprintf(g_receiver_name, sizeof(g_receiver_name), "%s", name);
        if (was_started) rc = start_locked(name);
    }
    pthread_mutex_unlock(&g_lock); return rc;
}
void airtizen_runtime_stop(void) {
    pthread_mutex_lock(&g_lock); stop_locked();
    pthread_mutex_unlock(&g_lock);
}
int airtizen_runtime_set_discovery_profile(const char *profile) {
    int was_started, rc;
    char name[49];
    if (!profile || (strcmp(profile, "native") && strcmp(profile, "uxplay-test"))) return -1;
    pthread_mutex_lock(&g_lock);
    if (!strcmp(profile, airtizen_discovery_profile())) { pthread_mutex_unlock(&g_lock); return 0; }
    was_started = g_started; memcpy(name, g_receiver_name, sizeof(name));
    stop_locked(); /* Old DNS goodbyes and HTTP workers finish before switching. */
    rc = airtizen_discovery_set_profile(profile);
    if (!rc && was_started) rc = start_locked(name);
    pthread_mutex_unlock(&g_lock); return rc;
}
/* mode 1: full; 0: lite (no log ring); 2: notify (lite without per-packet
 * counters, so it only changes when something visible changes). */
static const char *status_json_locked(int mode);
static const char *status_json(int mode) {
    const char *json;
    pthread_mutex_lock(&g_lock); json = status_json_locked(mode); pthread_mutex_unlock(&g_lock);
    return json;
}
const char *airtizen_runtime_status_json(void) { return status_json(1); }
/* Frequent UI polls: no log ring (the largest and costliest part to escape). */
const char *airtizen_runtime_status_lite_json(void) { return status_json(0); }
const char *airtizen_runtime_status_notify_json(void) {
    const char *json;
    /* Called on the browser main thread: never wait for a start/stop/rename,
     * which may itself wait for the main thread (audio device setup). */
    if (pthread_mutex_trylock(&g_lock)) return NULL;
    json = status_json_locked(2); pthread_mutex_unlock(&g_lock);
    return json;
}
static const char *status_json_locked(int mode) {
    int with_logs = mode == 1;
    airtizen_core_state state;
    int delay_us, crossover_hz, front_us, sub_us, polarity, levels[3];
    char test[96];
    airtizen_video_state video;
    airtizen_playback_state playback;
    airtizen_photo_state photo;
    airtizen_metadata_state metadata;
    char title[1540],artist[1540],album[1540];
    char receiver[300], device[800], error[800], audio[200], codec[128], mime[500], share_url[12300], logs[10000];
    int mdns;
    const char *airplay, *last_error;
    airtizen_core_snapshot(&state);
    airtizen_bitstream_tuning(&delay_us, &crossover_hz);
    airtizen_bitstream_alignment(&front_us, &sub_us, &polarity);
    airtizen_bitstream_get_levels(levels);
    airtizen_test_signal_json(test, sizeof(test));
    airtizen_video_snapshot(&video);
    airtizen_playback_snapshot(&playback);
    airtizen_photo_snapshot(&photo);
    airtizen_metadata_snapshot(&metadata);
    airtizen_json_quote(title,sizeof(title),metadata.title);airtizen_json_quote(artist,sizeof(artist),metadata.artist);airtizen_json_quote(album,sizeof(album),metadata.album);
    airtizen_json_quote(share_url,sizeof(share_url),playback.url);
    airtizen_json_quote(mime,sizeof(mime),video.mime);
    mdns = airtizen_mdns_is_running();
    airplay = g_error[0] ? "failed" : state.connected ? "connected" : g_started ? "advertising" : "offline";
    last_error = g_error[0] ? g_error : state.last_error;
    airtizen_json_quote(receiver, sizeof(receiver), g_receiver_name);
    airtizen_json_quote(device, sizeof(device), state.device);
    airtizen_json_quote(error, sizeof(error), last_error);
    airtizen_json_quote(audio, sizeof(audio), state.audio[0] ? state.audio : "closed");
    airtizen_json_quote(codec,sizeof(codec),state.codec[0] ? state.codec : "AAC-ELD");
    if (with_logs) airtizen_core_logs_json(logs, sizeof(logs)); else memcpy(logs, "[]", 3);
    snprintf(g_json, sizeof(g_json),
        "{\"ok\":true,\"service\":\"%s\",\"receiverName\":%s,"
        "\"discovery\":{\"profile\":\"%s\",\"model\":\"%s\",\"features\":\"%s\",\"implementedFeatures\":\"" AIRTIZEN_NATIVE_FEATURES_TXT "\",\"sourceVersion\":\"" AIRTIZEN_SOURCE_VERSION "\",\"experimental\":%s},"
        "\"capabilities\":{\"audio\":true,\"mirroring\":true,\"videoStreaming\":true,\"photos\":true,\"photoCaching\":true,\"slideshow\":false,\"drm\":false,\"productionReady\":false,\"audioOutput\":\"%s\"},"
        "\"protocols\":{\"airplay\":{\"enabled\":true,\"state\":\"%s\",\"discoverable\":%s,\"connected\":%s,\"device\":%s,\"lastError\":%s},\"dlna\":{\"enabled\":%s,\"running\":%s}},"
        "\"audio\":{\"state\":%s,\"sampleRate\":%u,\"bytesReceived\":%llu,\"volumeDb\":%.2f,\"volumeVersion\":%u,\"loudnessDb\":%.2f,\"gaps\":{\"underruns\":%lu,\"lost\":%lu,\"overflows\":%lu},\"output\":\"%s\",\"bitstream\":%s,\"rearDelayUs\":%d,\"crossoverHz\":%d,\"crossoverSlope\":%d,\"frontDelayUs\":%d,\"subDelayUs\":%d,\"rearInverted\":%s,\"subInverted\":%s,\"levels\":[%d,%d,%d],\"test\":%s,\"transition\":\"%s\"},\"remote\":{\"available\":%s},"
        "\"video\":{\"available\":%s,\"generation\":%u,\"start\":%llu,\"latest\":%llu,\"width\":%u,\"height\":%u,\"mime\":%s,\"framesReceived\":%llu},"
        "\"nowPlaying\":{\"title\":%s,\"artist\":%s,\"album\":%s,\"artwork\":%u,\"positionSamples\":%u,\"durationSamples\":%u},"
        "\"photo\":{\"active\":%s,\"generation\":%u,\"width\":%u,\"height\":%u,\"dissolve\":%s,\"ready\":%s,\"failed\":%s},"
        "\"playback\":{\"active\":%s,\"generation\":%u,\"command\":%u,\"url\":%s,\"fraction\":%.9g,\"start\":%.9g,\"rate\":%.9g,\"seek\":%.9g},"
        "\"status\":{\"mdns\":\"%s\",\"raop\":\"%s\",\"pair\":\"%s\",\"audio\":%s,\"connected\":%s,\"device\":%s,"
        "\"codec\":%s,\"output\":\"%s\",\"rate\":\"%u\",\"buffer\":\"adaptive\",\"detail\":\"%s\",\"lastError\":%s},\"logs\":%s}",
        g_started ? "running" : g_error[0] ? "failed" : "offline", receiver,
        airtizen_discovery_profile(), airtizen_discovery_model(), airtizen_discovery_features_txt(),
        !strcmp(airtizen_discovery_profile(), "uxplay-test") ? "true" : "false",
#if defined(__native_client__)
        "nacl",
#elif defined(__TIZEN__)
        "tizen",
#else
        "host_stub",
#endif
        airplay, mdns ? "true" : "false", state.connected ? "true" : "false", device, error,
        g_dlna_on ? "true" : "false", airtizen_dlna_port() ? "true" : "false",
        audio, state.sample_rate, mode == 2 ? 0ULL : (unsigned long long)state.audio_bytes, state.volume_db, state.volume_version, /* Pushed status (mode 2) leaves out values that change all the time: a
         * push follows only real changes. Polls and Diagnostics carry them. */
        mode == 2 ? 0.0 : airtizen_eq_loudness_gain_db(), mode == 2 ? 0UL : state.audio_underruns, mode == 2 ? 0UL : state.audio_lost, mode == 2 ? 0UL : state.audio_overflows, airtizen_bitstream_name(), state.bitstream ? "true" : "false", delay_us, crossover_hz, airtizen_bitstream_slope(), front_us, sub_us, polarity & 1 ? "true" : "false", polarity & 2 ? "true" : "false", levels[0], levels[1], levels[2], test, airtizen_core_transition() == AIRTIZEN_TRANSITION_FADE ? "fade" : airtizen_core_transition() ? "gapless" : "off", airtizen_dacp_available() ? "true" : "false",
        video.available ? "true" : "false",video.generation,(unsigned long long)video.start,mode == 2 ? 0ULL : (unsigned long long)video.latest,video.width,video.height,mime,mode == 2 ? 0ULL : (unsigned long long)state.video_frames,
        title,artist,album,metadata.artwork,metadata.progress,metadata.total,
        photo.active?"true":"false",photo.generation,photo.width,photo.height,photo.dissolve?"true":"false",photo.ready?"true":"false",photo.failed?"true":"false",
        playback.active ? "true" : "false",playback.generation,playback.command,share_url,playback.fraction,playback.start,playback.rate,playback.seek,
        mdns ? "advertising" : "offline", state.running ? "listening" : "offline", state.paired ? "verified" : "idle", audio,
        state.connected ? "true" : "false", device, codec, state.bitstream ? airtizen_bitstream_name() : "pcm", state.sample_rate,
        g_error[0] ? "Receiver startup failed. Open diagnostics." : g_started ? "Receiver running. Open AirPlay on your Apple device." : "Receiver stopped.", error, logs);
    return g_json;
}
#ifndef AIRTIZEN_RUNTIME_NO_MAIN
static volatile sig_atomic_t g_stop;
static void stop_signal(int sig) { (void)sig; g_stop = 1; }
int main(int argc, char **argv) {
    int rc;
    signal(SIGINT, stop_signal); signal(SIGTERM, stop_signal); signal(SIGPIPE, SIG_IGN);
    {const char *token=getenv("AIRTIZEN_CONTROL_TOKEN");if(token && airtizen_control_http_set_token(token)){fprintf(stderr,"invalid control token configuration\n");return 1;}}
    rc = airtizen_runtime_start(argc > 1 ? argv[1] : "AirTizen TV");
    if (rc != 0) { fprintf(stderr, "runtime start failed: %d\n", rc); return 1; }
    rc = airtizen_control_http_start(45110);
    if (rc != 0) { airtizen_runtime_stop(); fprintf(stderr, "control HTTP start failed: %d\n", rc); return 1; }
    puts(airtizen_runtime_status_json()); fflush(stdout);
    while (!g_stop) sleep(1);
    airtizen_control_http_stop(); airtizen_runtime_stop();
    return 0;
}
#endif
