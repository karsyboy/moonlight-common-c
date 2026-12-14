#include "PyroWave.h"
#include "Limelight-internal.h"
#include <stdlib.h>
#include <assert.h>
#include <limits.h>
#include <stdio.h>
// Platform.h defines NDEBUG unless LC_DEBUG; these checks must run.
#undef NDEBUG
#include <assert.h>

static unsigned delivered;
static const unsigned char payload[2000] = {0, 0, 1, 0x67, 0, 0, 1, 0x68};
static const unsigned char* expectedPayload = payload;
static size_t expectedPayloadSize = sizeof(payload);
static int submit(PDECODE_UNIT du) {
    assert(du->fullLength == (int)expectedPayloadSize);
    size_t offset = 0;
    for (PLENTRY e = du->bufferList; e; e = e->next) {
        assert(e->bufferType == BUFFER_TYPE_PICDATA);
        assert(e->length <= expectedPayloadSize - offset);
        assert(!memcmp(e->data, expectedPayload + offset, e->length));
        offset += e->length;
    }
    assert(offset == expectedPayloadSize); delivered++;
    return DR_OK;
}
static void send_packet(unsigned frame, unsigned spi, bool first) {
    const size_t bytes = sizeof(RTP_PACKET) + sizeof(NV_VIDEO_PACKET) + 1376;
    const size_t entryOffset = (bytes + 15) & ~(size_t)15;
    char *allocation = calloc(1, entryOffset + sizeof(RTPV_QUEUE_ENTRY));
    assert(allocation);
    PRTP_PACKET rtp = (PRTP_PACKET)allocation;
    PNV_VIDEO_PACKET nv = (PNV_VIDEO_PACKET)(rtp + 1);
    nv->frameIndex = frame; nv->streamPacketIndex = spi << 8;
    nv->flags = FLAG_CONTAINS_PIC_DATA | (first ? FLAG_SOF : FLAG_EOF);
    char *data = (char*)(nv + 1);
    if (first) {
        data[0] = 1; data[3] = 2;
        const unsigned last = sizeof(payload) - 1368;
        data[4] = last & 255; data[5] = last >> 8;
        memcpy(data + 8, payload, 1368);
    }
    else memcpy(data, payload + 1368, sizeof(payload) - 1368);
    PRTPV_QUEUE_ENTRY entry = (PRTPV_QUEUE_ENTRY)(allocation + entryOffset);
    entry->packet = rtp; entry->length = bytes;
    entry->receiveTimeUs = 100000 + frame * 16667;
    queueRtpPacket(entry);
}
static void test_reassembly(void) {
    NegotiatedVideoFormat = VIDEO_FORMAT_PYROWAVE_HDR10_444;
    AppVersionQuad[2] = 450;
    VideoCallbacks.capabilities = CAPABILITY_DIRECT_SUBMIT;
    VideoCallbacks.submitDecodeUnit = submit;
    initializeVideoDepacketizer(1392);
    unsigned spi = 0;
    for (unsigned frame = 1; frame <= 12; frame++) {
        if (frame == 4) { notifyFrameLost(frame, false); spi += 2; continue; }
        send_packet(frame, spi++, true);
        send_packet(frame, spi++, false);
    }
    assert(delivered == 11);
    destroyVideoDepacketizer();
}

