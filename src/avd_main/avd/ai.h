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
 * @file ai.h
 * @brief Detection of people, animals and vehicles on the NPU.
 *
 * Frames of the sub stream, a network compiled for the V831 NPU (YOLOX model,
 * 3 classes); events sent to the ipc queue (person 0x7006, vehicle 0x7007,
 * animal 0x7008), read by mqttv4 and ipc2file (ONVIF).
 * Enabled by detect.ai.person / animal / vehicle (written by dispatcher
 * from the Yi messages), detect.ai.fps frames analysed per second.
 */

#ifndef AI_H
#define AI_H

/** @brief Directory of the network and of the NPU kernel module. */
#define AI_DIR      "/tmp/sd/yi-hack/lib/modules/npu"
/** @brief Network. */
#define AI_MODEL    AI_DIR "/pav_320x192.nnp"   /* person, animal, vehicle; input 320x192 */
/** @brief NPU kernel module, loaded if /dev/npu is missing. */
#define AI_MODULE   AI_DIR "/sun8i_npu_bsp.ko"

/** @brief AI detection configuration. */
struct ai_cfg {
    int person;         /**< people */
    int animal;         /**< animals */
    int vehicle;        /**< vehicles */
    int face;           /**< face detection: not available (key of dispatcher) */
    int fps;            /**< frames analysed per second */
    int hold;           /**< seconds without a detection before the object is gone */
    int vipp;           /**< VIPP of the sub stream */
    int chn;            /**< virtual channel of the VIPP used here */
    int width, height;  /**< size of the sub stream */
    int debug;          /**< debug messages */
};

/**
 * @brief Start the detection (nothing if no class is enabled).
 *
 * Loads the NPU module if needed and the network, opens the virtual channel
 * and starts the thread.
 *
 * @param c configuration
 * @return 0, or -1 on errors (no NPU, no network, no channel)
 */
int  ai_start(const struct ai_cfg *c);
/** @brief Stop the detection and free the NPU memory. */
void ai_stop(void);

#endif
