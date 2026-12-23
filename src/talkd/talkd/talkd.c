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
 * @file talkd.c
 * @brief talkd - speaker daemon of the Yi Allwinner v2 cameras.
 *
 * The only owner of the speaker: plays and mixes sound coming from
 *   - the UNIX socket (default /tmp/talkd.sock): one connection per stream or
 *     command, a header line first (see TALKD.md):
 *       PLAY [codec=auto|pcm|alaw|ulaw|aac|wav] [rate=N] [ch=N] [gain=N] [name=X]
 *            [prebuf=MS] [linger=MS]\n + audio
 *       (a PLAY with the name of a stream whose input ended but that is still
 *       playing, or waiting linger ms, continues that stream: audio sent in
 *       pieces, e.g. the talk button of the web page)
 *       FILE /path [gain=N]\n      STOP\n      VOLUME [N]\n      STATUS\n
 *   - local files (WAV, PCM, G.711, AAC).
 * Output: ALSA (libasound of the firmware), see out.c.
 *
 * Also a client of itself: talkd -f FILE, -i (stdin), -s, -v [N], -S.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "config.h"
#include "talkd.h"

#define DEFAULT_CONFIG  "/tmp/sd/yi-hack/etc/system.json"   /**< section "talkd" */
#define MAX_CONN        8               /**< connections in the header phase at the same time */
#define HDR_MAX         4096            /**< maximum length of the header line */
#define IDLE_MS         600             /**< streams (socket): inactive after this without data */

struct source sources[MAX_SOURCES];
pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
int debug;

/** @brief Set by SIGINT/SIGTERM: the daemon exits. */
static volatile sig_atomic_t quit;
/** @brief Id of the next source. */
static int next_id = 1;

/* configuration */
static char *cfg_device = "default";        /**< talkd.device */
static char *cfg_socket = "/tmp/talkd.sock"; /**< talkd.socket */
static char *cfg_aec_ref = "hw:1,0";        /**< talkd.aec_ref */
/** @brief talkd.volume, talkd.gain, talkd.half_duplex, talkd.amp, talkd.dispatcher, talkd.debug. */
static int cfg_volume = 100, cfg_gain = 300, cfg_half_duplex = 1, cfg_amp = 1, cfg_dispatcher = 1, cfg_debug;

/** @brief Items of the configuration file (section "talkd"). */
static const struct cfg_item cfg_items[] = {
    { "talkd.device", CFG_STRING, &cfg_device, 0, 0, NULL, "ALSA playback device" },
    { "talkd.volume", CFG_INT, &cfg_volume, -1, 100, NULL, "hardware volume at start (LINEOUT), -1 = leave it" },
    { "talkd.aec_ref", CFG_STRING, &cfg_aec_ref, 0, 0, NULL, "daudio0 playback kept prepared for the AEC reference of avd, empty = no" },
    { "talkd.half_duplex", CFG_BOOL, &cfg_half_duplex, 0, 0, NULL, "microphone off while the speaker plays (no echo to the remote side)" },
    { "talkd.gain", CFG_INT, &cfg_gain, 10, 800, NULL, "software gain of the mix in %, with a soft limiter" },
    { "talkd.socket", CFG_STRING, &cfg_socket, 0, 0, NULL, "UNIX socket for streams and commands" },
    { "talkd.amp", CFG_BOOL, &cfg_amp, 0, 0, NULL, "turn the speaker amplifier on/off" },
    { "talkd.dispatcher", CFG_BOOL, &cfg_dispatcher, 0, 0, NULL, "tell dispatcher when speaking" },
    { "talkd.debug", CFG_BOOL, &cfg_debug, 0, 0, NULL, "debug messages" },
};
/** @brief Number of configuration items. */
#define CFG_N ((int) (sizeof(cfg_items) / sizeof(cfg_items[0])))

/** @brief A connection still in the header phase. */
struct conn {
    int fd;                     /**< socket, -1 = free slot */
    char buf[HDR_MAX + 1];      /**< bytes received (header line and maybe the first audio) */
    size_t len;                 /**< bytes in buf */
    long long t0;               /**< accept time (ms): dropped without a header in 10 s */
};
/** @brief Connections still in the header phase. */
static struct conn conns[MAX_CONN];

/** @brief Monotonic clock in ms. */
long long now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

/**
 * @brief SIGINT/SIGTERM handler: sets quit.
 * @param sig unused
 */
