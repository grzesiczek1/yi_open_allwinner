/**
 * @file G711FramedMemorySource.cpp
 * @brief G.711 (A-law / u-law, 8 kHz mono) frames read from fshare through an output_queue.
 *
 * The frames are written by avd (avd/src/audio.c, audio.codec alaw/ulaw) with types
 * 0x2000 (A-law) and 0x4000 (u-law): one frame per AI frame (64 ms, 512 bytes), with
 * the fshare timestamp, so the presentation time comes from the frame like for the
 * AAC and the video (no FIFO, no time of arrival).
 */

#include "G711FramedMemorySource.hh"
#include "GroupsockHelper.hh"

#include <cstring>
#include <pthread.h>

extern int debug;

/** @brief Create the source (NULL without a queue). */
G711FramedMemorySource* G711FramedMemorySource::createNew(UsageEnvironment& env, output_queue *qBuffer,
                                                          Boolean useTimeForPres) {
    if (qBuffer == NULL) return NULL;
    return new G711FramedMemorySource(env, qBuffer, useTimeForPres);
}

/** @brief Called only by createNew(). */
G711FramedMemorySource::G711FramedMemorySource(UsageEnvironment& env, output_queue *qBuffer,
                                               Boolean useTimeForPres)
    : FramedSource(env), fQBuffer(qBuffer), fUseTimeForPres(useTimeForPres),
      fHaveStartedReading(False), fHaveAnchor(false), fAnchorFt(0) {
}

/** @brief Destructor. */
G711FramedMemorySource::~G711FramedMemorySource() {}

/** @brief Cancel the pending task and restart with the start rule. */
void G711FramedMemorySource::doStopGettingFrames() {
    envir().taskScheduler().unscheduleDelayedTask(nextTask());
    fHaveStartedReading = False;
}

/** @brief Scheduler task: doGetNextFrame() of the source. */
void G711FramedMemorySource::doGetNextFrameTask(void* clientData) {
    ((G711FramedMemorySource *) clientData)->doGetNextFrame();
}

/** @brief Deliver the next frame of the queue (with its presentation time and duration). */
void G711FramedMemorySource::doGetNextFrame() {
    output_frame f;

    pthread_mutex_lock(&(fQBuffer->mutex));
    if (!fHaveStartedReading) {
        // Start with little latency: wait for 2 frames, keep only the newest 2
        if (fQBuffer->frame_queue.size() < 2) {
            pthread_mutex_unlock(&(fQBuffer->mutex));
            nextTask() = envir().taskScheduler().scheduleDelayedTask(2000, doGetNextFrameTask, this);
            return;
        }
        while (fQBuffer->frame_queue.size() > 2) fQBuffer->frame_queue.pop();
        fHaveStartedReading = True;
    }
    if (fQBuffer->frame_queue.size() == 0) {
        // Nothing yet: poll again, never hand an empty frame to the sink
        pthread_mutex_unlock(&(fQBuffer->mutex));
        nextTask() = envir().taskScheduler().scheduleDelayedTask(2000, doGetNextFrameTask, this);
        return;
    }
    f = std::move(fQBuffer->frame_queue.front());
    fQBuffer->frame_queue.pop();
    pthread_mutex_unlock(&(fQBuffer->mutex));

    unsigned size = f.frame.size();
    if (size > fMaxSize) {
        fNumTruncatedBytes = size - fMaxSize;
        size = fMaxSize;
    } else {
        fNumTruncatedBytes = 0;
    }
    std::memcpy(fTo, f.frame.data(), size);
    fFrameSize = size;
    if (debug & 8) fprintf(stderr, "%lld: G711FramedMemorySource - frame %u bytes, counter %d, time %u\n",
                           current_timestamp(), size, f.counter, f.time);

    if (!fUseTimeForPres) {
        frametime_to_presentation(f.time, &fPresentationTime, &fHaveAnchor, &fAnchorWall, &fAnchorFt);
    } else {
        gettimeofday(&fPresentationTime, NULL);
    }
    fDurationInMicroseconds = size * 125;      // 8000 samples/s, 1 byte per sample

    nextTask() = envir().taskScheduler().scheduleDelayedTask(0, (TaskFunc*) FramedSource::afterGetting, this);
}
