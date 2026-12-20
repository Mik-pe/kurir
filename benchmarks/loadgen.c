// Multi-threaded kqueue + OpenSSL HTTP/1.1 & HTTPS keep-alive/pipelined load generator.
// Designed so the client never bottlenecks when benchmarking 500k–2M+ RPS servers.
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

typedef struct {
    int fd;
    SSL *ssl;
    int tls_ready;
    int req_in_flight;
    size_t write_off;
    size_t read_len;
    uint64_t send_ns;
    char rbuf[65536];
} Conn;

typedef struct {
    const char *host;
    int port;
    const char *req_buf;
    size_t req_len;
    int pipeline;
    int conns_per_thread;
    double duration_sec;
    int use_tls;
    SSL_CTX *ssl_ctx;

    // Outputs
    uint64_t total_reqs;
    uint64_t total_bytes;
    uint64_t errors;
    uint32_t *lat_us;
    size_t lat_count;
    size_t lat_cap;
} ThreadArg;

static int make_nonblock_conn(const char *host, int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
#ifdef SO_NOSIGPIPE
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    inet_pton(AF_INET, host, &addr.sin_addr);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    int fl = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    return fd;
}

// Parse complete HTTP/1.1 responses in `c->rbuf[0..c->read_len]`.
// Returns number of complete 200 responses parsed, or -1 on protocol error.
static int consume_responses(Conn *c, uint64_t *errors_out) {
    int completed = 0;
    size_t pos = 0;
    while (pos < c->read_len) {
        size_t rem = c->read_len - pos;
        if (rem < 16) break;
        char *p = c->rbuf + pos;
        char *hdr_end = NULL;
        for (size_t i = 0; i + 3 < rem; i++) {
            if (p[i] == '\r' && p[i + 1] == '\n' && p[i + 2] == '\r' && p[i + 3] == '\n') {
                hdr_end = p + i;
                break;
            }
        }
        if (!hdr_end) break;

        size_t head_len = (size_t)(hdr_end - p) + 4;
        // Validate 200 status
        if (memcmp(p, "HTTP/1.1 200", 12) != 0 && memcmp(p, "HTTP/1.0 200", 12) != 0) {
            (*errors_out)++;
        }

        // Find Content-Length (case-insensitive)
        long cl = 0;
        char *scan = p;
        while (scan < hdr_end) {
            if ((size_t)(hdr_end - scan) >= 15 && strncasecmp(scan, "content-length:", 15) == 0) {
                scan += 15;
                while (scan < hdr_end && (*scan == ' ' || *scan == '\t')) scan++;
                cl = strtol(scan, NULL, 10);
                break;
            }
            char *nl = memchr(scan, '\n', (size_t)(hdr_end - scan));
            if (!nl) break;
            scan = nl + 1;
        }
        if (cl < 0) return -1;
        if (rem < head_len + (size_t)cl) break;
        pos += head_len + (size_t)cl;
        completed++;
    }
    if (pos > 0) {
        if (pos < c->read_len) {
            memmove(c->rbuf, c->rbuf + pos, c->read_len - pos);
        }
        c->read_len -= pos;
    }
    return completed;
}

static void arm_write(int kq, int fd, int idx, int enable) {
    struct kevent ev;
    EV_SET(&ev, (uintptr_t)fd, EVFILT_WRITE, enable ? (EV_ADD | EV_ENABLE) : EV_DELETE, 0, 0, (void *)(uintptr_t)idx);
    kevent(kq, &ev, 1, NULL, 0, NULL);
}

