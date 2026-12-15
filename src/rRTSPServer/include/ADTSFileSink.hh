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
 * @file ADTSFileSink.hh
 * @brief Sink of the AAC back channel (raw AAC -> ADTS -> talkd).
 *
 * Sink of the AAC back channel: the raw AAC frames of the RTP stream get an
 * ADTS header and go to talkd as they are ("PLAY codec=aac"): talkd decodes
 * them.
 */

#ifndef _ADTS2PCM_FILE_SINK_HH
#define _ADTS2PCM_FILE_SINK_HH

#include "FileSink.hh"

#define ADTS_HEADER_SIZE 7 /**< bytes of an ADTS header without CRC */

/** @brief Sink of the AAC back channel: each raw AAC frame gets an ADTS header and goes to talkd. */
class ADTS2PCMFileSink: public FileSink {
public:
    /**
     * @brief Connect to talkd ("PLAY codec=aac") and create the sink.
     * @param env           environment
     * @param fileName      unused (the output is the talkd socket)
     * @param sampleRate    rate of the stream (SDP config), for the ADTS headers
     * @param numChannels   channels of the stream, for the ADTS headers
     * @param enableSpeaker ignored: talkd drives the amplifier
     * @param bufferSize    should be at least as large as the largest expected input frame
     * @return the sink, NULL if talkd is not running
     */
    static ADTS2PCMFileSink* createNew(UsageEnvironment& env, char const* fileName,
                                       int sampleRate, int numChannels, Boolean enableSpeaker,
                                       unsigned bufferSize = 1024);

    /**
     * @brief AudioSpecificConfig (AAC LC, rate and channels) as a hex string.
     * @return the string, owned by the sink
     */
    char* getConfigStr();

    /**
     * @brief Write a raw AAC frame with its ADTS header to talkd.
     *
     * (Available in case a client wants to add extra data to the output file.)
     * The rest of the previous frame goes out first: if the socket is still
     * full the frame is dropped (a frame is never cut).
     *
     * @param data             raw AAC frame
     * @param dataSize         size of the frame (at most the buffer size)
     * @param presentationTime unused
     */
    virtual void addData(unsigned char* data, unsigned dataSize,
                         struct timeval presentationTime);

protected:
    /**
     * @brief Called only by createNew().
     * @param env         environment
     * @param fid         output (talkd socket)
     * @param sampleRate  rate for the ADTS headers (unknown rates: 16000)
     * @param numChannels channels for the ADTS headers
     * @param bufferSize  size of the input buffer
     */
    ADTS2PCMFileSink(UsageEnvironment& env, FILE* fid, int sampleRate, int numChannels,
                     unsigned bufferSize);
    /** @brief Report the frames dropped, free the frame buffer. */
    virtual ~ADTS2PCMFileSink();

protected: // redefined virtual functions:
    /** @brief Request the next frame (FileSink::continuePlaying()). */
    virtual Boolean continuePlaying();

protected:
    /** @brief Static frame callback (declared only, not defined: FileSink's own one is used). */
    static void afterGettingFrame(void* clientData, unsigned frameSize,
                                  unsigned numTruncatedBytes,
                                  struct timeval presentationTime,
                                  unsigned durationInMicroseconds);
    /**
     * @brief A frame arrived: send it (unless truncated), then request the next one.
     *
     * If the output has closed the sink stops as if the input source had closed.
     *
     * @param frameSize         size of the frame
     * @param numTruncatedBytes bytes that did not fit in the buffer (the frame is dropped)
     * @param presentationTime  presentation time
     */
    virtual void afterGettingFrame(unsigned frameSize,
                                   unsigned numTruncatedBytes,
                                   struct timeval presentationTime);
    /**
     * @brief Write what is left of the current frame.
     *
     * A reader gone (EPIPE) or a bad descriptor sets fOutputClosed.
     *
     * @return True if all of it has been written
     */
    Boolean flushPending();

    int fSampleRate;                /**< rate of the stream */
    int fNumChannels;               /**< channels of the stream */
    char fConfigStr[8];             /**< AudioSpecificConfig as a hex string */
    unsigned fSampleRateIndex;      /**< ADTS sampling frequency index */
    unsigned fChannelConfiguration; /**< ADTS channel configuration */
    unsigned char* fFrame;          /**< ADTS header + frame being written */
    unsigned fPendingOfs;           /**< part of fFrame not written yet (non-blocking socket): offset */
    unsigned fPendingLen;           /**< part of fFrame not written yet: length */
    unsigned fDropped;              /**< frames dropped because the socket was full */
    Boolean fOutputClosed;          /**< talkd closed the socket (or write error) */
};

#endif
