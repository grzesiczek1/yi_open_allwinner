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
 * @file audio.h
 * @brief Microphone: AAC or G.711 to fshare (the speaker is talkd).
 */

#ifndef AUDIO_H
#define AUDIO_H

/** @brief Audio codec written to fshare (audio_cfg::codec). */
enum { AUDIO_AAC = 0, AUDIO_ALAW, AUDIO_ULAW };

/** @brief Audio configuration. */
struct audio_cfg {
    int mic;                /**< microphone -> AAC (ADTS) in fshare */
    int aec;                /**< echo cancellation of the speaker sound */
    int ans;                /**< noise suppression */
    int ans_mode;           /**< 0-3: stronger suppression, more side effects */
    int codec;              /**< AUDIO_AAC, AUDIO_ALAW, AUDIO_ULAW: in fshare, exclusive */
    int mic_gain;           /**< codec "MIC1 gain volume", 0-31 (old default 30) */
    int sound;              /**< feed sound.c (sound detection) */
    int debug;              /**< debug messages */
};

/**
 * @brief Start the microphone.
 *
 * Copies the configuration (an ans_mode outside 0-3 becomes 2, an unknown
 * codec becomes AUDIO_AAC) and, if cfg->mic is set, sets up the AI device,
 * the AAC encoder or the G.711 path and the sound detection feed. On failure
 * everything started is stopped again.
 *
 * @param c   audio configuration
 * @return 0, or -1 if the microphone could not be started
 */
int  audio_start(const struct audio_cfg *c);
/** @brief Stop the microphone threads and release the AI and AENC channels. */
void audio_stop(void);

#endif