static void *worker_fn(void *argp) {
    ThreadArg *arg = (ThreadArg *)argp;
    int nconns = arg->conns_per_thread;
    Conn *conns = calloc((size_t)nconns, sizeof(Conn));
    int kq = kqueue();

    for (int i = 0; i < nconns; i++) {
        int fd = make_nonblock_conn(arg->host, arg->port);
        if (fd < 0) {
            conns[i].fd = -1;
            arg->errors++;
            continue;
        }
        conns[i].fd = fd;
        if (arg->use_tls) {
            // Do blocking TLS handshake up front before timed benchmark loop
            int fl = fcntl(fd, F_GETFL, 0);
            fcntl(fd, F_SETFL, fl & ~O_NONBLOCK);
            SSL *ssl = SSL_new(arg->ssl_ctx);
            SSL_set_fd(ssl, fd);
            if (SSL_connect(ssl) != 1) {
                SSL_free(ssl);
                close(fd);
                conns[i].fd = -1;
                arg->errors++;
                continue;
            }
            fcntl(fd, F_SETFL, fl | O_NONBLOCK);
            conns[i].ssl = ssl;
            conns[i].tls_ready = 1;
        } else {
            conns[i].tls_ready = 1;
        }

        struct kevent evs[2];
        EV_SET(&evs[0], (uintptr_t)fd, EVFILT_READ, EV_ADD | EV_ENABLE, 0, 0, (void *)(uintptr_t)i);
        EV_SET(&evs[1], (uintptr_t)fd, EVFILT_WRITE, EV_ADD | EV_ENABLE, 0, 0, (void *)(uintptr_t)i);
        kevent(kq, evs, 2, NULL, 0, NULL);
    }

    uint64_t start_ns = now_ns();
    uint64_t end_ns = start_ns + (uint64_t)(arg->duration_sec * 1e9);
    struct kevent events[256];
    struct timespec ts = {0, 50000000}; // 50ms

    while (now_ns() < end_ns) {
        int nev = kevent(kq, NULL, 0, events, 256, &ts);
        if (nev <= 0) continue;
        uint64_t tnow = now_ns();

        for (int e = 0; e < nev; e++) {
            int idx = (int)(uintptr_t)events[e].udata;
            Conn *c = &conns[idx];
            if (c->fd < 0) continue;

            if (events[e].filter == EVFILT_WRITE) {
                if (c->req_in_flight == 0) {
                    c->write_off = 0;
                    c->send_ns = tnow;
                    c->req_in_flight = arg->pipeline;
                }
                while (c->write_off < arg->req_len) {
                    ssize_t w;
                    if (arg->use_tls) {
                        w = SSL_write(c->ssl, arg->req_buf + c->write_off, (int)(arg->req_len - c->write_off));
                        if (w <= 0) {
                            int err = SSL_get_error(c->ssl, (int)w);
                            if (err == SSL_ERROR_WANT_WRITE || err == SSL_ERROR_WANT_READ) break;
                            arg->errors++;
                            goto reconnect;
                        }
                    } else {
                        w = write(c->fd, arg->req_buf + c->write_off, arg->req_len - c->write_off);
                        if (w < 0) {
                            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                            arg->errors++;
                            goto reconnect;
                        }
                    }
                    c->write_off += (size_t)w;
                }
                if (c->write_off >= arg->req_len) {
                    arm_write(kq, c->fd, idx, 0);
                }
            } else if (events[e].filter == EVFILT_READ) {
                while (1) {
                    size_t space = sizeof(c->rbuf) - c->read_len;
                    if (space == 0) break;
                    ssize_t r;
                    if (arg->use_tls) {
                        r = SSL_read(c->ssl, c->rbuf + c->read_len, (int)space);
                        if (r <= 0) {
                            int err = SSL_get_error(c->ssl, (int)r);
                            if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) break;
                            goto reconnect;
                        }
                    } else {
                        r = read(c->fd, c->rbuf + c->read_len, space);
                        if (r < 0) {
                            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                            goto reconnect;
                        }
                        if (r == 0) goto reconnect;
                    }
                    c->read_len += (size_t)r;
                    arg->total_bytes += (uint64_t)r;

                    int done = consume_responses(c, &arg->errors);
                    if (done < 0) {
                        arg->errors++;
                        goto reconnect;
                    }
                    if (done > 0) {
                        arg->total_reqs += (uint64_t)done;
                        c->req_in_flight -= done;
                        if (c->req_in_flight <= 0) {
                            uint64_t lat = (now_ns() - c->send_ns) / 1000ULL;
                            if (arg->lat_count < arg->lat_cap) {
                                arg->lat_us[arg->lat_count++] = (uint32_t)lat;
                            }
                            // Immediately send next batch synchronously to minimize latency!
                            c->write_off = 0;
                            c->send_ns = now_ns();
                            c->req_in_flight = arg->pipeline;
                            while (c->write_off < arg->req_len) {
                                ssize_t w;
                                if (arg->use_tls) {
                                    w = SSL_write(c->ssl, arg->req_buf + c->write_off, (int)(arg->req_len - c->write_off));
                                    if (w <= 0) {
                                        int err = SSL_get_error(c->ssl, (int)w);
                                        if (err == SSL_ERROR_WANT_WRITE || err == SSL_ERROR_WANT_READ) {
                                            arm_write(kq, c->fd, idx, 1);
                                            break;
                                        }
                                        goto reconnect;
                                    }
                                } else {
                                    w = write(c->fd, arg->req_buf + c->write_off, arg->req_len - c->write_off);
                                    if (w < 0) {
                                        if (errno == EAGAIN || errno == EWOULDBLOCK) {
                                            arm_write(kq, c->fd, idx, 1);
                                            break;
                                        }
                                        goto reconnect;
                                    }
                                }
                                c->write_off += (size_t)w;
                            }
                        }
                    }
                    if (arg->use_tls && SSL_pending(c->ssl) > 0) continue;
                    if (!arg->use_tls) continue;
                    break;
                }
            }
            continue;

        reconnect:
            if (c->ssl) { SSL_free(c->ssl); c->ssl = NULL; }
            if (c->fd >= 0) { close(c->fd); c->fd = -1; }
            c->read_len = 0;
            c->write_off = 0;
            c->req_in_flight = 0;
            int nfd = make_nonblock_conn(arg->host, arg->port);
            if (nfd >= 0) {
                c->fd = nfd;
                if (arg->use_tls) {
                    int fl = fcntl(nfd, F_GETFL, 0);
                    fcntl(nfd, F_SETFL, fl & ~O_NONBLOCK);
                    SSL *ssl = SSL_new(arg->ssl_ctx);
                    SSL_set_fd(ssl, nfd);
                    if (SSL_connect(ssl) != 1) {
                        SSL_free(ssl);
                        close(nfd);
                        c->fd = -1;
                        continue;
                    }
                    fcntl(nfd, F_SETFL, fl | O_NONBLOCK);
                    c->ssl = ssl;
                }
                struct kevent evs[2];
                EV_SET(&evs[0], (uintptr_t)nfd, EVFILT_READ, EV_ADD | EV_ENABLE, 0, 0, (void *)(uintptr_t)idx);
                EV_SET(&evs[1], (uintptr_t)nfd, EVFILT_WRITE, EV_ADD | EV_ENABLE, 0, 0, (void *)(uintptr_t)idx);
                kevent(kq, evs, 2, NULL, 0, NULL);
            }
        }
    }

    for (int i = 0; i < nconns; i++) {
        if (conns[i].ssl) SSL_free(conns[i].ssl);
        if (conns[i].fd >= 0) close(conns[i].fd);
    }
    close(kq);
    free(conns);
    return NULL;
}

