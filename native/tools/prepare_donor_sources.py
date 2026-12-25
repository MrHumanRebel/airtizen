#!/usr/bin/env python3
"""Create UTF-8 build copies of legacy UTF-16 AirPlayServerLib sources."""
from pathlib import Path
import sys

if len(sys.argv) != 3:
    raise SystemExit("usage: prepare_donor_sources.py AIRPLAY_LIB_DIR OUTPUT_DIR")
source = Path(sys.argv[1])
out = Path(sys.argv[2])
out.mkdir(parents=True, exist_ok=True)

def read(name: str) -> str:
    data = (source / name).read_bytes()
    return (data.decode("utf-16") if data.startswith((b"\xff\xfe", b"\xfe\xff")) else data.decode("utf-8")).replace("\r\n", "\n")

def write(name: str, text: str) -> None:
    path = out / name
    normalized = text.replace("\r\n", "\n")
    if not path.exists() or path.read_text(encoding="utf-8") != normalized:
        path.write_text(normalized, encoding="utf-8")

handlers = read("raop_handlers.h").replace('"plist/include/plist.h"', '"plist/plist/plist.h"')
handlers = handlers.replace('SETUP, RECORD, PAUSE, FLUSH, TEARDOWN, OPTIONS, GET_PARAMETER, SET_PARAMETER',
    'SETUP, RECORD, FLUSH, TEARDOWN, OPTIONS, GET_PARAMETER, SET_PARAMETER')
handlers = handlers.replace('#include "plist/plist/plist.h"', '#include "plist/plist/plist.h"\n#include "airtizen_audio_parameters.h"')
handlers = handlers.replace('if (!strcmp(content_type,', 'if (content_type && !strcmp(content_type,')
# Enforce short-circuit on the image/png branch too.
handlers = handlers.replace('|| !strcmp(content_type, "image/png")', '|| (content_type && !strcmp(content_type, "image/png"))')
# Donor otherwise leaks request plists and encryption material on every setup.
handlers = handlers.replace('memcpy(aesiv, eiv, 16);', 'memcpy(aesiv, eiv, 16);\n        free(eiv);')
handlers = handlers.replace('int ret = fairplay_decrypt(conn->fairplay, ekey, aeskey);', 'int ret = fairplay_decrypt(conn->fairplay, ekey, aeskey);\n        free(ekey);\n        if (ret != 0) { plist_free(root_node); http_response_set_disconnect(response, 1); return; }')
handlers = handlers.replace('http_response_add_header(response, "Content-Type", "application/octet-stream");\n\t\tbreak;\n\t}', 'if (conn->raop->callbacks.pairing_verified) conn->raop->callbacks.pairing_verified(conn->raop->callbacks.cls);\n        http_response_add_header(response, "Content-Type", "application/octet-stream");\n\t\tbreak;\n\t}')
start = handlers.index('\t// Binary plist with display capabilities:')
end = handlers.index('\n}\n\nstatic void\nraop_handler_pairsetup', start)
handlers = handlers[:start] + """    char *encoded = NULL;
    uint32_t encoded_size = 0;
    plist_t info = airtizen_receiver_info(conn, request);
    plist_to_bin(info, &encoded, &encoded_size);
    plist_free(info);
    if (encoded && encoded_size <= 65536) {
        *response_data = encoded;
        *response_datalen = (int)encoded_size;
        http_response_add_header(response, "Content-Type", "application/x-apple-binary-plist");
    } else { free(encoded); http_response_set_disconnect(response, 1); }
""" + handlers[end:]
handlers = '#include "airtizen_mdns.h"\n#include "airtizen_capabilities.h"\n' + handlers
handlers = handlers.replace('static void\nraop_handler_info', '#include "airtizen_receiver_info.h"\n\nstatic void\nraop_handler_info', 1)
handlers = handlers.replace('raop_rtp_start_audio(conn->raop_rtp, use_udp, remote_cport, remote_tport, &cport, &tport, &dport);', """unsigned ct=8,frames=480,rate=44100,channels=2;
            plist_t value;
            if(airtizen_audio_parameters(stream_note,&ct,&frames,&rate,&channels)!=0){plist_free(root_node);http_response_set_disconnect(response,1);return;}
            value = plist_dict_get_item(stream_note, "controlPort");
            if (value) { uint64_t control = 0; plist_get_uint_val(value, &control); remote_cport = (unsigned short)control; }
            if (raop_rtp_configure_audio(conn->raop_rtp, (unsigned)ct, (unsigned)frames, (unsigned)rate, (unsigned)channels) != 0) {
                plist_free(root_node); http_response_set_disconnect(response, 1); return;
            }
            raop_rtp_start_audio(conn->raop_rtp, 1, remote_cport, remote_tport, &cport, &tport, &dport);""")
