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

/*
 * wget_tls: TLS helper of the busybox wget, built on wolfSSL.
 *
 * busybox wget (CONFIG_FEATURE_WGET_OPENSSL) runs it in place of
 * "openssl s_client" and talks plain HTTP on stdin/stdout:
 *
 *   wget_tls s_client -quiet -connect host:port [-servername name]
 *            [-verify N -verify_return_error]
 *            [-verify_hostname name | -verify_ip ip] [-CAfile file]
 *
 * Without -verify* (wget --no-check-certificate) the certificate is not
 * checked. Otherwise the chain is verified against CA_FILE (or -CAfile)
 * and the name against the certificate. wolfSSL does not check IP
 * addresses against the certificate: with -verify an IP address is refused.
 *
 * busybox sends stderr to /dev/null and keeps the original one on fd 3:
 * the errors go there.
 */

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <sys/stat.h>
#include <unistd.h>

#include <wolfssl/options.h>
#include <wolfssl/ssl.h>

#ifndef CA_FILE
#define CA_FILE "/tmp/sd/yi-hack/etc/ssl/cacert.pem"
#endif

static int errfd = 2;

static void msg(const char *fmt, ...)
{
    char buf[256];
    int n;
    va_list ap;

    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof(buf) - 1, fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if (n > (int) sizeof(buf) - 2)
        n = sizeof(buf) - 2;
    buf[n++] = '\n';
    if (write(errfd, buf, n) < 0) {
        /* nothing to do */
    }
}

/* Use fd 3 when stderr is /dev/null and fd 3 is open (busybox wget) */
static void select_errfd(void)
{
    struct stat st2, stnull, st3;

    if (fstat(2, &st2) == 0 && stat("/dev/null", &stnull) == 0 &&
        S_ISCHR(st2.st_mode) && st2.st_rdev == stnull.st_rdev &&
        fstat(3, &st3) == 0)
        errfd = 3;
}

static int write_all(int fd, const char *buf, int len)
{
    while (len > 0) {
        int n = write(fd, buf, len);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        buf += n;
        len -= n;
    }
    return 0;
}

static int tcp_connect(const char *host, const char *port)
{
    struct addrinfo hints, *res, *r;
    int fd = -1, err;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    err = getaddrinfo(host, port, &hints, &res);
    if (err != 0) {
        msg("wget_tls: bad address '%s': %s", host, gai_strerror(err));
        return -1;
    }
    for (r = res; r; r = r->ai_next) {
        fd = socket(r->ai_family, r->ai_socktype, r->ai_protocol);
        if (fd < 0)
            continue;
        if (connect(fd, r->ai_addr, r->ai_addrlen) == 0)
            break;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0)
        msg("wget_tls: can't connect to '%s:%s'", host, port);
    return fd;
}

