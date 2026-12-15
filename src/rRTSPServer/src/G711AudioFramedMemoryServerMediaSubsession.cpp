/**
 * @file G711AudioFramedMemoryServerMediaSubsession.cpp
 * @brief RTSP subsession for the G.711 audio (PCMA / PCMU, 8 kHz mono) read from fshare.
 *
 * Static RTP payload types 8 (PCMA) and 0 (PCMU), one fshare frame per RTP packet
 */

#include "G711AudioFramedMemoryServerMediaSubsession.hh"
#include "SimpleRTPSink.hh"
#include "rRTSPServer.h"

extern int debug;

/** @brief Create the subsession. */
G711AudioFramedMemoryServerMediaSubsession*
G711AudioFramedMemoryServerMediaSubsession::createNew(UsageEnvironment& env, StreamReplicator *replicator,
                                                      Boolean reuseFirstSource, Boolean alaw) {
    return new G711AudioFramedMemoryServerMediaSubsession(env, replicator, reuseFirstSource, alaw);
}

/** @brief Called only by createNew(). */
G711AudioFramedMemoryServerMediaSubsession::G711AudioFramedMemoryServerMediaSubsession(UsageEnvironment& env,
        StreamReplicator *replicator, Boolean reuseFirstSource, Boolean alaw)
    : OnDemandServerMediaSubsession(env, reuseFirstSource), fReplicator(replicator), fALaw(alaw) {
}

/** @brief Destructor. */
G711AudioFramedMemoryServerMediaSubsession::~G711AudioFramedMemoryServerMediaSubsession() {}

/** @brief New replica of the G.711 source. */
FramedSource* G711AudioFramedMemoryServerMediaSubsession::createNewStreamSource(unsigned /*clientSessionId*/,
                                                                                unsigned& estBitrate) {
    estBitrate = 64; // kbps
    FramedSource* source = fReplicator->createStreamReplica();
    if (source == NULL) fprintf(stderr, "%lld: G711AudioFramedMemoryServerMediaSubsession - failed to create stream replica\n",
                                current_timestamp());
    return source;
}

/** @brief SimpleRTPSink PCMA (8) or PCMU (0), one frame per packet. */
RTPSink* G711AudioFramedMemoryServerMediaSubsession::createNewRTPSink(Groupsock* rtpGroupsock,
                                                                      unsigned char /*rtpPayloadTypeIfDynamic*/,
                                                                      FramedSource* /*inputSource*/) {
    return SimpleRTPSink::createNew(envir(), rtpGroupsock, fALaw ? 8 : 0, 8000, "audio",
                                    fALaw ? "PCMA" : "PCMU", 1, False /* one frame per packet */);
}
