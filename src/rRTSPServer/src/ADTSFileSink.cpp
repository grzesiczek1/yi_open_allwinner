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
 * @file ADTSFileSink.cpp
 * @brief Sink of the AAC back channel: raw AAC frames -> ADTS -> talkd.
 *
 * The RTP source (mode AAC-hbr) delivers one raw access unit per frame. Each
 * one gets an ADTS header and is written to the talkd socket ("PLAY
 * codec=aac"), which decodes it (stereo to mono, any rate to 16 kHz).
 * The socket is non-blocking: only whole frames are written, the rest of a
 * partial write goes out before the next frame, and if the socket is still
 * full the next frame is dropped. talkd needs whole ADTS frames.
 */

#include "ADTSFileSink.hh"
#include "GroupsockHelper.hh"
#include "OutputFile.hh"
#include "rRTSPServer.h"

#include "TalkdOutput.hh"

#include <cstring>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>

////////// ADTS2PCMFileSink //////////

extern int debug;


/** @brief Sampling frequencies of the ADTS/AudioSpecificConfig index. */
unsigned samplingFrequencyTable[16] = {
    96000, 88200, 64000, 48000,
    44100, 32000, 24000, 22050,
    16000, 12000, 11025, 8000,
    7350, 0, 0, 0
};

/** @brief Compute the ADTS parameters and the config string, allocate the frame buffer. */
ADTS2PCMFileSink::ADTS2PCMFileSink(UsageEnvironment& env, FILE* fid,
                                   int sampleRate, int numChannels,
                                   unsigned bufferSize)
    : FileSink(env, fid, bufferSize, NULL), fSampleRate(sampleRate),
      fNumChannels(numChannels), fPendingOfs(0), fPendingLen(0), fDropped(0),
      fOutputClosed(False) {

    if (debug & 16) fprintf(stderr, "%lld: ADTS2PCMFileSink - Starting sink\n", current_timestamp());

    int i;
    for (i = 0; i < 16; i++) {
        if (sampleRate == (signed) samplingFrequencyTable[i]) {
            fSampleRateIndex = i;
            break;
        }
    }
    if (i == 16) fSampleRateIndex = 8;

    fChannelConfiguration = fNumChannels;
    if (fChannelConfiguration == 8) fChannelConfiguration--;

    // Construct the 'AudioSpecificConfig', and from it, the corresponding ASCII string:
    unsigned char audioSpecificConfig[2];
    unsigned int profile = 1;
    u_int8_t const audioObjectType = profile + 1;
    audioSpecificConfig[0] = (audioObjectType << 3) | (fSampleRateIndex >> 1);
    audioSpecificConfig[1] = (fSampleRateIndex << 7) | (fChannelConfiguration << 3);
    sprintf(fConfigStr, "%02X%02X", audioSpecificConfig[0], audioSpecificConfig[1]);

    fFrame = new unsigned char[ADTS_HEADER_SIZE + bufferSize];
}

/** @brief Report the frames dropped, free the frame buffer. */
ADTS2PCMFileSink::~ADTS2PCMFileSink() {
    if (fDropped > 0)
        fprintf(stderr, "%lld: ADTS2PCMFileSink - %u AAC frame(s) dropped, talkd socket full\n", current_timestamp(), fDropped);
    delete[] fFrame;
}

/** @brief Connect to talkd ("PLAY codec=aac") and create the sink. */
ADTS2PCMFileSink* ADTS2PCMFileSink::createNew(UsageEnvironment& env,
                                              char const* fileName,
                                              int sampleRate, int numChannels,
                                              Boolean enableSpeaker, unsigned bufferSize) {
    do {
        FILE* fid;
        // the rate and the channels are in the ADTS headers
        fid = openSpeakerOutput(env, "aac", 0);
        if (fid == NULL) break;

        // the speaker amplifier is driven by talkd
        return new ADTS2PCMFileSink(env, fid, sampleRate, numChannels, bufferSize);
    } while (0);

    return NULL;
}

/** @brief AudioSpecificConfig as a hex string. */
char* ADTS2PCMFileSink::getConfigStr() {
    return fConfigStr;
}

/** @brief Request the next frame. */
Boolean ADTS2PCMFileSink::continuePlaying() {
    // Call parent
    return FileSink::continuePlaying();
}

/** @brief Write what is left of the current frame: True if all of it has been written. */
Boolean ADTS2PCMFileSink::flushPending() {
    while (fPendingLen > 0) {
        ssize_t n = write(fileno(fOutFid), fFrame + fPendingOfs, fPendingLen);
        if (n > 0) {
            fPendingOfs += n;
            fPendingLen -= n;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            return False;
        } else {
            // Reader gone (EPIPE) or bad fd: mark the output as closed.
            fOutputClosed = True;
            return False;
        }
    }
    return True;
}

/** @brief Write a raw AAC frame with its ADTS header to talkd (dropped if the socket is full). */
void ADTS2PCMFileSink::addData(unsigned char* data, unsigned dataSize,
                               struct timeval presentationTime) {
    unsigned len = ADTS_HEADER_SIZE + dataSize;

    if (debug & 16) fprintf(stderr, "%lld: ADTS2PCMFileSink - addData - size: %u\n", current_timestamp(), dataSize);

    if (fOutFid == NULL || data == NULL || dataSize == 0 || dataSize > fBufferSize) return;

    // The previous frame first: a frame is never cut
    if (!flushPending()) {
        if (!fOutputClosed) fDropped++;
        return;
    }

    // ADTS header: MPEG-4, no CRC, AAC LC, rate and channels of the SDP config
    fFrame[0] = 0xFF;
    fFrame[1] = 0xF1;
    fFrame[2] = (1 << 6) | (fSampleRateIndex << 2) | (fChannelConfiguration >> 2);
    fFrame[3] = ((fChannelConfiguration & 3) << 6) | ((len >> 11) & 0x03);
    fFrame[4] = (len >> 3) & 0xFF;
    fFrame[5] = ((len & 7) << 5) | 0x1F;    // buffer fullness 0x7FF: variable rate
    fFrame[6] = 0xFC;                       // + one raw data block
    memcpy(fFrame + ADTS_HEADER_SIZE, data, dataSize);
    fPendingOfs = 0;
    fPendingLen = len;
    flushPending();
}

/** @brief A frame arrived: send it, then request the next one. */
void ADTS2PCMFileSink::afterGettingFrame(unsigned frameSize,
                                         unsigned numTruncatedBytes,
                                         struct timeval presentationTime) {

    if (debug & 16) fprintf(stderr, "%lld: ADTS2PCMFileSink - afterGettingFrame\n", current_timestamp());

    if (numTruncatedBytes > 0) {
        fprintf(stderr, "%lld: ADTS2PCMFileSink::afterGettingFrame(): The input frame data was too large for our buffer size (%d).\n", current_timestamp(), fBufferSize);
        fprintf(stderr, "%lld: %d bytes of trailing data was dropped! Correct this by increasing the \"bufferSize\" parameter in the \"createNew()\" call to at least %d\n",
                current_timestamp(), numTruncatedBytes, fBufferSize + numTruncatedBytes);
    } else {
        addData(fBuffer, frameSize, presentationTime);
    }

    if (fOutFid == NULL || fOutputClosed) {
        // The output has closed.  Handle this the same way as if the input source had closed:
        if (fSource != NULL) fSource->stopGettingFrames();
        onSourceClosure();
        return;
    }

    // Then try getting the next frame:
    continuePlaying();
}