static void send_large_frame(unsigned frame, unsigned* spi, const unsigned char* framePayload,
                             size_t framePayloadSize, unsigned packetCount) {
    const size_t shardPayloadSize = 1376;
    assert(framePayloadSize + 8 == (size_t)packetCount * shardPayloadSize);
    for (unsigned i = 0; i < packetCount; i++) {
        const size_t bytes = sizeof(RTP_PACKET) + sizeof(NV_VIDEO_PACKET) + shardPayloadSize;
        const size_t entryOffset = (bytes + 15) & ~(size_t)15;
        char* allocation = calloc(1, entryOffset + sizeof(RTPV_QUEUE_ENTRY));
        assert(allocation);
        PRTP_PACKET rtp = (PRTP_PACKET)allocation;
        PNV_VIDEO_PACKET nv = (PNV_VIDEO_PACKET)(rtp + 1);
        nv->frameIndex = frame;
        nv->streamPacketIndex = (*spi)++ << 8;
        nv->flags = FLAG_CONTAINS_PIC_DATA |
                    (i == 0 ? FLAG_SOF : 0) |
                    (i + 1 == packetCount ? FLAG_EOF : 0);
        char* data = (char*)(nv + 1);
        const size_t logicalOffset = (size_t)i * shardPayloadSize;
        if (i == 0) {
            data[0] = 1;
            data[3] = 2;
            data[4] = shardPayloadSize & 255;
            data[5] = shardPayloadSize >> 8;
            memcpy(data + 8, framePayload, shardPayloadSize - 8);
        }
        else {
            memcpy(data, framePayload + logicalOffset - 8, shardPayloadSize);
        }
        PRTPV_QUEUE_ENTRY entry = (PRTPV_QUEUE_ENTRY)(allocation + entryOffset);
        entry->packet = rtp;
        entry->length = bytes;
        entry->receiveTimeUs = 100000 + frame * 8333;
        queueRtpPacket(entry);
    }
}

static void test_large_packet_count_reassembly(void) {
    NegotiatedVideoFormat = VIDEO_FORMAT_PYROWAVE;
    AppVersionQuad[2] = 450;
    VideoCallbacks.capabilities = CAPABILITY_DIRECT_SUBMIT;
    VideoCallbacks.submitDecodeUnit = submit;
    initializeVideoDepacketizer(1392);
    unsigned spi = 0;
    unsigned frame = 1;
    const unsigned before = delivered;
    // 276 = 6 GSO chunks, 322 = exactly 7, 323 = 7 + 1 shard,
    // and 368 = exactly 8 with the host's 46-segment GSO payload cap.
    const unsigned packetCounts[] = {276, 322, 323, 368, 361};
    for (unsigned i = 0; i < sizeof(packetCounts) / sizeof(packetCounts[0]); i++, frame++) {
        const size_t size = (size_t)packetCounts[i] * 1376 - 8;
        unsigned char* largePayload = malloc(size);
        assert(largePayload);
        for (size_t j = 0; j < size; j++) largePayload[j] = (unsigned char)(j * 131u + frame);
        expectedPayload = largePayload;
        expectedPayloadSize = size;
        send_large_frame(frame, &spi, largePayload, size, packetCounts[i]);
        free(largePayload);
    }
    expectedPayload = payload;
    expectedPayloadSize = sizeof(payload);
    assert(delivered == before + sizeof(packetCounts) / sizeof(packetCounts[0]));
    destroyVideoDepacketizer();
}

// Every PyroWave format, as {chroma444, hdr10}.
static const int pyroFormats[4] = {VIDEO_FORMAT_PYROWAVE, VIDEO_FORMAT_PYROWAVE_444,
                                   VIDEO_FORMAT_PYROWAVE_HDR10, VIDEO_FORMAT_PYROWAVE_HDR10_444};
static const char* pyroProfileTokens[4] = {"420-sdr8", "444-sdr8", "420-hdr10", "444-hdr10"};

// Pyroshine's DESCRIBE for the given formats, with or without announceFormat.
static void pyroshineDescribe(char* out, size_t size, const int* supported, int announce) {
    char profiles[64] = "";
    for (int i = 0; i < 4; i++) if (supported[i]) { strcat(profiles, pyroProfileTokens[i]); strcat(profiles, " "); }
    snprintf(out, size, "a=x-ss-pyrowave.version:1\r\na=rtpmap:99 PYROWAVE/90000\r\n"
             "a=x-ss-pyrowave.bitstream:186f0393\r\na=x-ss-pyrowave.dialects:native-wire-v1 record-framed\r\n"
             "a=x-ss-pyrowave.profiles:%s\r\n%s", profiles, announce ? "a=x-ss-pyrowave.announceFormat:100\r\n" : "");
}

