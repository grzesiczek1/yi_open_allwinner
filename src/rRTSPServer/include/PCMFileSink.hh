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
 * @file PCMFileSink.hh
 * @brief Sink of the G.711 back channel (A-law / u-law -> talkd).
 *
 * Sink of the G.711 back channel: the A-law / u-law bytes of the RTP stream
 * (8 kHz mono) go to talkd as they are ("PLAY codec=alaw|ulaw rate=8000"):
 * talkd decodes them and brings them to 16 kHz.
 */

#ifndef _PCM_FILE_SINK_HH
#define _PCM_FILE_SINK_HH

#include "FileSink.hh"

#define ULAW 0 /**< srcLaw: G.711 u-law */
#define ALAW 1 /**< srcLaw: G.711 A-law */

/** @brief Sink of the G.711 back channel: the bytes go to talkd unchanged. */
class PCMFileSink: public FileSink {
public:
    /**
     * @brief Connect to talkd ("PLAY codec=alaw|ulaw rate=8000") and create the sink.
     * @param env            environment
     * @param fileName       unused (the output is the talkd socket)
     * @param destSampleRate ignored (8000 or 16000): talkd resamples
     * @param srcLaw         #ULAW or #ALAW
     * @param enableSpeaker  ignored: talkd drives the amplifier
     * @param bufferSize     should be at least as large as the largest expected input frame
     * @return the sink, NULL if talkd is not running
     */
    static PCMFileSink* createNew(UsageEnvironment& env, char const* fileName,
                                  int destSampleRate, int srcLaw,
                                  Boolean enableSpeaker,
                                  unsigned bufferSize = 8192);

    /**
     * @brief Write G.711 bytes to talkd (what does not fit in the socket is dropped).
     *
     * (Available in case a client wants to add extra data to the output file.)
     *
     * @param data             G.711 bytes
     * @param dataSize         number of bytes
     * @param presentationTime unused
     */
    virtual void addData(unsigned char* data, unsigned dataSize,
                         struct timeval presentationTime);

protected:
    /**
     * @brief Called only by createNew().
     * @param env        environment
     * @param fid        output (talkd socket)
     * @param srcLaw     #ULAW or #ALAW
     * @param bufferSize size of the input buffer
     */
    PCMFileSink(UsageEnvironment& env, FILE* fid, int srcLaw, unsigned bufferSize);
    /** @brief Destructor (nothing to free). */
    virtual ~PCMFileSink();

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
     * @brief A frame arrived: send it, then request the next one.
     *
     * A truncated frame is reported and its part in the buffer is sent. If the
     * output has closed the sink stops as if the input source had closed.
     *
     * @param frameSize         size of the frame
     * @param numTruncatedBytes bytes that did not fit in the buffer
     * @param presentationTime  presentation time
     */
    virtual void afterGettingFrame(unsigned frameSize,
                                   unsigned numTruncatedBytes,
                                   struct timeval presentationTime);
    /**
     * @brief One write() to the non-blocking socket.
     *
     * Partial writes and EAGAIN (socket full) drop the excess; a reader gone
     * (EPIPE) or a bad descriptor sets fOutputClosed.
     *
     * @param buf    bytes
     * @param nbytes number of bytes
     */
    void writeNonBlocking(void const* buf, unsigned nbytes);

    int fSrcLaw;                    /**< #ULAW or #ALAW */
    Boolean fOutputClosed;          /**< talkd closed the socket (or write error) */
};

#endif
