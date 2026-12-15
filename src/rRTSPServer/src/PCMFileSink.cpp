/*
 * Copyright (c) 2026 roleo.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 3.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <http://www.gnu.org/licenses/>.
 */

/**
 * @file PCMFileSink.cpp
 * @brief Sink of the G.711 back channel: A-law / u-law bytes -> talkd.
 *
 * The bytes go to the talkd socket unchanged ("PLAY codec=alaw|ulaw
 * rate=8000"): talkd decodes them and brings them to 16 kHz. Each byte is a
 * sample, so a partial write of the non-blocking socket only drops samples.
 */

#include "PCMFileSink.hh"
#include "GroupsockHelper.hh"
#include "OutputFile.hh"
#include "TalkdOutput.hh"
#include "rRTSPServer.h"

#include <cstring>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>

////////// PCMFileSink //////////

extern int debug;


/** @brief Called only by createNew(). */
PCMFileSink::PCMFileSink(UsageEnvironment& env, FILE* fid, int srcLaw, unsigned bufferSize)
    : FileSink(env, fid, bufferSize, NULL), fSrcLaw(srcLaw), fOutputClosed(False) {

    if (debug & 16) fprintf(stderr, "%lld: PCMFileSink - Starting sink\n", current_timestamp());
}

/** @brief Destructor (nothing to free). */
PCMFileSink::~PCMFileSink() {
}

/** @brief Connect to talkd ("PLAY codec=alaw|ulaw rate=8000") and create the sink. */
PCMFileSink* PCMFileSink::createNew(UsageEnvironment& env,
                                    char const* fileName, int destSampleRate,
                                    int srcLaw, Boolean enableSpeaker,
                                    unsigned bufferSize) {
    do {
        FILE* fid;
        // G.711 of the RTP stream: always 8 kHz mono
        fid = openSpeakerOutput(env, (srcLaw == ULAW) ? "ulaw" : "alaw", 8000);
        if (fid == NULL) break;

        // the speaker amplifier is driven by talkd
        return new PCMFileSink(env, fid, srcLaw, bufferSize);
    } while (0);

    return NULL;
}

/** @brief Request the next frame. */
Boolean PCMFileSink::continuePlaying() {
    // Call parent
    return FileSink::continuePlaying();
}

/** @brief Write G.711 bytes to talkd. */
void PCMFileSink::addData(unsigned char* data, unsigned dataSize,
                               struct timeval presentationTime) {

    if (debug & 16) fprintf(stderr, "%lld: PCMFileSink - addData - size: %u\n", current_timestamp(), dataSize);

    if (fOutFid != NULL && data != NULL)
        writeNonBlocking(data, dataSize);
}

/** @brief One write() to the non-blocking socket: what does not fit is dropped. */
void PCMFileSink::writeNonBlocking(void const* buf, unsigned nbytes) {
    if (fOutFid == NULL || nbytes == 0) return;
    ssize_t n = write(fileno(fOutFid), buf, nbytes);
    if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
        // Reader gone (EPIPE) or bad fd: mark the output as closed.
        fOutputClosed = True;
    }
    // Partial writes / EAGAIN (socket full): intentionally drop the excess
}

/** @brief A frame arrived: send it, then request the next one. */
void PCMFileSink::afterGettingFrame(unsigned frameSize,
                                         unsigned numTruncatedBytes,
                                         struct timeval presentationTime) {

    if (debug & 16) fprintf(stderr, "%lld: PCMFileSink - afterGettingFrame\n", current_timestamp());

    if (numTruncatedBytes > 0) {
        fprintf(stderr, "PCMFileSink::afterGettingFrame(): The input frame data was too large for our buffer size (%d).\n", fBufferSize);
        fprintf(stderr, "%d bytes of trailing data was dropped! Correct this by increasing the \"bufferSize\" parameter in the \"createNew()\" call to at least %d\n",
                numTruncatedBytes, fBufferSize + numTruncatedBytes);
    }
    addData(fBuffer, frameSize, presentationTime);

    if (fOutFid == NULL || fOutputClosed) {
        // The output has closed.  Handle this the same way as if the input source had closed:
        if (fSource != NULL) fSource->stopGettingFrames();
        onSourceClosure();
        return;
    }

    // Then try getting the next frame:
    continuePlaying();
}