# A replacement stream ID must not reset AES while the old receive worker is
# still decrypting. Stop/join first; start_mirror then returns fresh live ports.
handlers = handlers.replace('raop_rtp_init_mirror_aes(conn->raop_rtp_mirror, streamConnectionID);',
    'raop_rtp_mirror_stop(conn->raop_rtp_mirror);\n            raop_rtp_init_mirror_aes(conn->raop_rtp_mirror, streamConnectionID);')
# Single active sender: a new streaming session (SETUP with eiv) evicts the
# previous owner connection instead of mixing two senders into one output.
handlers = """static void airtizen_release_streams(raop_conn_t *conn) {
    if (conn->raop_rtp) { raop_rtp_destroy(conn->raop_rtp); conn->raop_rtp = NULL; }
    if (conn->raop_rtp_mirror) { raop_rtp_mirror_destroy(conn->raop_rtp_mirror); conn->raop_rtp_mirror = NULL; }
}
static void airtizen_claim_session(raop_conn_t *conn) {
    raop_conn_t *owner = conn->raop->owner;
    if (owner && owner != conn) {
        /* The same device may open a fresh RTSP connection for a new session
         * (for example on a track change) and still use the old one: stop the
         * old streams but keep its socket. A different device is disconnected. */
        int same = owner->remotelen == conn->remotelen && !memcmp(owner->remote, conn->remote, (size_t)conn->remotelen);
        airtizen_release_streams(owner);
        if (!same) {
            owner->evicted = 1;
            logger_log(conn->raop->logger, LOGGER_INFO, "New AirPlay sender took over; previous sender disconnected");
        } else logger_log(conn->raop->logger, LOGGER_INFO, "Sender started a new session on another connection");
    }
    /* A repeated session SETUP on one connection replaces its old streams. */
    airtizen_release_streams(conn);
    conn->raop->owner = conn;
}
""" + handlers
handlers = handlers.replace("        conn->raop_rtp = raop_rtp_init(", "        airtizen_claim_session(conn);\n        conn->raop_rtp = raop_rtp_init(", 1)
# Keep the negotiated session keys: after a full TEARDOWN a sender may set up
# only a new audio stream (track change) on the same connection.
handlers = handlers.replace("""\t\t\taeskey, ecdh_secret, timing_rport);
\t\tif (name != NULL) {""", """\t\t\taeskey, ecdh_secret, timing_rport);
\t\tmemcpy(conn->saved_aeskey, aeskey, 16); memcpy(conn->saved_aesiv, aesiv, 16); memcpy(conn->saved_ecdh, ecdh_secret, 32);
\t\tconn->saved_timing = (unsigned short)timing_rport;
\t\tsnprintf(conn->saved_name, sizeof(conn->saved_name), "%s", name ? name : "");
\t\tsnprintf(conn->saved_device, sizeof(conn->saved_device), "%s", deviceId ? deviceId : "");
\t\tconn->session_saved = conn->raop_rtp != NULL;
\t\tif (name != NULL) {""", 1)
assert "conn->session_saved = conn->raop_rtp != NULL;" in handlers
handlers = handlers.replace("""        if (conn->raop_rtp) {
            unsigned ct=8,frames=480,rate=44100,channels=2;""", """        if (!conn->raop_rtp && conn->session_saved) {
            airtizen_claim_session(conn);
            conn->raop_rtp = raop_rtp_init(conn->raop->logger, &conn->raop->callbacks, conn->remote, conn->remotelen,
                conn->saved_name, conn->saved_device, conn->saved_aeskey, conn->saved_aesiv, conn->saved_ecdh, conn->saved_timing);
            logger_log(conn->raop->logger, LOGGER_INFO, "Audio stream re-created after TEARDOWN");
        }
        if (conn->raop_rtp) {
            unsigned ct=8,frames=480,rate=44100,channels=2;""", 1)
