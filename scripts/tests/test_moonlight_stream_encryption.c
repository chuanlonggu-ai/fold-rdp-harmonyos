// Exercise the SDP guard with a deterministic model of common-c negotiation.
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

uint32_t EncryptionFeaturesSupported, EncryptionFeaturesEnabled;
bool AudioEncryptionEnabled;
static unsigned generated;
char* getSdpPayloadForStreamConfig(int version, int* length) {
    (void)version;
    ++generated;
    *length = 3;
    char* data = malloc(3);
    assert(data);
    memcpy(data, "sdp", 3);
    return data;
}
extern char* __wrap_getSdpPayloadForStreamConfig(int version, int* length);
int main(void) {
    int length = 0;
    for (uint32_t mask = 0; mask < 7; ++mask) {
        EncryptionFeaturesSupported = mask;
        assert(!__wrap_getSdpPayloadForStreamConfig(7, &length));
    }
    assert(!generated);
    EncryptionFeaturesSupported = 7;
    AudioEncryptionEnabled = true;
    for (uint32_t mask = 0; mask < 7; ++mask) {
        EncryptionFeaturesEnabled = mask;
        assert(!__wrap_getSdpPayloadForStreamConfig(7, &length));
    }
    EncryptionFeaturesEnabled = 7;
    AudioEncryptionEnabled = false;
    assert(!__wrap_getSdpPayloadForStreamConfig(7, &length));
    AudioEncryptionEnabled = true;
    char* sdp = __wrap_getSdpPayloadForStreamConfig(7, &length);
    assert(sdp && length == 3 && !memcmp(sdp, "sdp", 3));
    free(sdp);
}
