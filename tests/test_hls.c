/* YouTube-style AirPlay HLS: FCUP sequencing, master filtering, local URLs. */
#include "airtizen_hls.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *MASTER =
    "#EXTM3U\n"
    "#EXT-X-INDEPENDENT-SEGMENTS\n"
    "#EXT-X-MEDIA:URI=\"mlhls://localhost/itag/233/audio_en.m3u8\",TYPE=AUDIO,GROUP-ID=\"a1\",NAME=\"English\",LANGUAGE=\"en\",DEFAULT=YES,AUTOSELECT=YES\n"
    "#EXT-X-MEDIA:URI=\"mlhls://localhost/itag/233/audio_fr.m3u8\",TYPE=AUDIO,GROUP-ID=\"a1\",NAME=\"French\",LANGUAGE=\"fr\",DEFAULT=NO,AUTOSELECT=NO\n"
    "#EXT-X-MEDIA:URI=\"mlhls://localhost/subs/en.m3u8\",TYPE=SUBTITLES,GROUP-ID=\"s1\",NAME=\"English\",LANGUAGE=\"en\"\n"
    "#EXT-X-STREAM-INF:BANDWIDTH=4000000,CODECS=\"avc1.640028,mp4a.40.2\",RESOLUTION=1920x1080,AUDIO=\"a1\",SUBTITLES=\"s1\",FRAME-RATE=30\n"
    "mlhls://localhost/itag/137/video.m3u8\n"
    "#EXT-X-STREAM-INF:BANDWIDTH=9000000,CODECS=\"vp09.00.51.08,mp4a.40.2\",RESOLUTION=3840x2160,AUDIO=\"a1\",SUBTITLES=\"s1\"\n"
    "mlhls://localhost/itag/313/video.m3u8\n"
    "#EXT-X-STREAM-INF:BANDWIDTH=2000000,CODECS=\"av01.0.08M.08,mp4a.40.2\",RESOLUTION=1280x720,AUDIO=\"a1\"\n"
    "mlhls://localhost/itag/398/video.m3u8\n"
    "#EXT-X-STREAM-INF:BANDWIDTH=1500000,CODECS=\"avc1.4d401f,mp4a.40.2\",RESOLUTION=1280x720,AUDIO=\"a1\",SUBTITLES=\"s1\"\n"
    "mlhls://localhost/itag/136/video.m3u8\n"
    "#EXT-X-I-FRAME-STREAM-INF:BANDWIDTH=100000,URI=\"mlhls://localhost/iframe.m3u8\"\n";

static const char *CONDENSED =
    "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:5\n"
    "#YT-EXT-CONDENSED-URL:BASE-URI=\"https://rr1.googlevideo.com/videoplayback/id/abc\",PARAMS=\"begin,len,sq\",PREFIX=\"s/\"\n"
    "#EXT-X-MAP:URI=\"https://rr1.googlevideo.com/init.mp4\"\n"
    "#EXTINF:5.005,\ns/0/5005/1\n#EXTINF:5.005,\ns/5005/5005/2\n#EXT-X-ENDLIST\n";

static void answer(const char *expected, const char *body) {
    char url[2048]; unsigned id = 0;
    assert(airtizen_hls_take_request("session-1", url, sizeof(url), &id) == 1);
    assert(!strcmp(url, expected));
    assert(airtizen_hls_take_request("session-1", url, sizeof(url), &id) == 0); /* sent once */
    (void)body;
}