int main(int argc, char **argv)
{
    char *connect_to = NULL, *servername = NULL, *checkname = NULL;
    const char *cafile = CA_FILE;
    char *host, *port, *p;
    char buf[4096], err[80];
    int i, verify = 0, sock, ret = 1, in_open = 1;
    WOLFSSL_CTX *ctx = NULL;
    WOLFSSL *ssl = NULL;

    select_errfd();

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "s_client") || !strcmp(argv[i], "-quiet")) {
            /* accepted for compatibility */
        } else if (!strcmp(argv[i], "-connect") && i + 1 < argc) {
            connect_to = argv[++i];
        } else if (!strcmp(argv[i], "-servername") && i + 1 < argc) {
            servername = argv[++i];
        } else if (!strcmp(argv[i], "-verify") && i + 1 < argc) {
            verify = 1;
            i++;
        } else if (!strcmp(argv[i], "-verify_return_error")) {
            verify = 1;
        } else if ((!strcmp(argv[i], "-verify_hostname") ||
                    !strcmp(argv[i], "-verify_ip")) && i + 1 < argc) {
            verify = 1;
            checkname = argv[++i];
        } else if (!strcmp(argv[i], "-CAfile") && i + 1 < argc) {
            cafile = argv[++i];
        } else {
            msg("wget_tls: unknown option '%s'", argv[i]);
            return 1;
        }
    }
    if (!connect_to) {
        msg("usage: wget_tls s_client -connect host:port [-servername name] "
            "[-verify N -verify_return_error] [-verify_hostname name | -verify_ip ip] "
            "[-CAfile file]");
        return 1;
    }

    /* host:port, [ipv6]:port */
    host = strdup(connect_to);
    p = host ? strrchr(host, ':') : NULL;
    if (!p) {
        msg("wget_tls: bad address '%s'", connect_to);
        return 1;
    }
    *p = '\0';
    port = p + 1;
    if (host[0] == '[' && (p = strchr(host, ']')) != NULL) {
        *p = '\0';
        host++;
    }
    /* -verify_ip gives host:port */
    if (checkname && (p = strrchr(checkname, ':')) != NULL && strchr(checkname, '.'))
        *p = '\0';

    if (verify && checkname) {
        unsigned char addr[16];
        if (inet_pton(AF_INET, checkname, addr) == 1 ||
            inet_pton(AF_INET6, checkname, addr) == 1) {
            msg("wget_tls: can't check the certificate of an IP address, "
                "use the host name or --no-check-certificate");
            return 1;
        }
    }

    wolfSSL_Init();
    ctx = wolfSSL_CTX_new(wolfSSLv23_client_method());
    if (!ctx) {
        msg("wget_tls: out of memory");
        goto out;
    }
    if (verify) {
        if (wolfSSL_CTX_load_verify_locations(ctx, cafile, NULL) != WOLFSSL_SUCCESS) {
            msg("wget_tls: can't load CA certificates from '%s'", cafile);
            goto out;
        }
        wolfSSL_CTX_set_verify(ctx, WOLFSSL_VERIFY_PEER, NULL);
    } else {
        wolfSSL_CTX_set_verify(ctx, WOLFSSL_VERIFY_NONE, NULL);
    }

    sock = tcp_connect(host, port);
    if (sock < 0)
        goto out;

    ssl = wolfSSL_new(ctx);
    if (!ssl) {
        msg("wget_tls: out of memory");
        goto out;
    }
    if (servername)
        wolfSSL_UseSNI(ssl, WOLFSSL_SNI_HOST_NAME, servername, strlen(servername));
    if (verify && checkname)
        wolfSSL_check_domain_name(ssl, checkname);
    wolfSSL_set_fd(ssl, sock);

    if (wolfSSL_connect(ssl) != WOLFSSL_SUCCESS) {
        msg("wget_tls: TLS error with '%s': %s", host,
            wolfSSL_ERR_error_string(wolfSSL_get_error(ssl, 0), err));
        goto out;
    }

    /* Copy stdin to the server and the server to stdout */
    for (;;) {
        struct pollfd pfd[2];
        int n, nfds = 0;

        if (wolfSSL_pending(ssl) == 0) {
            pfd[0].fd = sock;
            pfd[0].events = POLLIN;
            pfd[0].revents = 0;
            nfds = 1;
            if (in_open) {
                pfd[1].fd = 0;
                pfd[1].events = POLLIN;
                pfd[1].revents = 0;
                nfds = 2;
            }
            if (poll(pfd, nfds, -1) < 0) {
                if (errno == EINTR)
                    continue;
                goto out;
            }
            if (nfds == 2 && (pfd[1].revents & (POLLIN | POLLHUP | POLLERR))) {
                n = read(0, buf, sizeof(buf));
                if (n <= 0) {
                    in_open = 0;
                } else if (wolfSSL_write(ssl, buf, n) != n) {
                    msg("wget_tls: write error");
                    goto out;
                }
            }
            if (!(pfd[0].revents & (POLLIN | POLLHUP | POLLERR)))
                continue;
        }

        n = wolfSSL_read(ssl, buf, sizeof(buf));
        if (n > 0) {
            if (write_all(1, buf, n) < 0)
                goto out;
            continue;
        }
        n = wolfSSL_get_error(ssl, n);
        if (n == WOLFSSL_ERROR_WANT_READ || n == WOLFSSL_ERROR_WANT_WRITE)
            continue;
        /* closed by the server (close_notify or TCP close) */
        ret = 0;
        break;
    }

out:
    if (ssl)
        wolfSSL_free(ssl);
    if (ctx)
        wolfSSL_CTX_free(ctx);
    wolfSSL_Cleanup();
    return ret;
}
