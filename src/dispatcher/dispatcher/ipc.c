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
 * @file ipc.c
 * @brief Message queues: own queues, built-in multiplexer.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include "dispatcher.h"

#define MUX_MAX         16      /**< maximum number of listener queues */
#define MUX_MAXMSG      64      /**< messages of a listener queue */

/** @brief Queues /ipc_dispatch and /ipc_rmm ((mqd_t) -1 if not open). */
mqd_t q_dispatch = (mqd_t) -1, q_avd = (mqd_t) -1;
/** @brief Listener queues /ipc_dispatch_1..N (index 0 unused). */
static mqd_t q_mux[MUX_MAX + 1];

/**
 * @brief Open (create if needed) a non-blocking queue of #MQ_MSG_SIZE byte messages.
 * @param name   name of the queue
 * @param maxmsg maximum number of messages
 * @param mode   permissions when created
 * @return the queue, (mqd_t) -1 on errors (logged)
 */
static mqd_t open_q(const char *name, int maxmsg, mode_t mode)
{
    struct mq_attr a = { .mq_maxmsg = maxmsg, .mq_msgsize = MQ_MSG_SIZE };
    mqd_t q = mq_open(name, O_RDWR | O_CREAT | O_NONBLOCK, mode, &a);

    if (q == (mqd_t) -1) dlog("mq_open %s: %s", name, strerror(errno));
    return q;
}

/** @brief Open the message queues. */
int ipc_open(void)
{
    char name[32];
    int i;

    /* attributes: 8 x 512, 0666 (other programs open them without O_CREAT) */
    q_dispatch = open_q(MQ_DISPATCH, 8, 0666);
    q_avd = open_q(MQ_AVD, 8, 0666);    /* read by avd (snapshot requests), not written here */
    for (i = 1; i <= cfg.mux_queues && i <= MUX_MAX; i++) {
        snprintf(name, sizeof(name), "%s_%d", MQ_DISPATCH, i);
        q_mux[i] = open_q(name, MUX_MAXMSG, 0644);
    }
    return q_dispatch == (mqd_t) -1 ? -1 : 0;
}

/** @brief Copy of a received message to the listeners. */
void mux_send(const void *buf, int len)
{
    int i;

    for (i = 1; i <= cfg.mux_queues && i <= MUX_MAX; i++)
        if (q_mux[i] != (mqd_t) -1 && mq_send(q_mux[i], buf, len, 1) < 0 && errno != EAGAIN)
            ddebug("mux %d: %s", i, strerror(errno));
}

/** @brief Send a message to a queue. */
int q_send(mqd_t q, const void *buf, int len)
{
    if (q == (mqd_t) -1 || len > MQ_MSG_SIZE) return -1;
    if (mq_send(q, buf, len, 1) < 0) {
        ddebug("mq_send: %s", strerror(errno));
        return -1;
    }
    return 0;
}

/** @brief Send a message made of the header only. */
void send_head(mqd_t q, uint32_t target, uint16_t op, uint16_t sub)
{
    struct msg_head h = { target, T_DISPATCH, op, sub, 0 };

    q_send(q, &h, sizeof(h));
}

/**
 * @brief Message through our own queue: the main loop handles it and the
 * listeners see it.
 */
void send_self(uint32_t target, uint16_t op)
{
    send_head(q_dispatch, target, op, op);
}

/** @brief Log the reason and ask the main loop to reboot. */
void request_reboot(const char *why)
{
    dlog("reboot: %s", why);
    send_head(q_dispatch, T_DISPATCH, 0x0fff, 0x0fff);
}

/** @brief Reboot the camera (op 0x0fff): never returns. */
void do_reboot(void)
{
    sync();
    system("reboot");
    /* still running after 10 s: the normal reboot did not work */
    sleep(10);
    system("reboot -f");
    for (;;) pause();
}