int main(void) {
    char *text, *master, url[2048]; unsigned id, generation; size_t size;
    const char *media_order[] = {"mlhls://localhost/itag/233/audio_en.m3u8", "mlhls://localhost/itag/137/video.m3u8", "mlhls://localhost/itag/136/video.m3u8"};
    unsigned i;

    /* Filtering keeps H.264 <= 1080p, one audio per group, no subtitles. */
    text = airtizen_hls_filter_master(MASTER);
    assert(text && strstr(text, "itag/137") && strstr(text, "itag/136"));
    assert(!strstr(text, "vp09") && !strstr(text, "av01") && !strstr(text, "I-FRAME"));
    assert(strstr(text, "audio_en") && !strstr(text, "audio_fr") && !strstr(text, "TYPE=SUBTITLES") && !strstr(text, "SUBTITLES=\"s1\""));
    free(text);

    /* Condensed YouTube URLs expand to full segment URLs. */
    text = airtizen_hls_expand_condensed(CONDENSED);
    assert(text);
    assert(strstr(text, "https://rr1.googlevideo.com/videoplayback/id/abc/begin/0/len/5005/sq/1\n"));
    assert(strstr(text, "https://rr1.googlevideo.com/videoplayback/id/abc/begin/5005/len/5005/sq/2\n"));
    assert(!strstr(text, "\ns/"));
    free(text);
    assert(airtizen_hls_expand_condensed("#EXTM3U\n#YT-EXT-CONDENSED-URL:BASE-URI=\"x\"\n#EXTINF:1,\ns/1\n") == NULL);

    /* Locations. */
    assert(airtizen_hls_is_fcup_location("mlhls://localhost/master.m3u8"));
    assert(!airtizen_hls_is_fcup_location("https://example.com/master.m3u8"));
    assert(airtizen_hls_begin("https://example.com/master.m3u8", "s", 0) < 0);

    /* Full FCUP sequence. */
    assert(airtizen_hls_begin("mlhls://localhost/master.m3u8", "session-1", 42.5) == 0);
    generation = airtizen_hls_generation();
    assert(airtizen_hls_take_request("other-session", url, sizeof(url), &id) == 0);
    answer("mlhls://localhost/master.m3u8", NULL);
    assert(airtizen_hls_response("mlhls://localhost/master.m3u8", "not a playlist", 14) < 0);
    assert(airtizen_hls_response("mlhls://localhost/master.m3u8", MASTER, strlen(MASTER)) == 0);
    for (i = 0; i < 3; ++i) {
        answer(media_order[i], NULL);
        assert(airtizen_hls_copy(generation, "master.m3u8", "t", &master) == 0); /* not ready yet */
        assert(airtizen_hls_response(media_order[i], CONDENSED, strlen(CONDENSED)) == (i == 2 ? 1 : 0));
    }
    assert(airtizen_hls_take_request("session-1", url, sizeof(url), &id) == 0);
    assert(airtizen_hls_start() == 42.5);

    size = airtizen_hls_copy(generation, "master.m3u8", "abc", &master);
    assert(size && master);
    printf("%s", master);
    assert(strstr(master, "URI=\"http://127.0.0.1:45110/hls/"));
    assert(strstr(master, "/0.m3u8?token=abc\""));
    assert(strstr(master, "/1.m3u8?token=abc\n") && strstr(master, "/2.m3u8?token=abc\n"));
    assert(!strstr(master, "mlhls://"));
    free(master);
    size = airtizen_hls_copy(generation, "1.m3u8", "", &text);
    assert(size && strstr(text, "https://rr1.googlevideo.com/videoplayback/id/abc/begin/0/len/5005/sq/1"));
    free(text);
    assert(airtizen_hls_copy(generation, "3.m3u8", "", &text) == 0);
    assert(airtizen_hls_copy(generation, "01.m3u8", "", &text) == 0);
    assert(airtizen_hls_copy(generation, "../master.m3u8", "", &text) == 0);
    assert(airtizen_hls_copy(generation + 1, "master.m3u8", "", &text) == 0);

    /* A new session replaces the old one. */
    assert(airtizen_hls_begin("mlhls://localhost/master.m3u8", "session-1", 0) == 0);
    assert(airtizen_hls_copy(generation, "master.m3u8", "", &text) == 0);
    airtizen_hls_stop();
    assert(airtizen_hls_take_request("session-1", url, sizeof(url), &id) == 0);
    puts("hls ok");
    return 0;
}