assert "Audio stream re-created after TEARDOWN" in handlers
# Track changes may re-SETUP the audio stream without TEARDOWN. Restart the
# stream instead of rejecting the request and dropping the sender.
handlers = handlers.replace("            if (raop_rtp_configure_audio(conn->raop_rtp,", "            raop_rtp_stop(conn->raop_rtp);\n            if (raop_rtp_configure_audio(conn->raop_rtp,", 1)
start = handlers.index("raop_handler_teardown(")
end = handlers.index("\n}", start)
teardown = handlers[start:end]
teardown = teardown.replace("raop_rtp_stop(conn->raop_rtp);", "if (conn->raop_rtp) raop_rtp_stop(conn->raop_rtp);")
teardown = teardown.replace("raop_rtp_mirror_stop(conn->raop_rtp_mirror);", "if (conn->raop_rtp_mirror) raop_rtp_mirror_stop(conn->raop_rtp_mirror);")
teardown = teardown.replace('"teardown client");', '"teardown client");\n\t\tif (conn->raop->owner == conn) conn->raop->owner = NULL;')
handlers = handlers[:start] + teardown + handlers[end:]
# DACP: remember the sender's remote-control identity and address so the TV
# remote can drive its playback.
old_dacp = """        if (conn->raop_rtp) {
            raop_rtp_remote_control_id(conn->raop_rtp, dacp_id, active_remote_header);
        }"""
assert old_dacp in handlers
handlers = handlers.replace(old_dacp, old_dacp + """
        airtizen_dacp_session(dacp_id, active_remote_header, conn->remote, conn->remotelen);""", 1)
handlers = '#include "airtizen_dacp.h"\n#include "airtizen_h264.h"\n' + handlers
# The sender's model decides the frame rate asked of it on TVs that decode in software.
first_setup = 'logger_log(conn->raop->logger, LOGGER_DEBUG, "SETUP 1");'
assert handlers.count(first_setup) == 1
handlers = handlers.replace(first_setup, first_setup + """
        {
            plist_t model_note = plist_dict_get_item(root_node, "model");
            char *model = NULL;
            if (model_note && plist_get_node_type(model_note) == PLIST_STRING) plist_get_string_val(model_note, &model);
            conn->raop->mirror_fps = airtizen_software_video_fps(model);
            free(model);
        }""")
write("raop_handlers.generated.h", handlers)

raop = read("raop.c").replace('"raop_handlers.h"', '"raop_handlers.generated.h"')
raop += '\nvoid raop_get_public_key(raop_t *raop, unsigned char key[32]) { pairing_get_public_key(raop->pairing, key); }\n'
raop = raop.replace('struct raop_s {', 'struct raop_s {\n    struct raop_conn_s *owner;\n    unsigned mirror_fps;')
raop = raop.replace('struct raop_conn_s {', 'struct raop_conn_s {\n    int session_saved;\n    unsigned short saved_timing;\n    unsigned char saved_aeskey[16], saved_aesiv[16], saved_ecdh[32];\n    char saved_name[128], saved_device[128];\n    int evicted;\n    int photo_seen;\n    unsigned photo_session;\n    int reverse, event_waiting, event_state;\n    unsigned event_generation;\n    uint64_t event_time;\n    char event_session[65];')
raop = raop.replace('#include "raop_handlers.generated.h"', '#include "raop_handlers.generated.h"\n#include "airtizen_raop_guard.h"\n#include "airtizen_airplay_http.h"\n#include "airtizen_reverse.h"\n#include "airtizen_raop_challenge.h"')
raop = raop.replace('if (!method || !cseq) {', """if (conn->reverse) { if (!url) conn->event_waiting=0; else conn->reverse=-1; return; }
    if (airtizen_reverse_upgrade(conn, request, response)) return;
    if (airtizen_airplay_http(request, response)) return;
    /* The AirPlay video connection (YouTube) sends RTSP pairing requests
     * without CSeq but with X-Apple-Session-ID, as UxPlay handles them. */
    if (method && url && !cseq && !strcmp(http_request_get_protocol(request), "RTSP/1.0") &&
        !http_request_get_header(request, "X-Apple-Session-ID")) {
        logger_log(conn->raop->logger, LOGGER_INFO, "RTSP %s without CSeq rejected", method);
        *response = http_response_init("RTSP/1.0", 400, "Bad Request");
        http_response_set_disconnect(*response, 1);
        http_response_finish(*response, NULL, 0); return;
    }
    if (!method || !url) {""")