static void on_signal(int sig)
{
    (void) sig;
    quit = 1;
}

/**
 * @brief Set O_NONBLOCK on a file descriptor.
 * @param fd file descriptor
 */
static void nonblock(int fd)
{
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
}

/**
 * @brief Write a printf formatted reply (at most 1023 bytes) to a client.
 *
 * Write errors (client gone) are ignored.
 *
 * @param fd  socket, nothing is written if < 0
 * @param fmt printf format
 */
static void say(int fd, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
/** @brief Write a printf formatted reply to a client. */
static void say(int fd, const char *fmt, ...)
{
    char b[1024];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    if (n > (int) sizeof(b) - 1) n = sizeof(b) - 1;
    if (fd >= 0 && write(fd, b, n) < 0) { /* client gone */ }
}

/* ------------------------------------------------------------------------ */
/* Sources                                                                  */

/** @brief Names of enum src_kind. */
static const char *const kind_names[] = { "socket", "file" };

/**
 * @brief Take a free source slot and initialize it.
 * @param kind  socket stream or file
 * @param fd    input
 * @param codec input codec
 * @param rate  input rate, 0 = default of the codec
 * @param ch    input channels, 0 = default
 * @param gain  %, <= 0 = 100
 * @param name  name of the source, NULL = the name of the kind
 * @return the source, NULL if there are too many sources
 */
static struct source *source_new(enum src_kind kind, int fd, enum codec codec, int rate, int ch,
                                 int gain, const char *name)
{
    struct source *s = NULL;
    int i;

    pthread_mutex_lock(&lock);
    for (i = 0; i < MAX_SOURCES; i++)
        if (!sources[i].used) {
            s = &sources[i];
            break;
        }
    if (s) {
        memset(s, 0, offsetof(struct source, ring));
        s->head = s->tail = 0;
        s->in_eof = s->eof = s->started = s->done = 0;
        s->played = 0;
        s->used = 1;
        s->id = next_id++;
        s->kind = kind;
        s->fd = fd;
        s->reply_fd = -1;
        s->gain = gain > 0 ? gain : 100;
        s->last_data = 0;                   /* streams: active only once data comes */
        snprintf(s->name, sizeof(s->name), "%s", name ? name : kind_names[kind]);
        dec_init(&s->dec, codec, rate, ch);
    }
    pthread_mutex_unlock(&lock);
    if (s && debug) printf("talkd: source %d %s (%s, %s)\n", s->id, s->name, kind_names[kind], codec_name(codec));
    return s;
}

/**
 * @brief Free a source: sends "DONE" to reply_fd, closes the descriptors, frees the decoder.
 *
 * Called by the main thread when the mixer marked the source done (or on errors).
 *
 * @param s source
 */
static void source_free(struct source *s)
{
    if (debug) printf("talkd: source %d %s finished, %.1f s played\n", s->id, s->name, s->played / 16000.0);
    if (s->reply_fd >= 0) {
        say(s->reply_fd, "DONE\n");
        if (s->reply_fd != s->fd) close(s->reply_fd);
    }
    if (s->fd >= 0) close(s->fd);
    dec_free(&s->dec);
    pthread_mutex_lock(&lock);
    s->used = 0;
    pthread_mutex_unlock(&lock);
}

/**
 * @brief Free space in the ring of a source.
 * @param s source
 * @return free samples
 */
static unsigned ring_space(struct source *s)
{
    unsigned n;

    pthread_mutex_lock(&lock);
    n = RING - (s->head - s->tail);
    pthread_mutex_unlock(&lock);
    return n;
}

/**
 * @brief Append decoded samples to the ring of a source and wake the mixer.
 *
 * The caller makes sure there is room (ring_space() >= FEED_MIN). Updates last_data.
 *
 * @param s source
 * @param x samples
 * @param n number of samples
 */
static void push(struct source *s, const int16_t *x, size_t n)
{
    size_t i;

    if (!n) return;
    pthread_mutex_lock(&lock);
    for (i = 0; i < n; i++) s->ring[(s->head + i) % RING] = x[i];
    s->head += n;
    s->last_data = now_ms();
    pthread_mutex_unlock(&lock);
    out_kick();
}

/**
 * @brief Raw input bytes of a source to the decoder and the ring.
 *
 * On a decoder error the input of the source ends (in_eof) and its buffered
 * input is dropped.
 *
 * @param s source
 * @param b input bytes
 * @param n number of bytes
 */
static void feed_bytes(struct source *s, uint8_t *b, size_t n)
{
    static int16_t out[FEED_MIN];
    size_t k;

    k = dec_feed(&s->dec, b, n, out, FEED_MIN);
    push(s, out, k);
    if (s->dec.error) {
        fprintf(stderr, "talkd: source %d %s: bad or unsupported audio (%s)\n", s->id, s->name,
                codec_name(s->dec.codec));
        s->in_eof = 1;
        s->dec.in_len = 0;
    }
}

/**
 * @brief Read and decode while there is room in the ring.
 *
 * Returns when the ring has less than FEED_MIN free samples, when the input
 * would block, or at the end of the input (then the source is marked eof, so
 * the mixer can finish it).
 *
 * @param s source
 */
static void fill(struct source *s)
{
    static int16_t out[FEED_MIN];
    uint8_t buf[4096];
    size_t k, want;
    ssize_t r;

    while (!s->done) {
        if (ring_space(s) < FEED_MIN) return;
        k = dec_feed(&s->dec, NULL, 0, out, FEED_MIN);     /* input already buffered */
        if (k) {
            push(s, out, k);
            continue;
        }
        if (s->in_eof || s->fd < 0) {          /* all decoded: the mixer can finish it */
            if (s->linger_ms && s->kind == S_SOCK && !s->eof) {
                long long t = now_ms();
                if (!s->eof_at) s->eof_at = t;
                if (t - s->eof_at < s->linger_ms) return;   /* a PLAY can still continue it */
            }
            pthread_mutex_lock(&lock);
            s->eof = 1;
            pthread_mutex_unlock(&lock);
            return;
        }
        want = dec_space(&s->dec);
        if (want > sizeof(buf)) want = sizeof(buf);
        if (want == 0) {                                    /* decoder stuck */
            s->in_eof = 1;
            s->dec.in_len = 0;
            continue;
        }
        r = read(s->fd, buf, want);
        if (r > 0) {
            feed_bytes(s, buf, r);
        } else if (r == 0) {
            s->in_eof = 1;
        } else {
            if (errno == EAGAIN || errno == EINTR) return;
            s->in_eof = 1;
        }
    }
}

/** @brief STOP: drop the buffered audio and the input of every source (they finish at once). */
static void stop_all(void)
{
    int i;

    pthread_mutex_lock(&lock);
    for (i = 0; i < MAX_SOURCES; i++) {
        struct source *s = &sources[i];
        if (!s->used) continue;
        s->tail = s->head;
        s->dec.in_len = 0;
        s->in_eof = s->eof = 1;
    }
    pthread_mutex_unlock(&lock);
}

/**
 * @brief STATUS reply: JSON with playing, volume, AAC decoder availability and the sources.
 * @param b    output
 * @param size size of b
 * @return the length written (as snprintf)
 */
static int status_json(char *b, size_t size)
{
    int i, n;

    n = snprintf(b, size, "{\"error\":false,\"playing\":%s,\"volume\":%d,\"aac\":%s,\"sources\":[",
                 out_playing() ? "true" : "false", out_volume(-1), aac_available() == 0 ? "true" : "false");
    pthread_mutex_lock(&lock);
    for (i = 0; i < MAX_SOURCES && n < (int) size - 200; i++) {
        struct source *s = &sources[i];
        if (!s->used) continue;
        n += snprintf(b + n, size - n, "%s{\"id\":%d,\"type\":\"%s\",\"name\":\"%s\",\"codec\":\"%s\","
                      "\"played_ms\":%llu,\"buffered_ms\":%u}",
                      b[n - 1] == '[' ? "" : ",", s->id, kind_names[s->kind], s->name,
                      codec_name(s->dec.codec), s->played / 16, (s->head - s->tail) / 16);
    }
    pthread_mutex_unlock(&lock);
    n += snprintf(b + n, size - n, "]}");
    return n;
}

/**
 * @brief Open a local file as a source (codec guessed from its first bytes and extension).
 * @param path   file
 * @param gain   %, <= 0 = 100
 * @param err    receives the error message
 * @param errlen size of err
 * @return the source, NULL on errors (not a regular file, AAC without decoder, too many sources)
 */
static struct source *file_source(const char *path, int gain, char *err, size_t errlen)
{
    uint8_t head[64];
    struct source *s;
    struct stat sb;
    ssize_t n;
    int fd, c;

    fd = open(path, O_RDONLY);
    if (fd < 0 || fstat(fd, &sb) != 0 || !S_ISREG(sb.st_mode)) {
        snprintf(err, errlen, "%s: %s", path, fd < 0 ? strerror(errno) : "not a file");
        if (fd >= 0) close(fd);
        return NULL;
    }
    n = read(fd, head, sizeof(head));
    c = codec_guess(head, n > 0 ? n : 0, path);
    lseek(fd, 0, SEEK_SET);
    if (c == C_AAC && aac_available() != 0) {
        snprintf(err, errlen, "no AAC decoder (libaw_aacdec.so)");
        close(fd);
        return NULL;
    }
    s = source_new(S_FILE, fd, c, 0, 0, gain, strrchr(path, '/') ? strrchr(path, '/') + 1 : path);
    if (!s) {
        snprintf(err, errlen, "too many sources");
        close(fd);
    }
    return s;
}

/**
 * @brief PLAY name=X: continue the stream X if its input ended and it is still playing.
 *
 * The new connection becomes the input of the source, so pieces of audio sent
 * one after the other (the talk button of the web page) play one after the
 * other instead of being mixed. The codec of the stream is kept.
 *
 * @param fd   new connection
 * @param name name= of the PLAY line
 * @param gain gain= of the PLAY line, <= 0 = keep
 * @return the source, NULL if there is no such stream
 */
static struct source *source_continue(int fd, const char *name, int gain)
{
    struct source *s = NULL;
    int i, old = -1;

    pthread_mutex_lock(&lock);
    for (i = 0; i < MAX_SOURCES; i++) {
        struct source *x = &sources[i];
        if (x->used && x->kind == S_SOCK && x->in_eof && !x->done && !x->dec.error &&
            !strcmp(x->name, name)) {
            s = x;
            break;
        }
    }
    if (s) {
        old = s->fd;
        s->fd = fd;
        s->reply_fd = fd;
        s->in_eof = s->eof = 0;
        s->eof_at = 0;
        if (gain > 0) s->gain = gain;
    }
    pthread_mutex_unlock(&lock);
    if (old >= 0) close(old);
    if (s && debug) printf("talkd: source %d %s continued\n", s->id, s->name);
    return s;
}

/** @brief key=value options of a PLAY or FILE line. */
struct opts {
    int codec, rate, ch, gain;  /**< codec=, rate=, ch=, gain= (0 = default) */
    int prebuf, linger;         /**< prebuf=, linger= (ms, 0 = default) */
    char name[64];              /**< name= */
};

/**
 * @brief Parse "k=v" tokens separated by sep (codec, rate, ch, gain, name; others are ignored).
 * @param p   string, modified (strtok_r)
 * @param sep separators
 * @param o   receives the options
 * @return 0, or -1 on a bad codec
 */
static int parse_opts(char *p, const char *sep, struct opts *o)
{
    char *tok, *save, *v;

    for (tok = strtok_r(p, sep, &save); tok; tok = strtok_r(NULL, sep, &save)) {
        v = strchr(tok, '=');
        if (!v) continue;
        *v++ = 0;
        if (!strcmp(tok, "codec")) {
            if ((o->codec = codec_parse(v)) < 0) return -1;
        } else if (!strcmp(tok, "rate")) o->rate = atoi(v);
        else if (!strcmp(tok, "ch")) o->ch = atoi(v);
        else if (!strcmp(tok, "gain")) o->gain = atoi(v);
        else if (!strcmp(tok, "name")) snprintf(o->name, sizeof(o->name), "%s", v);
        else if (!strcmp(tok, "prebuf")) o->prebuf = atoi(v);
        else if (!strcmp(tok, "linger")) o->linger = atoi(v);
    }
    return 0;
}

/* ------------------------------------------------------------------------ */
/* UNIX socket: one header line                                             */

/**
 * @brief Execute the header line of a connection: PLAY, FILE, STOP, VOLUME or STATUS.
 *
 * The connection leaves the header phase: it becomes a source (PLAY; FILE,
 * which replies "DONE" at the end) or is closed after the reply.
 *
 * @param c        connection
 * @param line     header line, without the newline (modified)
 * @param rest     bytes received after the line (first audio of PLAY)
 * @param rest_len number of bytes in rest
 */
static void ctl_line(struct conn *c, char *line, uint8_t *rest, size_t rest_len)
{
    struct opts o = { .codec = C_AUTO };
    struct source *s;
    char err[256], b[4096], *arg;
    int fd = c->fd;

    c->fd = -1;                                 /* the connection leaves the header phase */
    arg = strchr(line, ' ');
    if (arg) *arg++ = 0;
    if (!strcasecmp(line, "PLAY")) {
        if (arg && parse_opts(arg, " \t", &o) < 0) {
            say(fd, "ERR unknown codec\n");
            close(fd);
            return;
        }
        s = o.name[0] ? source_continue(fd, o.name, o.gain) : NULL;
        if (!s) s = source_new(S_SOCK, fd, o.codec, o.rate, o.ch, o.gain, o.name[0] ? o.name : NULL);
        if (!s) {
            say(fd, "ERR too many sources\n");
            close(fd);
            return;
        }
        s->reply_fd = fd;
        pthread_mutex_lock(&lock);
        s->prebuf = o.prebuf > 0 ? (unsigned) (o.prebuf < 1000 ? o.prebuf : 1000) * 16 : 0;
        s->linger_ms = o.linger > 0 ? (o.linger < 5000 ? o.linger : 5000) : 0;
        pthread_mutex_unlock(&lock);
        say(fd, "OK %d\n", s->id);
        if (rest_len) feed_bytes(s, rest, rest_len);
        fill(s);
    } else if (!strcasecmp(line, "FILE") && arg) {
        char *sp = strchr(arg, ' ');
        if (sp) {
            *sp++ = 0;
            parse_opts(sp, " \t", &o);
        }
        s = file_source(arg, o.gain, err, sizeof(err));
        if (!s) {
            say(fd, "ERR %s\n", err);
            close(fd);
            return;
        }
        s->reply_fd = fd;
        say(fd, "OK %d\n", s->id);
        fill(s);
    } else if (!strcasecmp(line, "STOP")) {
        stop_all();
        say(fd, "OK\n");
        close(fd);
    } else if (!strcasecmp(line, "VOLUME")) {
        say(fd, "OK %d\n", out_volume(arg ? atoi(arg) : -1));
        close(fd);
    } else if (!strcasecmp(line, "STATUS")) {
        status_json(b, sizeof(b));
        say(fd, "OK %s\n", b);
        close(fd);
    } else {
        say(fd, "ERR unknown command\n");
        close(fd);
    }
}

/**
 * @brief Bytes arrived on a connection in the header phase.
 *
 * Executes the line once it is complete (ctl_line()); closes the connection
 * at EOF, on errors or if the header is too long.
 *
 * @param c connection
 */
static void conn_read(struct conn *c)
{
    ssize_t r = read(c->fd, c->buf + c->len, HDR_MAX - c->len);
    char *end;
    size_t hl;

    if (r <= 0) {
        if (r < 0 && (errno == EAGAIN || errno == EINTR)) return;
        close(c->fd);
        c->fd = -1;
        return;
    }
    c->len += r;
    c->buf[c->len] = 0;
    end = memchr(c->buf, '\n', c->len);
    if (end) {
        hl = end - c->buf + 1;
        *end = 0;
        if (end > c->buf && end[-1] == '\r') end[-1] = 0;
        ctl_line(c, c->buf, (uint8_t *) c->buf + hl, c->len - hl);
        return;
    }
    if (c->len >= HDR_MAX) {                    /* header too long */
        close(c->fd);
        c->fd = -1;
    }
}

/**
 * @brief Accept a connection into a free slot of conns (closed if none is free).
 * @param lfd listening socket
 */
static void conn_accept(int lfd)
{
    int fd = accept(lfd, NULL, NULL), i;

    if (fd < 0) return;
    nonblock(fd);
    for (i = 0; i < MAX_CONN; i++)
        if (conns[i].fd < 0) {
            conns[i].fd = fd;
            conns[i].len = 0;
            conns[i].t0 = now_ms();
            return;
        }
    close(fd);
}

/* ------------------------------------------------------------------------ */

/**
 * @brief Create the listening UNIX socket (an old one is removed; mode 0666, non blocking).
 * @param path socket path
 * @return the socket, -1 on errors
 */
static int listen_unix(const char *path)
{
    struct sockaddr_un a;
    int fd;

    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    snprintf(a.sun_path, sizeof(a.sun_path), "%s", path);
    unlink(path);
    if (bind(fd, (struct sockaddr *) &a, sizeof(a)) != 0 || listen(fd, 8) != 0) {
        fprintf(stderr, "talkd: %s: %s\n", path, strerror(errno));
        close(fd);
        return -1;
    }
    chmod(path, 0666);
    nonblock(fd);
    return fd;
}

/**
 * @brief The daemon: output started, socket opened, then the main loop until SIGINT/SIGTERM.
 *
 * The main loop accepts connections, reads their header, reads and decodes the
 * input of the sources and frees the sources done.
 *
 * @return exit code: 0, 1 on errors at start
 */
static int daemon_main(void)
{
    struct pollfd pfd[2 + MAX_CONN + MAX_SOURCES];
    struct out_cfg oc = { cfg_device, cfg_amp, cfg_dispatcher, IDLE_MS, cfg_gain, cfg_aec_ref, cfg_half_duplex };
    int wake[2], ufd, i, n, tmo;
    char b[256];
    long long t;

    for (i = 0; i < MAX_CONN; i++) conns[i].fd = -1;
    if (pipe(wake) != 0) return 1;
    nonblock(wake[0]);
    nonblock(wake[1]);
    if (out_start(&oc, wake[1]) != 0) return 1;
    if (cfg_volume >= 0) out_volume(cfg_volume);
    ufd = listen_unix(cfg_socket);
    if (ufd < 0) {                              /* the socket is the only input */
        out_stop();
        return 1;
    }
    printf("talkd: running, device %s, volume %d, gain %d%%, socket %s, AAC decoder %s\n",
           cfg_device, out_volume(-1), cfg_gain, cfg_socket, aac_available() == 0 ? "yes" : "no");

    while (!quit) {
        n = 0;
        pfd[n].fd = wake[0];
        pfd[n++].events = POLLIN;
        pfd[n].fd = ufd;
        pfd[n++].events = POLLIN;
        for (i = 0; i < MAX_CONN; i++)
            if (conns[i].fd >= 0) {
                pfd[n].fd = conns[i].fd;
                pfd[n++].events = POLLIN;
            }
        for (i = 0; i < MAX_SOURCES; i++) {
            struct source *s = &sources[i];
            if (s->used && !s->in_eof && s->kind != S_FILE && s->fd >= 0 && ring_space(s) >= FEED_MIN) {
                pfd[n].fd = s->fd;
                pfd[n++].events = POLLIN;
            }
        }
        tmo = 1000;                             /* lingering streams: check them often */
        for (i = 0; i < MAX_SOURCES; i++)
            if (sources[i].used && sources[i].in_eof && !sources[i].eof && sources[i].linger_ms) tmo = 50;
        if (poll(pfd, n, tmo) < 0 && errno != EINTR) break;
        while (read(wake[0], b, sizeof(b)) > 0) ;
        for (i = 0; i < n; i++) {
            if (!(pfd[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            if (pfd[i].fd == ufd) conn_accept(ufd);
        }
        t = now_ms();
        for (i = 0; i < MAX_CONN; i++) {
            if (conns[i].fd < 0) continue;
            if (t - conns[i].t0 > 10000) {          /* no header in 10 s */
                close(conns[i].fd);
                conns[i].fd = -1;
                continue;
            }
            conn_read(&conns[i]);
        }
        for (i = 0; i < MAX_SOURCES; i++) {
            struct source *s = &sources[i];
            int done;
            if (!s->used) continue;
            pthread_mutex_lock(&lock);
            done = s->done;
            pthread_mutex_unlock(&lock);
            if (done) source_free(s);
            else fill(s);
        }
    }
    printf("talkd: exiting\n");
    out_stop();
    for (i = 0; i < MAX_SOURCES; i++)
        if (sources[i].used) source_free(&sources[i]);
    close(ufd);
    unlink(cfg_socket);
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Client                                                                   */

/**
 * @brief Connect to the socket of the daemon.
 * @return the socket, -1 on errors (message printed)
 */
static int client_connect(void)
{
    struct sockaddr_un a;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);

    memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    snprintf(a.sun_path, sizeof(a.sun_path), "%s", cfg_socket);
    if (fd < 0 || connect(fd, (struct sockaddr *) &a, sizeof(a)) != 0) {
        fprintf(stderr, "talkd: %s: %s (is talkd running?)\n", cfg_socket, strerror(errno));
        return -1;
    }
    return fd;
}

/**
 * @brief Client: send a line, optionally stdin, print the replies.
 * @param line       command line, with the newline
 * @param send_stdin send stdin after the line (then shut down the writing side)
 * @param wait_done  read the replies until "DONE" or "ERR"
 * @return exit code: 0 if OK, 1 otherwise
 */
static int client(const char *line, int send_stdin, int wait_done)
{
    char b[4096];
    ssize_t r, w;
    int fd = client_connect(), ok = 0, i;

    if (fd < 0) return 1;
    if (write(fd, line, strlen(line)) < 0) return 1;
    if (send_stdin) {
        while ((r = read(0, b, sizeof(b))) > 0)
            for (i = 0; i < r; i += w)
                if ((w = write(fd, b + i, r - i)) <= 0) return 1;
        shutdown(fd, SHUT_WR);
    }
    while ((r = read(fd, b, sizeof(b) - 1)) > 0) {
        b[r] = 0;
        fputs(b, stdout);
        if (!strncmp(b, "OK", 2)) ok = 1;
        if (!wait_done || strstr(b, "DONE") || !strncmp(b, "ERR", 3)) break;
    }
    close(fd);
    return ok ? 0 : 1;
}

/**
 * @brief Print the usage.
 * @param p program name
 */
static void usage(const char *p)
{
    fprintf(stderr,
            "usage: %s [-c FILE.json] [-d] [-p]     daemon (-p: print the configuration)\n"
            "       %s -f FILE [-g GAIN] [-n]       play a local file (WAV, PCM, G.711, AAC); -n: don't wait\n"
            "       %s -i [OPTIONS]                 play stdin, e.g. -i \"codec=pcm rate=8000\"\n"
            "       %s -s | -v [N] | -S             stop all, volume, status\n"
            "default configuration: %s\n", p, p, p, p, DEFAULT_CONFIG);
}

/**
 * @brief Daemon or client of itself, according to the options.
 * @param argc number of arguments
 * @param argv arguments
 * @return exit code
 */
int main(int argc, char **argv)
{
    const char *config_file = DEFAULT_CONFIG, *file = NULL, *in_opts = NULL;
    char line[PATH_MAX + 64], path[PATH_MAX];
    int c, print_only = 0, stop = 0, status = 0, vol = -2, gain = 0, nowait = 0, in = 0, loaded;

    while ((c = getopt(argc, argv, "c:dpf:g:ni::sv::Sh")) != -1) {
        switch (c) {
        case 'c': config_file = optarg; break;
        case 'd': cfg_debug = 1; break;
        case 'p': print_only = 1; break;
        case 'f': file = optarg; break;
        case 'g': gain = atoi(optarg); break;
        case 'n': nowait = 1; break;
        case 'i': in = 1; in_opts = optarg ? optarg : (optind < argc && argv[optind][0] != '-' ? argv[optind++] : ""); break;
        case 's': stop = 1; break;
        case 'v': vol = optarg ? atoi(optarg) : (optind < argc && argv[optind][0] != '-' ? atoi(argv[optind++]) : -1); break;
        case 'S': status = 1; break;
        default: usage(argv[0]); return c == 'h' ? 0 : 1;
        }
    }
    c = cfg_debug;
    loaded = config_load(config_file, cfg_items, CFG_N);
    if (loaded < 0) return 1;
    cfg_debug |= c;
    debug = cfg_debug;
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, NULL, _IOLBF, 0);

    if (file) {
        if (!realpath(file, path)) {
            fprintf(stderr, "talkd: %s: %s\n", file, strerror(errno));
            return 1;
        }
        snprintf(line, sizeof(line), "FILE %s gain=%d\n", path, gain);
        return client(line, 0, !nowait);
    }
    if (in) {
        snprintf(line, sizeof(line), "PLAY %s\n", in_opts);
        return client(line, 1, !nowait);
    }
    if (stop) return client("STOP\n", 0, 0);
    if (status) return client("STATUS\n", 0, 0);
    if (vol != -2) {
        snprintf(line, sizeof(line), "VOLUME %d\n", vol);
        return client(vol >= 0 ? line : "VOLUME\n", 0, 0);
    }
    if (print_only) {
        config_print(cfg_items, CFG_N);
        return 0;
    }
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    printf("talkd: configuration %s%s\n", config_file, loaded ? "" : " missing, defaults used");
    return daemon_main();
}
