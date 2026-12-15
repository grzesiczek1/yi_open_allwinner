/**
 * @file TalkdOutput.cpp
 * @brief Output of the audio back channel: the talkd socket.
 *
 * talkd protocol (see talkd/TALKD.md): one header line, "OK id" back, then the
 * audio until the socket is closed.
 */

#include "TalkdOutput.hh"
#include "rRTSPServer.h"

#include <cstring>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

/** @brief Default socket of talkd (override: $RRTSP_TALKD_SOCKET). */
#define TALKD_SOCKET "/tmp/talkd.sock"

extern int debug;

/**
 * @brief Connect to talkd and send the PLAY line.
 *
 * Waits at most 1 s for the reply (the event loop is blocked meanwhile); the
 * socket is made non-blocking afterwards.
 *
 * @param codec      codec of the PLAY line
 * @param sampleRate rate=N ch=1 if > 0, else not sent
 * @return the socket, -1 if talkd is not reachable, the socket is disabled
 *         (RRTSP_TALKD_SOCKET="") or talkd refused ("ERR ...")
 */
static int connectTalkd(char const* codec, int sampleRate) {
    char const* path = getenv("RRTSP_TALKD_SOCKET");
    struct sockaddr_un addr;
    struct timeval tv = { 1, 0 };
    char line[128];
    int fd, n, len = 0;

    if (path == NULL) path = TALKD_SOCKET;
    if (path[0] == 0) return -1;                    // RRTSP_TALKD_SOCKET="": no back channel
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, path, sizeof(addr.sun_path) - 1);
    if (connect(fd, (struct sockaddr*) &addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    // talkd answers at once: wait at most 1 s, the event loop is blocked meanwhile
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    if (sampleRate > 0)
        n = snprintf(line, sizeof(line), "PLAY codec=%s rate=%d ch=1 name=rtsp\n", codec, sampleRate);
    else
        n = snprintf(line, sizeof(line), "PLAY codec=%s name=rtsp\n", codec);
    if (write(fd, line, n) != n) {
        close(fd);
        return -1;
    }
    while (len < (int) sizeof(line) - 1) {
        n = read(fd, line + len, 1);
        if (n <= 0) break;
        if (line[len++] == '\n') break;
    }
    line[len] = 0;
    if (strncmp(line, "OK", 2) != 0) {
        fprintf(stderr, "%lld: talkd refused the back channel: %s\n", current_timestamp(), line);
        close(fd);
        return -1;
    }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    return fd;
}

/** @brief Open the output of a back channel stream to talkd (fdopen of the socket). */
FILE* openSpeakerOutput(UsageEnvironment& env, char const* codec, int sampleRate) {
    int fd;

    // talkd gone while we write: EPIPE (handled by the sinks), not a signal
    signal(SIGPIPE, SIG_IGN);

    fd = connectTalkd(codec, sampleRate);
    if (fd < 0) {
        fprintf(stderr, "%lld: talkd is not running, no back channel\n", current_timestamp());
        env.setResultMsg("talkd is not running");
        return NULL;
    }
    if (debug & 16) fprintf(stderr, "%lld: back channel to talkd, codec %s\n", current_timestamp(), codec);
    FILE* fid = fdopen(fd, "wb");
    if (fid == NULL) {
        close(fd);
        env.setResultMsg("unable to fdopen the back channel output");
    }
    return fid;
}