raop = raop.replace('!strcmp(url, "/info")', 'airtizen_info_path(url)')
# FLUSHBUFFERED (AirPlay 2) also empties the realtime audio buffer.
raop = raop.replace("""\t} else if (!strcmp(method, "TEARDOWN")) {""", """\t} else if (!strcmp(method, "FLUSHBUFFERED")) {
\t\tif (conn->raop_rtp) raop_rtp_flush(conn->raop_rtp, -1);
\t} else if (!strcmp(method, "TEARDOWN")) {""", 1)
assert 'strcmp(method, "FLUSHBUFFERED")' in raop
raop = raop.replace('http_response_add_header(*response, "CSeq", cseq);', 'if (cseq) http_response_add_header(*response, "CSeq", cseq);')
raop = raop.replace('http_response_add_header(*response, "Server", "AirTunes/845.5.1");',
    'http_response_add_header(*response, "Server", "AirTunes/" AIRTIZEN_SOURCE_VERSION);\n    if (airtizen_raop_challenge(conn, request, response)) return;')
raop = raop.replace('*response = http_response_init("RTSP/1.0", 200, "OK");', """int validation = airtizen_validate_request(conn, request);
    if (validation) {
        *response = http_response_init(http_request_get_protocol(request), validation,
            validation == 501 ? "Not Implemented" : validation == 404 ? "Not Found" : "Bad Request");
        if (cseq) http_response_add_header(*response, "CSeq", cseq);
        /* Only malformed requests end the connection; an unknown AirPlay
         * method must not drop an active sender. */
        if (validation == 400) http_response_set_disconnect(*response, 1);
        http_response_finish(*response, NULL, 0);
        return;
    }
    *response = http_response_init(http_request_get_protocol(request), 200, "OK");""")
raop = raop.replace("httpd_cbs.conn_destroy = &conn_destroy;", "httpd_cbs.conn_destroy = &conn_destroy;\n    httpd_cbs.conn_poll = &airtizen_conn_poll;")
raop = raop.replace("static void\nconn_destroy(void *ptr)\n{\n\traop_conn_t *conn = ptr;\n", "static void\nconn_destroy(void *ptr)\n{\n\traop_conn_t *conn = ptr;\n\tif (conn->raop->owner == conn) conn->raop->owner = NULL;\n", 1)
assert "conn->raop->owner == conn) conn->raop->owner = NULL;\n" in raop
raop = raop.replace("raop_t *\nraop_init(", """static int airtizen_conn_poll(void *opaque, http_response_t **event) {
    raop_conn_t *conn = opaque;
    if (conn->evicted) return -1;
    return airtizen_reverse_poll(opaque, event);
}

raop_t *
raop_init(""", 1)

write("raop.generated.c", raop)

