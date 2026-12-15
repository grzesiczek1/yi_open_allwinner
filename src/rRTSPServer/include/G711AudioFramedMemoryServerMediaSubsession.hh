/**
 * @file G711AudioFramedMemoryServerMediaSubsession.hh
 * @brief RTSP subsession for the G.711 audio (PCMA / PCMU, 8 kHz mono) read from fshare.
 */

#ifndef _G711_AUDIO_FRAMED_MEMORY_SERVER_MEDIA_SUBSESSION_HH
#define _G711_AUDIO_FRAMED_MEMORY_SERVER_MEDIA_SUBSESSION_HH

#include "OnDemandServerMediaSubsession.hh"
#include "StreamReplicator.hh"

/** @brief RTSP subsession of the G.711 audio: replicas of a G711FramedMemorySource, static RTP payload type. */
class G711AudioFramedMemoryServerMediaSubsession: public OnDemandServerMediaSubsession {
public:
    /**
     * @brief Create the subsession.
     * @param env              environment
     * @param replicator       replicator of the G.711 source
     * @param reuseFirstSource share the source among the clients
     * @param alaw             True = PCMA (A-law), False = PCMU (u-law)
     * @return the subsession
     */
    static G711AudioFramedMemoryServerMediaSubsession*
    createNew(UsageEnvironment& env, StreamReplicator *replicator, Boolean reuseFirstSource, Boolean alaw);

protected:
    /** @brief Called only by createNew(). */
    G711AudioFramedMemoryServerMediaSubsession(UsageEnvironment& env, StreamReplicator *replicator,
                                               Boolean reuseFirstSource, Boolean alaw);
    /** @brief Destructor. */
    virtual ~G711AudioFramedMemoryServerMediaSubsession();

    /** @brief New replica of the G.711 source (estimated bitrate 64 kbps); NULL on errors. */
    virtual FramedSource* createNewStreamSource(unsigned clientSessionId, unsigned& estBitrate);
    /** @brief SimpleRTPSink with payload type 8 (PCMA) or 0 (PCMU), 8000 Hz, one frame per packet. */
    virtual RTPSink* createNewRTPSink(Groupsock* rtpGroupsock, unsigned char rtpPayloadTypeIfDynamic,
                                      FramedSource* inputSource);

private:
    StreamReplicator *fReplicator;  /**< replicator of the G.711 source */
    Boolean fALaw;                  /**< True = PCMA, False = PCMU */
};

#endif
