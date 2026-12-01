// Private Sunshine/Moonlight protocol extension. No PyroWave library dependency.
#pragma once

#include "Limelight.h"
#include "SdpAttribute.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define PYROWAVE_STREAM_VERSION 1
#define RTP_RECV_PACKETS_BUFFERED 2048
#define PYROWAVE_RECV_PACKETS_BUFFERED 8192
#define PYROWAVE_RECOMMENDED_RMEM_MAX (32LL * 1024 * 1024)

// packetSize is negotiated; RTP permits a 16-byte header. Zero means invalid.
static inline int LiVideoReceiveBufferSize(int packetSize, int pyrowave) {
    int packets = pyrowave ? PYROWAVE_RECV_PACKETS_BUFFERED : RTP_RECV_PACKETS_BUFFERED;
    if (packetSize <= 0 || packetSize > INT32_MAX / packets - 16) return 0;
    return packets * (packetSize + 16);
}

typedef enum _PYROWAVE_RECEIVE_LIMIT_STATUS {
    PYROWAVE_RECEIVE_LIMIT_UNKNOWN,
    PYROWAVE_RECEIVE_LIMIT_ADEQUATE,
    PYROWAVE_RECEIVE_LIMIT_INADEQUATE
} PYROWAVE_RECEIVE_LIMIT_STATUS;
static inline PYROWAVE_RECEIVE_LIMIT_STATUS LiPyroWaveReceiveLimitStatus(int64_t limit, int packetSize) {
    int required = LiVideoReceiveBufferSize(packetSize, 1);
    if (limit <= 0 || !required) return PYROWAVE_RECEIVE_LIMIT_UNKNOWN;
    return limit < required ? PYROWAVE_RECEIVE_LIMIT_INADEQUATE : PYROWAVE_RECEIVE_LIMIT_ADEQUATE;
}

#define PYROWAVE_MAX_FRAME_BYTES (3u * 1024u * 1024u)
#define PYROWAVE_MAX_BITRATE_KBPS 2000000

// The block format was checked in both directions against Nonary's vendored
// 186f0393 codec. This ID describes the bitstream family, not the C API ABI.
#define PYROWAVE_BITSTREAM_ID "186f0393"
// The extended FEC block layout (up to 16 blocks per frame, see Video.h).
#define PYROWAVE_FEC_BLOCKS_ATTRIBUTE "x-ss-pyrowave.fecBlocks"
#define PYROWAVE_EXTENDED_FEC_BLOCKS_VALUE "16"
// Offered as "1"; answered with the client's wired link speed in Mb/s.
#define PYROWAVE_LINK_MBPS_ATTRIBUTE "x-ss-pyrowave.linkMbps"
#define PYROWAVE_LINK_MBPS_OFFER "1"
#define PYROWAVE_MAX_LINK_MBPS 1000000
// Record clients' HDR 4:4:4 alias, among the legacy bits (see Limelight.h).
#define SCM_PYROWAVE_RECORD_HDR444 0x04000000
// x-nv-vqos[0].bitStreamFormat: 16 since the bits moved; 3 to a legacy host
// (upstream gave 3 to MPEG-2).
#define PYROWAVE_BITSTREAM_FORMAT "16"
#define PYROWAVE_LEGACY_BITSTREAM_FORMAT "3"

typedef struct _PYROWAVE_NEGOTIATION {
    PYROWAVE_DIALECT dialect;
    int format;
    // The host offers the extended FEC block layout (see Video.h); echoed in ANNOUNCE.
    int extendedFecBlocks;
    // The host advertises only the legacy capability bits: announce the legacy
    // bitStreamFormat.
    int legacyWire;
    // The host takes the client's wired link speed in ANNOUNCE.
    int linkMbpsOffered;
    const char* error;
} PYROWAVE_NEGOTIATION;

