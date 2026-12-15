/**
 * @file G711FramedMemorySource.hh
 * @brief G.711 (A-law / u-law, 8 kHz mono) frames read from fshare through an output_queue.
 *
 * With the timestamps of the frames (like AudioFramedMemorySource for the AAC).
 */

#ifndef _G711_FRAMED_MEMORY_SOURCE_HH
#define _G711_FRAMED_MEMORY_SOURCE_HH

#include "FramedSource.hh"
#include "rRTSPServer.h"

/** @brief Live source of the G.711 frames of an output_queue (one fshare frame per frame). */
class G711FramedMemorySource: public FramedSource {
public:
    /**
     * @brief Create the source.
     * @param env            environment
     * @param qBuffer        queue of the G.711 frames
     * @param useTimeForPres True = presentation time from the clock (gettimeofday),
     *                       False = from the fshare timestamp of the frame
     * @return the source, NULL if qBuffer is NULL
     */
    static G711FramedMemorySource* createNew(UsageEnvironment& env, output_queue *qBuffer,
                                             Boolean useTimeForPres);
    /**
     * @brief Scheduler task: doGetNextFrame() of the source.
     * @param clientData the G711FramedMemorySource
     */
    static void doGetNextFrameTask(void *clientData);

protected:
    /** @brief Called only by createNew(). */
    G711FramedMemorySource(UsageEnvironment& env, output_queue *qBuffer, Boolean useTimeForPres);
    /** @brief Destructor. */
    virtual ~G711FramedMemorySource();

private:
    /**
     * @brief Deliver the next frame of the queue.
     *
     * At the start waits for 2 frames and keeps only the newest 2 (little
     * latency); with an empty queue polls again after 2 ms. Frames larger than
     * fMaxSize are truncated.
     */
    virtual void doGetNextFrame();
    /** @brief Cancel the pending task; the next read starts again with the start rule. */
    virtual void doStopGettingFrames();

    output_queue *fQBuffer;         /**< queue of the G.711 frames */
    Boolean fUseTimeForPres;        /**< presentation time from the clock instead of the frame */
    Boolean fHaveStartedReading;    /**< the start (2 frames buffered) is done */
    bool fHaveAnchor;               /**< anchor of frametime_to_presentation() set */
    struct timeval fAnchorWall;     /**< anchor of frametime_to_presentation(): wall clock time */
    uint32_t fAnchorFt;             /**< anchor of frametime_to_presentation(): frame time */
};

#endif