// The ServerCodecModeSupport hosts send, for {420, 444, HDR}: Pyroshine up to
// 0.24 (fork + legacy bits), Pyroshine from 0.25 (upstream bits where a fork
// reader takes them correctly, plus legacy bits), and a Vibepollo-style
// legacy record host.
static int legacyBits(int c420, int c444, int hdr) {
    return (c420 ? SCM_PYROWAVE_LEGACY : 0) | (c444 ? SCM_PYROWAVE_LEGACY_444 : 0) |
           (hdr ? SCM_PYROWAVE_LEGACY_HDR : 0) | (c444 && hdr ? SCM_PYROWAVE_RECORD_HDR444 : 0);
}
static int pyroshine024(int c420, int c444, int hdr) {
    return (c420 ? SCM_PYROWAVE_FORK : 0) | (c444 ? SCM_PYROWAVE_FORK_444 : 0) |
           (hdr ? SCM_PYROWAVE_FORK_HDR : 0) | legacyBits(c420, c444, hdr);
}
static int pyroshineUpstream(int c420, int c444, int hdr) {
    const int upstream = (c420 ? SCM_PYROWAVE | (hdr ? SCM_PYROWAVE_HDR10 : 0) : 0) |
                         (c444 ? SCM_PYROWAVE_444 | (hdr ? SCM_PYROWAVE_HDR10_444 : 0) : 0);
    const int forkReading = upstream & SCM_MASK_PYROWAVE_FORK;
    const int forkTruth = pyroshine024(c420, c444, hdr) & SCM_MASK_PYROWAVE_FORK;
    return (forkReading == 0 || forkReading == forkTruth ? upstream : 0) | legacyBits(c420, c444, hdr);
}