// Space-separated setup capability tokens, never substring guesses.
static inline int LiPyroWaveHasToken(const char* list, const char* token) {
    size_t length = strlen(token);
    for (const char* pos = list; *pos;) {
        while (*pos == ' ' || *pos == '\t') ++pos;
        const char* end = pos;
        while (*end && *end != ' ' && *end != '\t') ++end;
        if ((size_t)(end - pos) == length && !memcmp(pos, token, length)) return 1;
        pos = end;
    }
    return 0;
}
static inline int LiPyroWaveHasRtpMap(const char* sdp) {
    const char* expected = "a=rtpmap:99 PYROWAVE/90000";
    size_t length = strlen(expected);
    for (const char* line = sdp; line && *line;) {
        const char* end = strchr(line, '\n');
        size_t bytes = end ? (size_t)(end-line) : strlen(line);
        while (bytes && (line[bytes-1] == '\r' || line[bytes-1] == ' ')) --bytes;
        if (bytes == length && !memcmp(line, expected, length)) return 1;
        line = end ? end+1 : NULL;
    }
    return 0;
}
// Wire bits terminate here. All downstream code uses local video format axes.
typedef struct _PYROWAVE_VIDEO_PROFILE {
    int chroma444;
    int bitDepth;
    int hdr10;
} PYROWAVE_VIDEO_PROFILE;
static inline PYROWAVE_VIDEO_PROFILE LiPyroWaveProfile(int format) {
    PYROWAVE_VIDEO_PROFILE p = {!!(format & VIDEO_FORMAT_PYROWAVE_444),
        format & VIDEO_FORMAT_PYROWAVE_HDR ? 10 : 8, !!(format & VIDEO_FORMAT_PYROWAVE_HDR)};
    return p;
}

