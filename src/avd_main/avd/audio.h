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
