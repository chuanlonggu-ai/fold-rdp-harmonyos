// The pinned common-c builds the SDP after the authenticated RTSP DESCRIBE.
// Refuse ANNOUNCE (and therefore PLAY) if any desktop or input channel would
// remain unprotected. Linking only the product target keeps upstream immutable.
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

extern char* __real_getSdpPayloadForStreamConfig(int version, int* length);
extern uint32_t EncryptionFeaturesSupported;
extern uint32_t EncryptionFeaturesEnabled;
extern bool AudioEncryptionEnabled;

// Sunshine feature bits from the pinned Limelight-internal.h.
enum { RequiredChannels = 0x01u | 0x02u | 0x04u }; // control v2, video, audio

char* __wrap_getSdpPayloadForStreamConfig(int version, int* length)
{
    if ((EncryptionFeaturesSupported & RequiredChannels) != RequiredChannels) return NULL;
    char* payload = __real_getSdpPayloadForStreamConfig(version, length);
    if ((EncryptionFeaturesEnabled & RequiredChannels) != RequiredChannels || !AudioEncryptionEnabled) {
        free(payload);
        return NULL;
    }
    return payload;
}
