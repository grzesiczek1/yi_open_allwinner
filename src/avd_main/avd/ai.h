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
