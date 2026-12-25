#ifndef AIRTIZEN_H264_H
#define AIRTIZEN_H264_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Converts bounded AVC configuration to Annex-B, or validates/converts AVCC access units. */
size_t airtizen_h264_config(const uint8_t *data,size_t size,uint8_t *out,size_t capacity);
int airtizen_h264_frame(uint8_t *data,size_t size);
/* Copies one SPS NAL (no start code) declaring zero picture reordering. 0 on failure. */
size_t airtizen_h264_sps_low_latency(const uint8_t *nal,size_t size,uint8_t *out,size_t capacity);
/* Parses profile_idc and cropped pixel dimensions from one SPS NAL (no start code). 0 on success. */
int airtizen_h264_sps_info(const uint8_t *nal,size_t size,unsigned *profile,unsigned *width,unsigned *height);
/* Builds an AVCDecoderConfigurationRecord (avcC) from Annex-B SPS/PPS and parses SPS dimensions. 0 on failure. */
size_t airtizen_h264_config_avcc(const uint8_t *annexb,size_t size,uint8_t *out,size_t capacity,unsigned *profile,unsigned *width,unsigned *height);
/* Converts an Annex-B access unit into 4-byte length-prefixed AVCC NALUs. 0 on failure. */
size_t airtizen_h264_annexb_to_avcc(const uint8_t *annexb,size_t size,uint8_t *out,size_t capacity,int *is_key);
/* Tizen 2.4 has no hardware decoder for NaCl: the TV decodes in software, more
 * slowly than senders send. Set once, before the receiver starts. Off, nothing
 * changes for the TVs that decode in hardware. */
void airtizen_software_video_set(int enabled);
int airtizen_software_video(void);
/* Frames per second to ask a sender for, from its model name ("iPhone14,2"). */
unsigned airtizen_software_video_fps(const char *model);
#ifdef __cplusplus
}
#endif
#endif