static inline PYROWAVE_NEGOTIATION LiNegotiatePyroWave(int formats, int modes, const char* sdp) {
    PYROWAVE_NEGOTIATION n = {PYROWAVE_DIALECT_NONE, 0, 0, 0, 0, NULL};
    if (!(formats & VIDEO_FORMAT_MASK_PYROWAVE) || !sdp) return n;
    char version[32] = {0}, bitstream[32] = {0}, dialects[96] = {0}, profiles[128] = {0}, fecBlocks[16] = {0},
         linkMbps[16] = {0};
    int v = LiSdpAttributeValue(sdp, "x-ss-pyrowave.version", version, sizeof(version));
    int b = LiSdpAttributeValue(sdp, "x-ss-pyrowave.bitstream", bitstream, sizeof(bitstream));
    int d = LiSdpAttributeValue(sdp, "x-ss-pyrowave.dialects", dialects, sizeof(dialects));
    int p = LiSdpAttributeValue(sdp, "x-ss-pyrowave.profiles", profiles, sizeof(profiles));
    int f = LiSdpAttributeValue(sdp, PYROWAVE_FEC_BLOCKS_ATTRIBUTE, fecBlocks, sizeof(fecBlocks));
    int l = LiSdpAttributeValue(sdp, PYROWAVE_LINK_MBPS_ATTRIBUTE, linkMbps, sizeof(linkMbps));
    if (v < 0 || b < 0 || d < 0 || p < 0 || f < 0 || l < 0) { n.error = "Duplicate or oversized PyroWave capability attribute"; return n; }
    // Another offer value is a newer host's extension: send nothing.
    n.linkMbpsOffered = l && !strcmp(linkMbps, PYROWAVE_LINK_MBPS_OFFER);
    // Only the exact layout we implement is used. Another value is a layout of
    // a newer host; it keeps GameStream's four blocks rather than failing.
    n.extendedFecBlocks = f && !strcmp(fecBlocks, PYROWAVE_EXTENDED_FEC_BLOCKS_VALUE);
    if (b && strcmp(bitstream, PYROWAVE_BITSTREAM_ID)) {
        n.error = "PyroWave bitstream revision incompatible (client requires 186f0393)"; return n;
    }
    if (v) {
        if (strcmp(version, "1")) { n.error = "Unsupported PyroWave native wire version"; return n; }
        if (d && !LiPyroWaveHasToken(dialects, "native-wire-v1")) {
            n.error = "Contradictory PyroWave native version and dialect advertisement"; return n;
        }
        n.dialect = PYROWAVE_DIALECT_NATIVE_WIRE_V1;
    } else if (b && LiPyroWaveHasRtpMap(sdp) && (!d || LiPyroWaveHasToken(dialects, "record-framed"))) {
        // Vibepollo's documented default for clients announcing features bit 1.
        n.dialect = PYROWAVE_DIALECT_RECORD_FRAMED;
    } else { n.error = "Host does not advertise a supported PyroWave dialect and bitstream revision"; return n; }
    // The SDP proved a PyroWave host, so legacy bits (which upstream now uses
    // for MPEG-2 and H.263+) mean PyroWave here. A host with the current bits
    // has HDR orthogonal to chroma; a legacy record host aliases HDR 4:4:4.
    n.legacyWire = !(modes & SCM_MASK_PYROWAVE);
    int m420 = n.legacyWire ? SCM_PYROWAVE_LEGACY : SCM_PYROWAVE;
    int m444 = n.legacyWire ? SCM_PYROWAVE_LEGACY_444 : SCM_PYROWAVE_444;
    int mHdr = n.legacyWire ? SCM_PYROWAVE_LEGACY_HDR : SCM_PYROWAVE_HDR;
    int mHdr444 = n.legacyWire && n.dialect == PYROWAVE_DIALECT_RECORD_FRAMED ? SCM_PYROWAVE_RECORD_HDR444 : mHdr;
    int hdr = formats & VIDEO_FORMAT_PYROWAVE_HDR;
    if ((formats & VIDEO_FORMAT_PYROWAVE_444) && (modes & m444)) {
        if ((!hdr || (modes & mHdr444)) && (!p || LiPyroWaveHasToken(profiles, hdr ? "444-hdr10" : "444-sdr8"))) n.format = VIDEO_FORMAT_PYROWAVE_444 | hdr;
    }
    if (!n.format && (formats & VIDEO_FORMAT_PYROWAVE) && (modes & m420) && (!hdr || (modes & mHdr)) && (!p || LiPyroWaveHasToken(profiles, hdr ? "420-hdr10" : "420-sdr8")))
        n.format = VIDEO_FORMAT_PYROWAVE | hdr;
    if (!n.format) n.error = "Host does not support the requested PyroWave chroma/HDR profile";
    return n;
}
// The PyroWave modes /serverinfo advertises, in current bits, whether the host
// uses the current or the legacy ones. For checks before DESCRIBE only: a
// legacy bit may also be an MPEG-2/H.263+ host's, which LiNegotiatePyroWave()
// tells apart from DESCRIBE.
static inline int LiPyroWaveAdvertisedModes(int modes) {
    if (modes & SCM_MASK_PYROWAVE) return modes & SCM_MASK_PYROWAVE;
    int current = 0;
    if (modes & SCM_PYROWAVE_LEGACY) current |= SCM_PYROWAVE;
    if (modes & SCM_PYROWAVE_LEGACY_444) current |= SCM_PYROWAVE_444;
    if (modes & (SCM_PYROWAVE_LEGACY_HDR | SCM_PYROWAVE_RECORD_HDR444)) current |= SCM_PYROWAVE_HDR;
    return current;
}
static inline int LiSelectPyroWaveFormat(int formats, int modes, const char* sdp) {
    return LiNegotiatePyroWave(formats, modes, sdp).format;
}

// PyroWave expects bytes per frame, aligned down to a 32-bit word.
static inline size_t LiPyroWaveFrameBudget(int bitrateKbps, int fps) {
    if (bitrateKbps <= 0 || bitrateKbps > PYROWAVE_MAX_BITRATE_KBPS || fps <= 0 || fps > 240) return 0;
    uint64_t bytes = (uint64_t)bitrateKbps * 1000 / ((uint64_t)fps * 8);
    bytes &= ~(uint64_t)3;
    return bytes >= 1024 && bytes <= PYROWAVE_MAX_FRAME_BYTES - 8 ? (size_t)bytes : 0;
}
