/* HTTP video controls served on the receiver's AirPlay port. Included from raop.c. */
#include "airtizen_playback.h"
#include "airtizen_photo.h"
#include "airtizen_video.h"
#include "airtizen_hls.h"
#include <math.h>
static void airtizen_http_reply(http_response_t **response,int code,const char *type,const char *data,int size){
    *response=http_response_init("HTTP/1.1",code,code==200?"OK":code==404?"Not Found":code==501?"Not Implemented":code==412?"Precondition Failed":code==421?"Misdirected Request":code==413?"Content Too Large":code==503?"Service Unavailable":"Bad Request");
    if(type)http_response_add_header(*response,"Content-Type",type);
    if(!size)http_response_add_header(*response,"Content-Length","0");
    http_response_finish(*response,data,size);
}
static int airtizen_airplay_http(http_request_t *request,http_response_t **response){
    const char *method=http_request_get_method(request),*url=http_request_get_url(request);
    const char *data;int length;airtizen_playback_state playback;
    if(!method || !url)return 0;
    data=http_request_get_data(request,&length);
    if(!strcmp(method,"POST") && !strcmp(url,"/reverse")){airtizen_http_reply(response,501,NULL,NULL,0);return 1;}
    /* A FairPlay variant this receiver cannot decrypt. 421 (as UxPlay answers)
     * lets the sender fall back; 404 made it drop the video connection. */
    if(!strcmp(method,"POST") && !strcmp(url,"/fp-setup2")){airtizen_http_reply(response,421,"application/x-apple-binary-plist",NULL,0);return 1;}
    if(!strcmp(method,"GET") && !strcmp(url,"/server-info")){
        char receiver[96],identity[32],*encoded=NULL;uint32_t size=0;plist_t info=plist_new_dict();
        airtizen_mdns_identity(receiver,sizeof(receiver),identity,sizeof(identity));
        plist_dict_set_item(info,"deviceid",plist_new_string(identity));
        /* The legacy AirPlay video feature set (0x27F, as UxPlay): with the full
         * set the YouTube app asks for an encrypted FairPlay channel
         * (/fp-setup2, refused) and never sends /play. Mirroring reads /info. */
        plist_dict_set_item(info,"features",plist_new_uint(0x27F));
        plist_dict_set_item(info,"model",plist_new_string(airtizen_discovery_model()));
        plist_dict_set_item(info,"protovers",plist_new_string("1.0"));
        plist_dict_set_item(info,"srcvers",plist_new_string(AIRTIZEN_SOURCE_VERSION));
        plist_to_xml(info,&encoded,&size);plist_free(info);
        airtizen_http_reply(response,200,"text/x-apple-plist+xml",encoded,(int)size);free(encoded);return 1;
    }
    if(!strcmp(method,"PUT") && !strcmp(url,"/photo")){
        const char *action=http_request_get_header(request,"X-Apple-AssetAction");
        int result=airtizen_photo_put(action,http_request_get_header(request,"X-Apple-AssetKey"),http_request_get_header(request,"X-Apple-Session-ID"),http_request_get_header(request,"X-Apple-Transition"),data,(size_t)length);
        /* Mirroring goes on behind the photo: a reset would lose its parameter sets, which the sender does not repeat. */
        if(result==200 && (!action || strcmp(action,"cacheOnly")))airtizen_playback_stop();
        airtizen_http_reply(response,result,NULL,NULL,0);return 1;
    }
    if(!strcmp(method,"POST") && !strcmp(url,"/play")){
        plist_t root=NULL;char *location=NULL;double fraction=0;int result=-1;
        if(data && length>=40 && length<=65536 && !memcmp(data,"bplist00",8)){
            plist_t position,seconds_node;double seconds=-1;
            plist_from_bin(data,(uint32_t)length,&root);
            if(root && plist_get_node_type(root)==PLIST_DICT){
                plist_get_string_val(plist_dict_get_item(root,"Content-Location"),&location);
                position=plist_dict_get_item(root,"Start-Position");
                if(position && plist_get_node_type(position)==PLIST_REAL)plist_get_real_val(position,&fraction);
                else if(position && plist_get_node_type(position)==PLIST_UINT){uint64_t value=0;plist_get_uint_val(position,&value);fraction=(double)value;}
                else if(position)fraction=NAN;
                seconds_node=plist_dict_get_item(root,"Start-Position-Seconds");
                if(seconds_node && plist_get_node_type(seconds_node)==PLIST_REAL)plist_get_real_val(seconds_node,&seconds);
                else if(seconds_node && plist_get_node_type(seconds_node)==PLIST_UINT){uint64_t value=0;plist_get_uint_val(seconds_node,&value);seconds=(double)value;}
                if(airtizen_hls_is_fcup_location(location)){
                    /* YouTube: playlists come over the reverse channel (FCUP). The
                     * player starts once every playlist has arrived (/action). */
                    const char *session=http_request_get_header(request,"X-Apple-Session-ID");
                    airtizen_playback_stop();airtizen_video_reset();
                    result=session && session[0] ? airtizen_hls_begin(location,session,seconds>0?seconds:0) : -1;
                } else {
                    airtizen_hls_stop();
                    result=seconds>0 && fraction==0 ? airtizen_playback_play_at(location,seconds) : airtizen_playback_play(location,fraction);
                }
            }
            free(location);plist_free(root);
        } else if(data && length>0 && length<=8192 && !memchr(data,0,(size_t)length)){
            char *copy=malloc((size_t)length+1),*line,*save=NULL;
            if(copy){
                memcpy(copy,data,(size_t)length);copy[length]=0;
                for(line=strtok_r(copy,"\r\n",&save);line;line=strtok_r(NULL,"\r\n",&save)){
                    if(!strncasecmp(line,"Content-Location:",17)){
                        const char *value=line+17;while(*value==' ')++value;
                        if(location){free(location);location=NULL;fraction=NAN;break;}
                        location=strdup(value);
                    } else if(!strncasecmp(line,"Start-Position:",15)){
                        char *end;const char *value=line+15;while(*value==' ')++value;
                        fraction=strtod(value,&end);if(end==value || *end)fraction=NAN;
                    }
                }
                result=airtizen_playback_play(location,fraction);free(location);free(copy);
            }
        }
        if(result==0)airtizen_photo_reset();
        airtizen_http_reply(response,result==0?200:400,NULL,NULL,0);return 1;
    }
    if(!strcmp(method,"POST") && !strcmp(url,"/action")){
        /* FCUP replies (playlists) and playlist changes from the sender. */
        plist_t root=NULL,params,node;char *type=NULL;int code=400;
        if(data && length>=8 && !memcmp(data,"bplist00",8))plist_from_bin(data,(uint32_t)length,&root);
        if(root && plist_get_node_type(root)==PLIST_DICT){
            plist_get_string_val(plist_dict_get_item(root,"type"),&type);
            params=plist_dict_get_item(root,"params");
            if(type && !strcmp(type,"unhandledURLResponse") && params && plist_get_node_type(params)==PLIST_DICT){
                char *fcup_url=NULL,*fcup_data=NULL;uint64_t fcup_size=0;int done;
                node=plist_dict_get_item(params,"FCUP_Response_URL");if(node && plist_get_node_type(node)==PLIST_STRING)plist_get_string_val(node,&fcup_url);
                node=plist_dict_get_item(params,"FCUP_Response_Data");if(node && plist_get_node_type(node)==PLIST_DATA)plist_get_data_val(node,&fcup_data,&fcup_size);
                done=fcup_url && fcup_data ? airtizen_hls_response(fcup_url,fcup_data,(size_t)fcup_size) : -1;
                if(done==1){
                    char local[96];snprintf(local,sizeof(local),"http://127.0.0.1:45110/hls/%u/master.m3u8",airtizen_hls_generation());
                    if(!airtizen_playback_play_at(local,airtizen_hls_start()))airtizen_photo_reset();
                }
                code=done<0?400:200;free(fcup_url);free(fcup_data);
            } else if(type && !strcmp(type,"playlistRemove")){airtizen_playback_rate(0);code=200;}
            else code=200; /* playlistInsert and others: acknowledged */
        }
        free(type);plist_free(root);
        airtizen_http_reply(response,code,NULL,NULL,0);return 1;
    }
    if(!strcmp(method,"PUT") && !strncmp(url,"/setProperty",12)){
        static const char ok[]="<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n<plist version=\"1.0\"><dict><key>errorCode</key><integer>0</integer></dict></plist>\n";
        airtizen_http_reply(response,200,"text/x-apple-plist+xml",ok,(int)sizeof(ok)-1);return 1;
    }
    if(!strcmp(method,"POST") && !strncmp(url,"/getProperty",12)){airtizen_http_reply(response,200,NULL,NULL,0);return 1;}
    if(!strcmp(method,"POST") && !strcmp(url,"/stop")){airtizen_hls_stop();airtizen_playback_stop();airtizen_photo_reset();airtizen_http_reply(response,200,NULL,NULL,0);return 1;}
    if(!strcmp(method,"POST") && (!strncmp(url,"/rate?value=",12)||!strncmp(url,"/scrub?position=",16))){
        int seek=!strncmp(url,"/scrub?position=",16);char *end=NULL;const char *value=url+(seek?16:12);
        double number=strtod(value,&end);int result=-1;
        if(end!=value && !*end && isfinite(number))result=seek?airtizen_playback_seek(number):airtizen_playback_rate(number);
        airtizen_http_reply(response,result==0?200:400,NULL,NULL,0);return 1;
    }
    if(!strcmp(method,"GET") && !strcmp(url,"/scrub")){
        char text[160];int size;airtizen_playback_snapshot(&playback);
        size=snprintf(text,sizeof(text),"duration: %.6f\r\nposition: %.6f\r\n",playback.duration,playback.position);
        airtizen_http_reply(response,200,"text/parameters",text,size);return 1;
    }
    if(!strcmp(method,"GET") && !strcmp(url,"/playback-info")){
        plist_t info=plist_new_dict();char *encoded=NULL;uint32_t size=0;
        airtizen_playback_snapshot(&playback);
        plist_dict_set_item(info,"duration",plist_new_real(playback.duration));
        plist_dict_set_item(info,"position",plist_new_real(playback.position));
        plist_dict_set_item(info,"rate",plist_new_real(playback.ready?playback.rate:0));
        plist_dict_set_item(info,"readyToPlay",plist_new_bool(playback.ready));
        plist_dict_set_item(info,"playbackBufferEmpty",plist_new_bool(!playback.ready));
        plist_dict_set_item(info,"playbackBufferFull",plist_new_bool(playback.ready));
        plist_dict_set_item(info,"playbackLikelyToKeepUp",plist_new_bool(1));
        if(playback.duration>0){
            plist_t loaded=plist_new_array(),seekable=plist_new_array(),range=plist_new_dict(),all=plist_new_dict();
            plist_dict_set_item(range,"start",plist_new_real(playback.position));
            plist_dict_set_item(range,"duration",plist_new_real(playback.duration-playback.position));
            plist_array_append_item(loaded,range);
            plist_dict_set_item(all,"start",plist_new_real(0));
            plist_dict_set_item(all,"duration",plist_new_real(playback.duration));
            plist_array_append_item(seekable,all);
            plist_dict_set_item(info,"loadedTimeRanges",loaded);
            plist_dict_set_item(info,"seekableTimeRanges",seekable);
        }
        plist_to_xml(info,&encoded,&size);plist_free(info);
        airtizen_http_reply(response,200,"text/x-apple-plist+xml",encoded,(int)size);free(encoded);return 1;
    }
    return 0;
}