static void test_layouts_and_announce_formats(void) {
    char sdp[512];
    // Upstream's values are what Limelight.h defines, disjoint from every
    // conventional codec, MPEG-2/H.263+ and the older PyroWave layouts' bits
    // where those differ.
    assert(SCM_PYROWAVE == 0x08000000 && SCM_PYROWAVE_444 == 0x10000000 &&
           SCM_PYROWAVE_HDR10 == 0x20000000 && SCM_PYROWAVE_HDR10_444 == 0x40000000);
    assert(VIDEO_FORMAT_PYROWAVE == 0x01000000 && VIDEO_FORMAT_PYROWAVE_444 == 0x02000000 &&
           VIDEO_FORMAT_PYROWAVE_HDR10 == 0x04000000 && VIDEO_FORMAT_PYROWAVE_HDR10_444 == 0x08000000 &&
           VIDEO_FORMAT_MASK_PYROWAVE == 0x0F000000);
    assert(!(SCM_MASK_PYROWAVE & (SCM_MASK_H264 | SCM_MASK_HEVC | SCM_MASK_AV1 | SCM_MPEG2 | SCM_H263P |
                                  SCM_MASK_PYROWAVE_LEGACY | SCM_PYROWAVE_RECORD_HDR444)));
    assert(!(SCM_MASK_PYROWAVE & 0x80000000u));
    assert(!(VIDEO_FORMAT_MASK_PYROWAVE & (VIDEO_FORMAT_MASK_H264 | VIDEO_FORMAT_MASK_H265 | VIDEO_FORMAT_MASK_AV1 |
                                           VIDEO_FORMAT_MASK_MPEG2 | VIDEO_FORMAT_MASK_H263P)));
    for (int i = 0; i < 4; i++) {
        PYROWAVE_VIDEO_PROFILE profile = LiPyroWaveProfile(pyroFormats[i]);
        assert(profile.chroma444 == (i & 1) && profile.hdr10 == (i >> 1) && profile.bitDepth == (i >> 1 ? 10 : 8));
        assert(LiPyroWaveVideoFormat(i & 1, i >> 1) == pyroFormats[i]);
        assert(!!(pyroFormats[i] & VIDEO_FORMAT_MASK_YUV444) == (i & 1));
        assert(!!(pyroFormats[i] & VIDEO_FORMAT_MASK_HDR) == (i >> 1));
        assert(!(pyroFormats[i] & VIDEO_FORMAT_MASK_10BIT));
    }

    // Every probe result of a Pyroshine host, through every client request.
    for (int set = 1; set < 8; set++) {
        const int c420 = set & 1, c444 = !!(set & 2), hdr = !!(set & 4);
        if (!c420 && !c444) continue;
        const int supported[4] = {c420, c444, c420 && hdr, c444 && hdr};
        const int upstreamModes = (supported[0] ? SCM_PYROWAVE : 0) | (supported[1] ? SCM_PYROWAVE_444 : 0) |
                                  (supported[2] ? SCM_PYROWAVE_HDR10 : 0) | (supported[3] ? SCM_PYROWAVE_HDR10_444 : 0);
        const struct { int modes; int announce; int layout; int format; } hosts[] = {
            // Pyroshine 0.24: fork bits, no announceFormat.
            {pyroshine024(c420, c444, hdr) | SCM_H264, 0, PYROWAVE_SCM_LAYOUT_FORK, PYROWAVE_FORK_BITSTREAM_FORMAT},
            // Pyroshine from 0.25 asks for 100 whatever bits it sends.
            {pyroshineUpstream(c420, c444, hdr) | SCM_H264, 1, -1, PYROWAVE_BITSTREAM_FORMAT},
            // The same bits without the attribute: 100 on upstream bits, 3 on legacy ones.
            {pyroshineUpstream(c420, c444, hdr) | SCM_H264, 0, -1, -1},
        };
        for (unsigned h = 0; h < sizeof(hosts) / sizeof(hosts[0]); h++) {
            pyroshineDescribe(sdp, sizeof(sdp), supported, hosts[h].announce);
            assert(LiPyroWaveAdvertisedModes(hosts[h].modes) == upstreamModes);
            // Applications strip SCM_MASK_PYROWAVE_ANY and expect no unknown bits left.
            assert(!(hosts[h].modes & ~(SCM_MASK_PYROWAVE_ANY | SCM_H264)));
            const int layout = LiPyroWaveScmLayout(hosts[h].modes);
            if (hosts[h].layout >= 0) assert(layout == hosts[h].layout);
            for (int i = 0; i < 4; i++) {
                PYROWAVE_NEGOTIATION n = LiNegotiatePyroWave(pyroFormats[i], hosts[h].modes, sdp);
                assert(n.format == (supported[i] ? pyroFormats[i] : 0));
                assert(!!n.error == !supported[i]);
                if (!n.format) continue;
                assert(n.dialect == PYROWAVE_DIALECT_NATIVE_WIRE_V1 && n.layout == layout);
                const int expected = hosts[h].format >= 0 ? hosts[h].format :
                                     layout == PYROWAVE_SCM_LAYOUT_UPSTREAM ? PYROWAVE_BITSTREAM_FORMAT :
                                     PYROWAVE_LEGACY_BITSTREAM_FORMAT;
                assert(n.bitStreamFormat == expected);
            }
        }
    }

    // A Vibepollo-style legacy record host: discrete legacy HDR bits, record
    // dialect, no profiles, bitStreamFormat 3.
    const char* records = "a=rtpmap:99 PYROWAVE/90000\r\na=x-ss-pyrowave.bitstream:186f0393\r\n";
    {
        const int vibepollo = SCM_PYROWAVE_LEGACY | SCM_PYROWAVE_LEGACY_444 | SCM_PYROWAVE_LEGACY_HDR | SCM_H264;
        for (int i = 0; i < 4; i++) {
            PYROWAVE_NEGOTIATION n = LiNegotiatePyroWave(pyroFormats[i], vibepollo, records);
            // HDR10 4:4:4 needs the record bit 0x04000000, which this host lacks.
            assert(n.format == (i == 3 ? 0 : pyroFormats[i]));
            if (n.format) assert(n.dialect == PYROWAVE_DIALECT_RECORD_FRAMED && n.bitStreamFormat == 3 &&
                                 n.layout == PYROWAVE_SCM_LAYOUT_LEGACY);
            n = LiNegotiatePyroWave(pyroFormats[i], vibepollo | SCM_PYROWAVE_RECORD_HDR444, records);
            assert(n.format == pyroFormats[i] && n.bitStreamFormat == 3);
        }
        // HDR10 4:4:4 alone does not mean HDR10 4:2:0.
        assert(!LiSelectPyroWaveFormat(VIDEO_FORMAT_PYROWAVE_HDR10, SCM_PYROWAVE_LEGACY | SCM_PYROWAVE_LEGACY_444 |
                                       SCM_PYROWAVE_RECORD_HDR444, records));
        // A native legacy host's 0x02000000 covers either chroma mode.
        const char* native = "v=0\r\na=x-ss-pyrowave.version:1\r\n";
        assert(LiSelectPyroWaveFormat(VIDEO_FORMAT_PYROWAVE_HDR10_444, SCM_MASK_PYROWAVE_LEGACY, native) ==
               VIDEO_FORMAT_PYROWAVE_HDR10_444);
    }
    // A record host on upstream's bits (Vibepollo after a move), without the
    // attribute: bit 27 selects 100.
    {
        PYROWAVE_NEGOTIATION n = LiNegotiatePyroWave(VIDEO_FORMAT_PYROWAVE_HDR10_444, SCM_MASK_PYROWAVE | SCM_H264, records);
        assert(n.format == VIDEO_FORMAT_PYROWAVE_HDR10_444 && n.bitStreamFormat == 100 &&
               n.dialect == PYROWAVE_DIALECT_RECORD_FRAMED && n.layout == PYROWAVE_SCM_LAYOUT_UPSTREAM);
        n = LiNegotiatePyroWave(VIDEO_FORMAT_PYROWAVE_444, SCM_PYROWAVE | SCM_PYROWAVE_HDR10, records);
        assert(!n.format && n.error);
    }
    // announceFormat: the host's known choice wins, an unknown one is ignored,
    // a duplicate is an error.
    {
        const int all[4] = {1, 1, 1, 1};
        const int modes = pyroshine024(1, 1, 1);
        const char* values[] = {"100", "16", "3", "101", "x"};
        const int expected[] = {100, 16, 3, 16, 16};
        for (int i = 0; i < 5; i++) {
            pyroshineDescribe(sdp, sizeof(sdp), all, 0);
            snprintf(sdp + strlen(sdp), sizeof(sdp) - strlen(sdp), "a=x-ss-pyrowave.announceFormat:%s\r\n", values[i]);
            PYROWAVE_NEGOTIATION n = LiNegotiatePyroWave(VIDEO_FORMAT_PYROWAVE, modes, sdp);
            assert(n.format == VIDEO_FORMAT_PYROWAVE && n.bitStreamFormat == expected[i]);
        }
        pyroshineDescribe(sdp, sizeof(sdp), all, 1);
        strcat(sdp, "a=x-ss-pyrowave.announceFormat:100\r\n");
        assert(LiNegotiatePyroWave(VIDEO_FORMAT_PYROWAVE, modes, sdp).error);
    }
    // An MPEG-2/H.263+ host: legacy-looking bits, no PyroWave DESCRIBE.
    for (int i = 0; i < 4; i++) {
        assert(!LiSelectPyroWaveFormat(pyroFormats[i], SCM_MPEG2 | SCM_H263P | SCM_H264, "v=0\r\na=rtpmap:96 H264/90000\r\n"));
    }
    assert(LiPyroWaveScmLayout(SCM_H264 | SCM_HEVC | SCM_AV1_MAIN8) == PYROWAVE_SCM_LAYOUT_NONE);
    assert(LiPyroWaveAdvertisedModes(SCM_H264 | SCM_HEVC) == 0);
}