buffer = read("raop_buffer.c").replace("#include <sha512.h>", '#include "ed25519/sha512.h"')
buffer = '#include "airtizen_alac.h"\n#include "airtizen_aac.h"\n' + buffer
start = buffer.index('#include "fdk-aac/libAACdec/include/aacdecoder_lib.h"')
end = buffer.index('#include "stream.h"', start) + len('#include "stream.h"')
buffer = buffer[:start] + buffer[end:]
buffer = buffer.replace('HANDLE_AACDECODER phandle;', 'airtizen_aac *phandle;\n    airtizen_alac *alac;\n    unsigned codec_type, configured_rate, configured_channels;')
start = buffer.index('static int fdk_flags')
end = buffer.index('void\nraop_buffer_init_key_iv', start)
buffer = buffer[:start] + buffer[end:]
buffer = buffer.replace('raop_buffer->logger = logger;', 'raop_buffer->logger = logger;\n    raop_buffer->codec_type=8;raop_buffer->configured_rate=44100;raop_buffer->configured_channels=2;')
buffer = buffer.replace('create_fdk_aac_decoder(logger)', 'airtizen_aac_create(8,44100,2,480)')
buffer = buffer.replace('free(raop_buffer->phandle);', 'airtizen_aac_destroy(raop_buffer->phandle);')
buffer = buffer.replace('aacDecoder_Close(raop_buffer->phandle);', 'airtizen_aac_destroy(raop_buffer->phandle);')
buffer = buffer.replace('airtizen_aac_destroy(raop_buffer->phandle);\n\t\tfree(raop_buffer->buffer);', 'airtizen_aac_destroy(raop_buffer->phandle);\n        airtizen_alac_destroy(raop_buffer->alac);\n\t\tfree(raop_buffer->buffer);')
buffer = buffer.replace('audio_buffer_size = 480 * 2 * 2;', 'audio_buffer_size = 4096 * 2 * 2;')
buffer = buffer.replace('if (datalen < 12 ||', 'if (!data || datalen <= 12 ||')
buffer = buffer.replace('return -1;\n    }\n    unsigned short seqnum', 'return 0;\n    }\n    unsigned short seqnum')
buffer = buffer.replace('memset(packetbuf, 0, payloadsize);', 'if (!packetbuf) { entry->available=0; return 0; }\n    memset(packetbuf,0,payloadsize);')
for index in (4, 8):
    buffer = buffer.replace(f'(data[{index}] << 24)', f'((uint32_t)data[{index}] << 24)')
start = buffer.index('\t// aac decode to pcm')
end = buffer.index('\n#ifdef DUMP_AUDIO', start)
buffer = buffer[:start] + """    entry->audio_buffer_len=(int)(raop_buffer->codec_type==2 ?
        airtizen_alac_decode(raop_buffer->alac,packetbuf,(size_t)payloadsize,entry->audio_buffer,(size_t)entry->audio_buffer_size) :
        airtizen_aac_decode(raop_buffer->phandle,packetbuf,(size_t)payloadsize,entry->audio_buffer,(size_t)entry->audio_buffer_size));
    entry->sample_rate=raop_buffer->configured_rate;
    entry->channels=(uint16_t)raop_buffer->configured_channels;entry->bits_per_sample=16;
""" + buffer[end:]
# A sender that restarts its RTP sequence after a FLUSH (track change) would
# otherwise be dropped as "late" forever: silence. Far-behind packets resync.
old_late = """\tif (!raop_buffer->is_empty && seqnum_cmp(seqnum, raop_buffer->first_seqnum) < 0) {
\t\treturn 0;
\t}"""
assert old_late in buffer
buffer = buffer.replace(old_late, """\tif (!raop_buffer->is_empty && seqnum_cmp(seqnum, raop_buffer->first_seqnum) < 0) {
\t\tif (seqnum_cmp(seqnum, raop_buffer->first_seqnum) > -RAOP_BUFFER_LENGTH) return 0;
\t\traop_buffer_flush(raop_buffer, seqnum);
\t}""")
# The AES key schedule depends only on the session key: expand it once and
# copy the ready context per packet (CBC state is per packet, so it is copied,
# never shared). Saves a full key expansion and inversion per audio packet.
buffer = buffer.replace("""	unsigned char aesiv[RAOP_AESIV_LEN];""", """	unsigned char aesiv[RAOP_AESIV_LEN];
	AES_CTX aes_template;
	int aes_ready;""", 1)
buffer = buffer.replace("""    memcpy(raop_buffer->aesiv, aesiv, RAOP_AESIV_LEN);""", """    memcpy(raop_buffer->aesiv, aesiv, RAOP_AESIV_LEN);
    raop_buffer->aes_ready = 0;""", 1)
old_aes = """    AES_CTX aes_ctx_audio;
	AES_set_key(&aes_ctx_audio, raop_buffer->aeskey, raop_buffer->aesiv, AES_MODE_128);
	AES_convert_key(&aes_ctx_audio);"""