static int cmp_u32(const void *a, const void *b) {
    uint32_t va = *(const uint32_t *)a;
    uint32_t vb = *(const uint32_t *)b;
    return (va > vb) - (va < vb);
}

int main(int argc, char **argv) {
    const char *host = "127.0.0.1";
    int port = 8080;
    const char *path = "/plaintext";
    int threads = 4;
    int total_conns = 64;
    int pipeline = 1;
    double duration = 3.0;
    int use_tls = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--host") == 0 && i + 1 < argc) host = argv[++i];
        else if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) port = atoi(argv[++i]);
        else if (strcmp(argv[i], "--path") == 0 && i + 1 < argc) path = argv[++i];
        else if (strcmp(argv[i], "--threads") == 0 && i + 1 < argc) threads = atoi(argv[++i]);
        else if (strcmp(argv[i], "--conns") == 0 && i + 1 < argc) total_conns = atoi(argv[++i]);
        else if (strcmp(argv[i], "--pipeline") == 0 && i + 1 < argc) pipeline = atoi(argv[++i]);
        else if (strcmp(argv[i], "--duration") == 0 && i + 1 < argc) duration = atof(argv[++i]);
        else if (strcmp(argv[i], "--tls") == 0) use_tls = 1;
    }

    char single_req[1024];
    int slen = snprintf(single_req, sizeof(single_req),
        "GET %s HTTP/1.1\r\nHost: %s:%d\r\nUser-Agent: kurir-bench\r\nAccept: */*\r\n\r\n",
        path, host, port);
    size_t req_len = (size_t)slen * (size_t)pipeline;
    char *req_buf = malloc(req_len + 1);
    for (int i = 0; i < pipeline; i++) {
        memcpy(req_buf + i * slen, single_req, (size_t)slen);
    }

    SSL_CTX *ssl_ctx = NULL;
    if (use_tls) {
        ssl_ctx = SSL_CTX_new(TLS_client_method());
        SSL_CTX_set_verify(ssl_ctx, SSL_VERIFY_NONE, NULL);
    }

    ThreadArg *args = calloc((size_t)threads, sizeof(ThreadArg));
    pthread_t *tids = calloc((size_t)threads, sizeof(pthread_t));
    int conns_per = total_conns / threads;
    if (conns_per < 1) conns_per = 1;

    uint64_t t0 = now_ns();
    for (int i = 0; i < threads; i++) {
        args[i].host = host;
        args[i].port = port;
        args[i].req_buf = req_buf;
        args[i].req_len = req_len;
        args[i].pipeline = pipeline;
        args[i].conns_per_thread = conns_per;
        args[i].duration_sec = duration;
        args[i].use_tls = use_tls;
        args[i].ssl_ctx = ssl_ctx;
        args[i].lat_cap = 200000;
        args[i].lat_us = malloc(args[i].lat_cap * sizeof(uint32_t));
        pthread_create(&tids[i], NULL, worker_fn, &args[i]);
    }

    uint64_t sum_reqs = 0, sum_bytes = 0, sum_errs = 0;
    size_t total_lats = 0;
    for (int i = 0; i < threads; i++) {
        pthread_join(tids[i], NULL);
        sum_reqs += args[i].total_reqs;
        sum_bytes += args[i].total_bytes;
        sum_errs += args[i].errors;
        total_lats += args[i].lat_count;
    }
    double elapsed = (double)(now_ns() - t0) / 1e9;

    uint32_t *all_lats = malloc((total_lats + 1) * sizeof(uint32_t));
    size_t off = 0;
    for (int i = 0; i < threads; i++) {
        memcpy(all_lats + off, args[i].lat_us, args[i].lat_count * sizeof(uint32_t));
        off += args[i].lat_count;
        free(args[i].lat_us);
    }
    qsort(all_lats, total_lats, sizeof(uint32_t), cmp_u32);
    uint32_t p50 = total_lats ? all_lats[(size_t)(total_lats * 0.50)] : 0;
    uint32_t p95 = total_lats ? all_lats[(size_t)(total_lats * 0.95)] : 0;
    uint32_t p99 = total_lats ? all_lats[(size_t)(total_lats * 0.99)] : 0;

    printf("{\"rps\":%.1f,\"requests\":%llu,\"mb_s\":%.2f,\"p50_us\":%u,\"p95_us\":%u,\"p99_us\":%u,\"errors\":%llu,\"elapsed_s\":%.3f}\n",
        (double)sum_reqs / elapsed,
        (unsigned long long)sum_reqs,
        ((double)sum_bytes / (1024.0 * 1024.0)) / elapsed,
        p50, p95, p99,
        (unsigned long long)sum_errs,
        elapsed);

    free(all_lats);
    free(args);
    free(tids);
    free(req_buf);
    if (ssl_ctx) SSL_CTX_free(ssl_ctx);
    return 0;
}
