/* Bounded PTTH playback event channel; included with the private RAOP connection type. */
#include <time.h>
#include "byteutils.h"
#include "airtizen_hls.h"
static uint64_t airtizen_event_clock(void){return now_us()/1000000ULL;}
static int airtizen_reverse_upgrade(raop_conn_t *conn,http_request_t *request,http_response_t **response){
    const char *method=http_request_get_method(request),*url=http_request_get_url(request),*session;
    airtizen_playback_state playback;airtizen_photo_state photo;
    if(!method || !url || strcmp(method,"POST") || strcmp(url,"/reverse"))return 0;
    session=http_request_get_header(request,"X-Apple-Session-ID");
    if(session){size_t i,length=strlen(session);if(length>64)return 0;for(i=0;i<length;++i)if(!isalnum((unsigned char)session[i]) && session[i]!='-')return 0;snprintf(conn->event_session,sizeof(conn->event_session),"%s",session);}
    *response=http_response_init("HTTP/1.1",101,"Switching Protocols");
    http_response_add_header(*response,"Upgrade","PTTH/1.0");http_response_add_header(*response,"Connection","Upgrade");
    http_response_add_header(*response,"Content-Length","0");http_response_finish(*response,NULL,0);
    airtizen_playback_snapshot(&playback);conn->reverse=1;conn->event_generation=playback.generation;conn->event_state=playback.active?-1:0;
    airtizen_photo_snapshot(&photo);
    if(photo.active && !photo.failed && !strcmp(photo.session,conn->event_session)){conn->photo_seen=1;conn->photo_session=photo.session_id;}
    return 1;
}
static int airtizen_reverse_poll(void *opaque,http_response_t **event){
    raop_conn_t *conn=opaque;airtizen_playback_state playback;int state;const char *name;
    airtizen_photo_state photo;int photo_stopped=0;
    plist_t info;char *encoded=NULL;uint32_t length=0;
    if(conn->reverse<0)return -1;if(!conn->reverse)return 0;
    if(conn->event_waiting)return airtizen_event_clock()-conn->event_time>10?-1:0;
    {
        /* YouTube HLS: ask the sender for the next playlist (FCUP request). */
        char fcup_url[2049];unsigned request_id;
        if(conn->event_session[0] && airtizen_hls_take_request(conn->event_session,fcup_url,sizeof(fcup_url),&request_id)){
            plist_t request=plist_new_dict(),headers=plist_new_dict();
            info=plist_new_dict();
            plist_dict_set_item(info,"sessionID",plist_new_uint(1));
            plist_dict_set_item(info,"type",plist_new_string("unhandledURLRequest"));
            plist_dict_set_item(request,"FCUP_Response_ClientInfo",plist_new_uint(1));
            plist_dict_set_item(request,"FCUP_Response_ClientRef",plist_new_uint(40030004));
            plist_dict_set_item(request,"FCUP_Response_RequestID",plist_new_uint(request_id));
            plist_dict_set_item(request,"FCUP_Response_URL",plist_new_string(fcup_url));
            plist_dict_set_item(request,"sessionID",plist_new_uint(1));
            plist_dict_set_item(headers,"X-Playback-Session-Id",plist_new_string(conn->event_session));
            plist_dict_set_item(headers,"User-Agent",plist_new_string("AppleCoreMedia/1.0.0.11B554a (Apple TV; U; CPU OS 7_0_4 like Mac OS X; en_us)"));
            plist_dict_set_item(request,"FCUP_Response_Headers",headers);
            plist_dict_set_item(info,"request",request);
            plist_to_xml(info,&encoded,&length);plist_free(info);
            *event=http_response_init_request("POST","/event");if(!*event){free(encoded);return -1;}
            http_response_add_header(*event,"Content-Type","text/x-apple-plist+xml");
            http_response_add_header(*event,"X-Apple-Session-ID",conn->event_session);
            http_response_finish(*event,encoded,(int)length);free(encoded);
            conn->event_waiting=1;conn->event_time=airtizen_event_clock();return 1;
        }
    }
    airtizen_playback_snapshot(&playback);
    airtizen_photo_snapshot(&photo);
    if(photo.active && !photo.failed && !strcmp(photo.session,conn->event_session)){
        conn->photo_seen=1;conn->photo_session=photo.session_id;return 0;
    }
    if(conn->photo_seen){photo_stopped=1;conn->photo_seen=0;}
    state=!playback.active || playback.failed?0:!playback.ready?1:playback.rate==0?2:3;
    if(!photo_stopped && state==conn->event_state && playback.generation==conn->event_generation)return 0;
    name=state==0?"stopped":state==1?"loading":state==2?"paused":"playing";
    info=plist_new_dict();plist_dict_set_item(info,"category",plist_new_string(photo_stopped?"photo":"video"));if(photo_stopped)plist_dict_set_item(info,"sessionID",plist_new_uint(conn->photo_session));plist_dict_set_item(info,"state",plist_new_string(photo_stopped?"stopped":name));
    plist_to_xml(info,&encoded,&length);plist_free(info);
    *event=http_response_init_request("POST","/event");if(!*event){free(encoded);return -1;}
    http_response_add_header(*event,"Content-Type","text/x-apple-plist+xml");
    if(conn->event_session[0])http_response_add_header(*event,"X-Apple-Session-ID",conn->event_session);
    http_response_finish(*event,encoded,(int)length);free(encoded);
    conn->event_state=state;conn->event_generation=playback.generation;conn->event_waiting=1;conn->event_time=airtizen_event_clock();return 1;
}