assert old_aes in buffer
buffer = buffer.replace(old_aes, """    AES_CTX aes_ctx_audio;
    if (!raop_buffer->aes_ready) {
        AES_set_key(&raop_buffer->aes_template, raop_buffer->aeskey, raop_buffer->aesiv, AES_MODE_128);
        AES_convert_key(&raop_buffer->aes_template);
        raop_buffer->aes_ready = 1;
    }
    aes_ctx_audio = raop_buffer->aes_template;""")
buffer = buffer.replace('unsigned codec_type, configured_rate, configured_channels;', 'unsigned codec_type, configured_rate, configured_channels, configured_frames;')
buffer = buffer.replace('raop_buffer->configured_channels=2;', 'raop_buffer->configured_channels=2;raop_buffer->configured_frames=480;', 1)
# A lost packet becomes one packet of silence in the negotiated format, not an
# oversized block with an invalid (zero) sample rate.
buffer = buffer.replace("""		*length = entry->audio_buffer_size;
		memset(entry->audio_buffer, 0, *length);""", """		*length = (int)(raop_buffer->configured_frames * raop_buffer->configured_channels * 2);
		if (*length > entry->audio_buffer_size) *length = entry->audio_buffer_size;
		memset(entry->audio_buffer, 0, *length);
		*sample_rate = raop_buffer->configured_rate; *channels = (uint16_t)raop_buffer->configured_channels; *bits_per_sample = 16;""")
# Count those skipped packets for Diagnostics (audible gaps of one packet).
old_skip = "\t\t*length = (int)(raop_buffer->configured_frames"
assert buffer.count(old_skip) == 1
buffer = 'unsigned long raop_buffer_lost_packets;\n' + buffer.replace(old_skip, "\t\t++raop_buffer_lost_packets;\n" + old_skip)
buffer = buffer.replace('/* Update the raop_buffer seqnums */', 'if (!entry->audio_buffer_len) { free(packetbuf);entry->available=0;return 0; }\n    /* Update the raop_buffer seqnums */')
start = buffer.index('raop_buffer_flush(raop_buffer_t *raop_buffer, int next_seq)')
assertion = buffer.index('assert(raop_buffer);', start) + len('assert(raop_buffer);')
buffer = buffer[:assertion] + '\n    airtizen_aac_flush(raop_buffer->phandle);airtizen_alac_flush(raop_buffer->alac);' + buffer[assertion:]
buffer += """
int raop_buffer_configure_audio(raop_buffer_t *buffer,unsigned ct,unsigned frames,unsigned rate,unsigned channels) {
    airtizen_alac *alac=NULL;airtizen_aac *aac=NULL;
    if(!buffer)return -1;
    if(ct==2){alac=airtizen_alac_create(rate,channels,frames);if(!alac)return -1;}
    else if(ct==4 || ct==8){aac=airtizen_aac_create(ct,rate,channels,frames);if(!aac)return -1;}
    else return -1;
    raop_buffer_flush(buffer,-1);airtizen_alac_destroy(buffer->alac);airtizen_aac_destroy(buffer->phandle);
    buffer->alac=alac;buffer->phandle=aac;buffer->codec_type=ct;
    buffer->configured_rate=rate;buffer->configured_channels=channels;buffer->configured_frames=frames;return 0;
}
"""
# One decrypt buffer per stream instead of a malloc/memset/free per packet.
# raop_buffer_queue only runs on the stream's RTP thread.
buffer = buffer.replace("""	int aes_ready;""", """	int aes_ready;
	unsigned char packet_work[RAOP_PACKET_LEN];""", 1)
old_alloc = """    unsigned char* packetbuf = malloc(payloadsize);
    if (!packetbuf) { entry->available=0; return 0; }
    memset(packetbuf,0,payloadsize);"""
assert old_alloc in buffer
buffer = buffer.replace(old_alloc, """    unsigned char* packetbuf = raop_buffer->packet_work;""")
assert buffer.count("free(packetbuf);") >= 2
buffer = buffer.replace("free(packetbuf);", "")
write("raop_buffer.generated.c", buffer)

