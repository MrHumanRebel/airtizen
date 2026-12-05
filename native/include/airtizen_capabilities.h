#ifndef AIRTIZEN_CAPABILITIES_H
#define AIRTIZEN_CAPABILITIES_H
#include <stdint.h>
/* Audio, mirroring, rotation, legacy pairing and RAOP. Photo upload/cache. Video URL playback
 * (bit 0) and HTTP Live Streaming (bit 4, YouTube "mlhls" via FCUP). Do not advertise slideshow,
 * DRM, multiroom or unsupported authentication modes. */
#define AIRTIZEN_FEATURES 0x4803a393ULL
#define AIRTIZEN_NATIVE_FEATURES_TXT "0x4803a393,0x0"
#define AIRTIZEN_FEATURES_TXT "features=" AIRTIZEN_NATIVE_FEATURES_TXT
#define AIRTIZEN_SOURCE_VERSION "220.68"
/* Explicit developer experiment requested for the iOS discovery investigation.
 * This changes advertised negotiation data, not the implemented feature set. */
/* UxPlay's set plus bits 0 (Video) and 4 (HLS), as UxPlay advertises with -hls:
 * without them the YouTube app sends only audio. */
#define AIRTIZEN_UXPLAY_TEST_FEATURES 0x5A7FFEF7ULL
#define AIRTIZEN_UXPLAY_TEST_FEATURES_TXT "0x5A7FFEF7,0x0"
#ifdef __cplusplus
extern "C" {
#endif
int airtizen_discovery_set_profile(const char *profile);
const char *airtizen_discovery_profile(void);
const char *airtizen_discovery_model(void);
const char *airtizen_discovery_features_txt(void);
uint64_t airtizen_discovery_features(void);
#ifdef __cplusplus
}
#endif
#endif
