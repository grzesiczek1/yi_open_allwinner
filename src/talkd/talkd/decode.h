/*
 * MIT License
 *
 * Copyright (c) 2026 roleo
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

/**
 * @file decode.h
 * @brief Input formats of talkd -> PCM s16 16 kHz mono.
 */

#ifndef DECODE_H
#define DECODE_H

#include <stddef.h>
#include <stdint.h>

/** @brief Output sample rate of the decoders (Hz). */
#define OUT_RATE 16000

/**
 * @brief Input formats (same order as the names of codec_parse()).
 *
 * C_AUTO: guessed from the first bytes; C_PCM: s16le; C_ALAW, C_ULAW: G.711;
 * C_AAC: ADTS frames; C_WAV: RIFF header, then PCM or G.711.
 */
enum codec { C_AUTO = 0, C_PCM, C_ALAW, C_ULAW, C_AAC, C_WAV };

/** @brief State of the decoder of a source. */
struct decoder {
    enum codec codec;           /**< C_AUTO and C_WAV become the real codec after the header */
    int rate, ch;               /**< input (PCM, G.711; AAC: from the stream) */
    /** input bytes not consumed yet (headers, partial samples, partial AAC frames) */
    uint8_t in[8192];
    size_t in_len;              /**< bytes in in[] */
    int wav_state;              /**< 0 = RIFF header to parse, 1 = in data */
    void *aac;                  /**< Helix decoder */
    /** resampler to OUT_RATE: position in the input, fixed point 16.16 */
    uint32_t pos;
    int16_t last;               /**< last input sample of the previous block */
    int have_last;              /**< last is valid */
    int error;                  /**< bad or unsupported input: the source is stopped */
};

/**
 * @brief Codec name -> enum.
 * @param name "auto", "pcm", "alaw", "ulaw", "aac" or "wav" (case insensitive)
 * @return the enum codec value, -1 if unknown
 */
int  codec_parse(const char *name);
/**
 * @brief Enum -> codec name.
 * @param c enum codec value
 * @return the name, "?" if out of range
 */
const char *codec_name(int c);
/**
 * @brief Initialize a decoder.
 * @param d    decoder
 * @param c    input codec
 * @param rate input rate, 0 = default of the codec (pcm 16000, g711 8000)
 * @param ch   input channels, 0 = default (1); 2 = stereo, anything else is mono
 */
void dec_init(struct decoder *d, enum codec c, int rate, int ch);
/**
 * @brief Free the AAC decoder of a decoder, if any.
 * @param d decoder
 */
void dec_free(struct decoder *d);
/**
 * @brief Feed input bytes and decode.
 *
 * The input not used stays in d->in: call again with n = 0 to continue. Input
 * beyond dec_space() is dropped. Errors set d->error.
 *
 * @param d    decoder
 * @param data input bytes (may be NULL if n is 0)
 * @param n    number of input bytes
 * @param out  output, PCM s16 OUT_RATE mono
 * @param max  size of out in samples
 * @return the number of samples written to out
 */
size_t dec_feed(struct decoder *d, const uint8_t *data, size_t n, int16_t *out, size_t max);
/**
 * @brief Bytes the decoder can still take (space in d->in).
 * @param d decoder
 * @return free bytes
 */
size_t dec_space(const struct decoder *d);
/**
 * @brief Format guessed from the first bytes of a file (and from its extension).
 *
 * "RIFF" = wav, ADTS sync word = aac, extension .alaw/.al or .ulaw/.ul =
 * G.711, else pcm.
 *
 * @param b    first bytes
 * @param n    number of bytes in buf
 * @param path file name (for the extension), or NULL
 * @return the codec
 */
enum codec codec_guess(const uint8_t *b, size_t n, const char *path);
/**
 * @brief Load the AAC decoder (libaw_aacdec.so of the firmware) if needed.
 * @return 0 if the AAC decoder is available, -1 if not
 */
int  aac_available(void);

#endif