mirror = read("raop_rtp_mirror.c")
mirror = mirror.replace("const char remoteName[128];", "char remoteName[128];")
mirror = mirror.replace("const char remoteDeviceId[128];", "char remoteDeviceId[128];")
mirror = mirror.replace(
    "strncpy(raop_rtp_mirror->remoteName, remoteName, min(128, strlen(remoteName)));",
    'snprintf(raop_rtp_mirror->remoteName, sizeof(raop_rtp_mirror->remoteName), "%s", remoteName);',
)
mirror = mirror.replace(
    "strncpy(raop_rtp_mirror->remoteDeviceId, remoteDeviceId, min(128, strlen(remoteDeviceId)));",
    'snprintf(raop_rtp_mirror->remoteDeviceId, sizeof(raop_rtp_mirror->remoteDeviceId), "%s", remoteDeviceId);',
)
mirror = mirror.replace("thread_exit_exception != NULL", "thread_exit_exception != 0")
mirror = mirror.replace("thread_exit_exception = NULL", "thread_exit_exception = 0")
start = mirror.index('static THREAD_RETVAL\nraop_rtp_mirror_thread(void *arg)')
end = mirror.index('\nvoid\nraop_rtp_start_mirror(', start)
mirror = mirror[:start] + '#include "airtizen_mirror_receive.inc"\n' + mirror[end:]
mirror = mirror.replace('if (raop_rtp_mirror->callbacks.disconnected != NULL) {', 'if (raop_rtp_mirror->callbacks.video_flush) raop_rtp_mirror->callbacks.video_flush(raop_rtp_mirror->callbacks.cls);\n    if (raop_rtp_mirror->callbacks.disconnected != NULL) {')
# Stopping closed the timing socket while its thread was still using it. When
# the TV stops, that thread sleeps between replies; when the sender stops, no
# reply comes, the thread polls continuously and used the closed descriptor
# (FD_SET(-1), or a number reused by another connection): the receiver died or
# hung with the last picture on screen. The threads now end first, and the
# picture goes away before anything that may wait.
early_close = """    if (raop_rtp_mirror->mirror_data_sock != -1) {
        closesocket(raop_rtp_mirror->mirror_data_sock);
        raop_rtp_mirror->mirror_data_sock = -1;
    }
    if (raop_rtp_mirror->mirror_time_sock != -1) {
        closesocket(raop_rtp_mirror->mirror_time_sock);
        raop_rtp_mirror->mirror_time_sock = -1;
    }
"""
start = mirror.index('void raop_rtp_mirror_stop(')
stop = mirror[start:]
assert stop.count(early_close) == 1
stop = stop.replace(early_close, """    if (raop_rtp_mirror->callbacks.video_flush) raop_rtp_mirror->callbacks.video_flush(raop_rtp_mirror->callbacks.cls);
""", 1)
time_join = "    THREAD_JOIN(raop_rtp_mirror->thread_time);\n"
assert stop.count(time_join) == 1
stop = stop.replace(time_join, time_join + "\n" + early_close, 1)
mirror = mirror[:start] + stop
# Wait for a reply with a bounded select; errors and short packets are retried.
old_wait = """        if (ret == 0) {
            /* Timeout happened */
            sleepms(10);  // Reduced from 1000ms to 10ms to minimize video latency
            continue;
        }
"""
assert mirror.count(old_wait) == 1
mirror = mirror.replace(old_wait, "        if (ret <= 0) { if (ret < 0) sleepms(50); continue; }\n")
assert mirror.count("        tv.tv_usec = 1000;\n") == 1
mirror = mirror.replace("        tv.tv_usec = 1000;\n", "        tv.tv_usec = 250000;\n")
mirror = mirror.replace("    unsigned int packetlen;\n    int first = 0;", "    int packetlen;\n    int first = 0;")
old_reply = "        // 16-24 The time when the system clock was last set or updated\n"
assert mirror.count(old_reply) == 1
mirror = mirror.replace(old_reply, "        if (packetlen < 48) { sleepms(50); continue; }\n" + old_reply)
write("raop_rtp_mirror.generated.c", mirror)