int main(void) {
    const char *v1 = "v=0\r\na=x-ss-pyrowave.version:1\r\n";
    const int modes = SCM_MASK_PYROWAVE | SCM_H264 | SCM_HEVC | SCM_AV1_MAIN8;
    const int legacy = VIDEO_FORMAT_MASK_H264 | VIDEO_FORMAT_MASK_H265 | VIDEO_FORMAT_MASK_AV1;
    assert(!(legacy & VIDEO_FORMAT_MASK_PYROWAVE));
    assert(LiSelectPyroWaveFormat(legacy, modes, v1) == 0); // Automatic stays conventional.
    assert(LiSelectPyroWaveFormat(VIDEO_FORMAT_PYROWAVE, 0, v1) == 0); // Old server.
    assert(LiSelectPyroWaveFormat(VIDEO_FORMAT_PYROWAVE, modes, NULL) == 0);
    assert(LiSelectPyroWaveFormat(VIDEO_FORMAT_PYROWAVE, modes, "a=x-ss-pyrowave.version:2\r\n") == 0);
    assert(LiSelectPyroWaveFormat(VIDEO_FORMAT_PYROWAVE, modes, "a=x-ss-pyrowave.version:10\r\n") == 0);
    for (int i = 0; i < 4; i++) {
        assert(LiSelectPyroWaveFormat(pyroFormats[i], modes, v1) == pyroFormats[i]);
        if (i >= 2) assert(LiSelectPyroWaveFormat(pyroFormats[i], modes & ~(SCM_PYROWAVE_HDR10 | SCM_PYROWAVE_HDR10_444), v1) == 0);
    }
    assert(LiSelectPyroWaveFormat(VIDEO_FORMAT_MASK_PYROWAVE, SCM_PYROWAVE, v1) == VIDEO_FORMAT_PYROWAVE);
    const char *records = "a=rtpmap:99 PYROWAVE/90000\r\na=x-ss-pyrowave.bitstream:186f0393\r\na=x-ss-pyrowave.dialects:record-framed\r\n";
    const char *both = "a=rtpmap:99 PYROWAVE/90000\r\na=x-ss-pyrowave.bitstream:186f0393\r\na=x-ss-pyrowave.version:1\r\na=x-ss-pyrowave.dialects:native-wire-v1 record-framed\r\n";
    assert(LiNegotiatePyroWave(VIDEO_FORMAT_PYROWAVE, modes, both).dialect == PYROWAVE_DIALECT_NATIVE_WIRE_V1);
    // The extended FEC block layout is used only when the host offers exactly it.
    {
        char sdp[512];
        snprintf(sdp, sizeof(sdp), "%sa=x-ss-pyrowave.fecBlocks:16\r\n", both);
        PYROWAVE_NEGOTIATION n = LiNegotiatePyroWave(VIDEO_FORMAT_PYROWAVE, modes, sdp);
        assert(n.format && n.extendedFecBlocks && !n.error);
        assert(!LiNegotiatePyroWave(VIDEO_FORMAT_PYROWAVE, modes, both).extendedFecBlocks);
        snprintf(sdp, sizeof(sdp), "%sa=x-ss-pyrowave.fecBlocks:32\r\n", both);
        n = LiNegotiatePyroWave(VIDEO_FORMAT_PYROWAVE, modes, sdp);
        assert(n.format && !n.extendedFecBlocks && !n.error); // A newer host's layout: keep four blocks.
        snprintf(sdp, sizeof(sdp), "%sa=x-ss-pyrowave.fecBlocks:16\r\na=x-ss-pyrowave.fecBlocks:16\r\n", both);
        assert(LiNegotiatePyroWave(VIDEO_FORMAT_PYROWAVE, modes, sdp).error);
    }
    // The client link speed is sent only to a host that offers exactly "1".
    {
        char sdp[512];
        assert(!LiNegotiatePyroWave(VIDEO_FORMAT_PYROWAVE, modes, both).linkMbpsOffered);
        snprintf(sdp, sizeof(sdp), "%sa=x-ss-pyrowave.linkMbps:1\r\n", both);
        PYROWAVE_NEGOTIATION n = LiNegotiatePyroWave(VIDEO_FORMAT_PYROWAVE, modes, sdp);
        assert(n.format && n.linkMbpsOffered && !n.error);
        snprintf(sdp, sizeof(sdp), "%sa=x-ss-pyrowave.linkMbps:2\r\n", both);
        n = LiNegotiatePyroWave(VIDEO_FORMAT_PYROWAVE, modes, sdp);
        assert(n.format && !n.linkMbpsOffered && !n.error); // A newer host's extension: send nothing.
        snprintf(sdp, sizeof(sdp), "%sa=x-ss-pyrowave.linkMbps:1\r\na=x-ss-pyrowave.linkMbps:1\r\n", both);
        assert(LiNegotiatePyroWave(VIDEO_FORMAT_PYROWAVE, modes, sdp).error);
    }
    for (int i = 0; i < 4; i++) {
        const int f = pyroFormats[i];
        PYROWAVE_NEGOTIATION n = LiNegotiatePyroWave(f, modes | SCM_PYROWAVE_RECORD_HDR444, records);
        assert(n.dialect == PYROWAVE_DIALECT_RECORD_FRAMED && n.format == f && n.bitStreamFormat == 100);
        // A legacy record host aliases HDR 4:4:4.
        const int legacyModes = SCM_MASK_PYROWAVE_LEGACY | SCM_H264;
        if (f == VIDEO_FORMAT_PYROWAVE_HDR10_444) assert(!LiSelectPyroWaveFormat(f, legacyModes, records));
        n = LiNegotiatePyroWave(f, legacyModes | SCM_PYROWAVE_RECORD_HDR444, records);
        assert(n.format == f && n.bitStreamFormat == 3);
    }
    assert(LiPyroWaveAdvertisedModes(SCM_MASK_PYROWAVE | SCM_H264) == SCM_MASK_PYROWAVE);
    assert(LiPyroWaveAdvertisedModes(SCM_MASK_PYROWAVE_FORK) == SCM_MASK_PYROWAVE);
    assert(LiPyroWaveAdvertisedModes(SCM_MASK_PYROWAVE_LEGACY | SCM_PYROWAVE_RECORD_HDR444) == SCM_MASK_PYROWAVE);
    assert(LiPyroWaveAdvertisedModes(SCM_PYROWAVE_LEGACY_444 | SCM_PYROWAVE_RECORD_HDR444) ==
           (SCM_PYROWAVE_444 | SCM_PYROWAVE_HDR10_444));
    // A host with only the legacy bits is PyroWave only with PyroWave's DESCRIBE
    // attributes; it then gets the legacy bitStreamFormat.
    for (int i = 0; i < 4; i++) {
        const int f = pyroFormats[i];
        PYROWAVE_NEGOTIATION n = LiNegotiatePyroWave(f, SCM_MASK_PYROWAVE_LEGACY | SCM_H264, v1);
        assert(n.format == f && n.bitStreamFormat == 3 && n.dialect == PYROWAVE_DIALECT_NATIVE_WIRE_V1);
        n = LiNegotiatePyroWave(f, modes, v1);
        assert(n.format == f && n.bitStreamFormat == 100);
    }
    test_layouts_and_announce_formats();
    const char *invalid[] = {
        "a=x-ss-pyrowave.version:1\na=x-ss-pyrowave.version:1\n",
        "a=x-ss-pyrowave.version:\n",
        "a=x-ss-pyrowave.version:1\na=x-ss-pyrowave.dialects:record-framed\n",
        "a=rtpmap:99 PYROWAVE/90000-bogus\na=x-ss-pyrowave.bitstream:186f0393\n",
        "a=rtpmap:99 PYROWAVE/90000\na=x-ss-pyrowave.bitstream:unknown\n",
        "a=x-ss-pyrowave.version:1\na=x-ss-pyrowave.profiles:444-hdr10\n",
    };
    for (unsigned i = 0; i < sizeof(invalid)/sizeof(invalid[0]); ++i) {
        PYROWAVE_NEGOTIATION n = LiNegotiatePyroWave(VIDEO_FORMAT_PYROWAVE, modes, invalid[i]);
        assert(!n.format && n.error);
    }
    assert(LiSelectPyroWaveFormat(VIDEO_FORMAT_PYROWAVE, modes, "a=x-ss-pyrowave.version:1 \r\n") == VIDEO_FORMAT_PYROWAVE);
    assert(LiPyroWaveFrameBudget(200000, 60) == 416664);
    assert(LiPyroWaveFrameBudget(1000000, 120) == 1041664);
    assert(LiPyroWaveFrameBudget(2000000, 120) == 2083332);
    assert(LiPyroWaveFrameBudget(2000000, 60) == 0); // Transport frame bound.
    const int boundaryRatesKbps[] = {400000, 424000, 425000, 426000, 500000, 750000, 1000000, 2000000};
    for (unsigned i = 0; i < sizeof(boundaryRatesKbps) / sizeof(boundaryRatesKbps[0]); i++) {
        const uint64_t expected = ((uint64_t)boundaryRatesKbps[i] * 1000 / (120 * 8)) & ~(uint64_t)3;
        assert(LiPyroWaveFrameBudget(boundaryRatesKbps[i], 120) == expected);
    }
    assert(LiPyroWaveFrameBudget(INT_MAX, 60) == 0);
    assert(LiPyroWaveFrameBudget(-1, 60) == 0);
    assert(LiPyroWaveFrameBudget(200000, 0) == 0);
    LiInitializeStreamConfiguration(&StreamConfig);
    StreamConfig.width = 1920; StreamConfig.height = 1080; StreamConfig.fps = 60;
    StreamConfig.packetSize = 1392; StreamConfig.bitrate = 200000;
    StreamConfig.audioConfiguration = AUDIO_CONFIGURATION_STEREO;
    StreamConfig.streamingRemotely = STREAM_CFG_LOCAL;
    AppVersionQuad[0] = 7; AppVersionQuad[1] = 1; AppVersionQuad[2] = 431; AppVersionQuad[3] = -1;
    ((struct sockaddr_in*)&RemoteAddr)->sin_family = AF_INET;
    ((struct sockaddr_in*)&RemoteAddr)->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    RtspPortNumber = 48010; VideoPortNumber = 47998;
    const int formats[] = {VIDEO_FORMAT_H264, VIDEO_FORMAT_H265, VIDEO_FORMAT_AV1_MAIN8,
                          VIDEO_FORMAT_PYROWAVE, VIDEO_FORMAT_PYROWAVE_HDR10_444};
    for (unsigned i = 0; i < sizeof(formats) / sizeof(formats[0]); i++) {
        NegotiatedVideoFormat = formats[i]; int length;
        char* payload = getSdpPayloadForStreamConfig(14, &length);
        assert(payload && length > 0);
        char expected[80];
        snprintf(expected, sizeof(expected), "a=x-nv-vqos[0].bitStreamFormat:%u \r\n", i < 3 ? i : 100);
        assert(strstr(payload, expected));
        // PyroWave announces the value DESCRIBE negotiated.
        if (i >= 3) {
            const int announced[] = {100, 16, 3};
            for (unsigned j = 0; j < 3; j++) {
                NegotiatedPyroWaveBitStreamFormat = announced[j];
                char* other = getSdpPayloadForStreamConfig(14, &length);
                snprintf(expected, sizeof(expected), "a=x-nv-vqos[0].bitStreamFormat:%d \r\n", announced[j]);
                assert(other && strstr(other, expected));
                free(other);
            }
            NegotiatedPyroWaveBitStreamFormat = 0;
        }
        assert(!!strstr(payload, "a=x-ss-pyrowave.version:1 \r\n") == (i >= 3));
        assert(!strstr(payload, "x-ss-pyrowave.fecBlocks"));
        if (i == 4) {
            assert(strstr(payload, "a=x-ss-video[0].chromaSamplingType:1 \r\n"));
            assert(strstr(payload, "a=x-nv-video[0].dynamicRangeMode:1 \r\n"));
        }
        free(payload);
        // Echoed only when this handshake negotiated it, and only with PyroWave.
        NegotiatedPyroWaveExtendedFecBlocks = true;
        payload = getSdpPayloadForStreamConfig(14, &length);
        assert(payload);
        assert(!!strstr(payload, "a=x-ss-pyrowave.fecBlocks:16 \r\n") == (i >= 3));
        free(payload);
        NegotiatedPyroWaveExtendedFecBlocks = false;
        // The wired link speed goes only to a host that offered to take it,
        // only with PyroWave, and never as 0 (unknown or Wi-Fi).
        StreamConfig.pyrowaveLinkMbps = 2500;
        payload = getSdpPayloadForStreamConfig(14, &length);
        assert(payload && !strstr(payload, "x-ss-pyrowave.linkMbps"));
        free(payload);
        NegotiatedPyroWaveLinkMbps = true;
        payload = getSdpPayloadForStreamConfig(14, &length);
        assert(payload);
        assert(!!strstr(payload, "a=x-ss-pyrowave.linkMbps:2500 \r\n") == (i >= 3));
        free(payload);
        StreamConfig.pyrowaveLinkMbps = 0;
        payload = getSdpPayloadForStreamConfig(14, &length);
        assert(payload && !strstr(payload, "x-ss-pyrowave.linkMbps"));
        free(payload);
        NegotiatedPyroWaveLinkMbps = false;
    }
    test_reassembly();
    test_large_packet_count_reassembly();
    puts("H264/HEVC/AV1/PyroWave SDP + HDR/444/rate/reassembly/loss tests passed");
}
