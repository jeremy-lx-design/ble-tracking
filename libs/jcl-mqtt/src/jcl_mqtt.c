#include "jcl_mqtt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET sock_t;
#define SOCK_BAD INVALID_SOCKET
#define sock_close closesocket
#define SOCK_EAGAIN(e) ((e) == WSAEWOULDBLOCK)
static int sock_errno(void) { return WSAGetLastError(); }
#else
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int sock_t;
#define SOCK_BAD (-1)
#define sock_close close
#define SOCK_EAGAIN(e) ((e) == EAGAIN || (e) == EWOULDBLOCK || (e) == EINPROGRESS)
static int sock_errno(void) { return errno; }
#endif

struct jcl_mqtt {
    sock_t   s;
    bool     up;
    int      keepalive_s;
    double   last_tx;
    double   last_rx;
    bool     ping_out;
    uint16_t next_id;
    uint8_t *rx;
    size_t   rx_len, rx_cap;
    char     err[160];
};

static double now_s(void)
{
#ifdef _WIN32
    return (double)GetTickCount64() / 1000.0;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
#endif
}

static void set_err(jcl_mqtt_t *m, const char *fmt, const char *arg)
{
    snprintf(m->err, sizeof(m->err), fmt, arg ? arg : "");
}

jcl_mqtt_t *jcl_mqtt_new(void)
{
#ifdef _WIN32
    static bool wsa;
    if (!wsa) {
        WSADATA d;
        WSAStartup(MAKEWORD(2, 2), &d);
        wsa = true;
    }
#endif
    jcl_mqtt_t *m = calloc(1, sizeof(*m));
    m->s = SOCK_BAD;
    m->next_id = 1;
    return m;
}

void jcl_mqtt_free(jcl_mqtt_t *m)
{
    if (!m) {
        return;
    }
    jcl_mqtt_disconnect(m);
    free(m->rx);
    free(m);
}

bool jcl_mqtt_connected(const jcl_mqtt_t *m)
{
    return m && m->up;
}

const char *jcl_mqtt_error(const jcl_mqtt_t *m)
{
    return m->err;
}

static void drop(jcl_mqtt_t *m)
{
    if (m->s != SOCK_BAD) {
        sock_close(m->s);
    }
    m->s = SOCK_BAD;
    m->up = false;
    m->rx_len = 0;
}

static bool send_all(jcl_mqtt_t *m, const uint8_t *p, size_t n)
{
    while (n) {
        int w = send(m->s, (const char *)p, (int)n, 0);
        if (w <= 0) {
            set_err(m, "send failed%s", NULL);
            drop(m);
            return false;
        }
        p += w;
        n -= (size_t)w;
    }
    m->last_tx = now_s();
    return true;
}

/* ---- packet building ---- */

typedef struct {
    uint8_t *b;
    size_t   len, cap;
} buf_t;

static void put(buf_t *b, const void *p, size_t n)
{
    if (b->len + n > b->cap) {
        b->cap = (b->len + n) * 2 + 64;
        b->b = realloc(b->b, b->cap);
    }
    memcpy(b->b + b->len, p, n);
    b->len += n;
}

static void put8(buf_t *b, uint8_t v) { put(b, &v, 1); }

static void put16(buf_t *b, uint16_t v)
{
    uint8_t x[2] = { (uint8_t)(v >> 8), (uint8_t)v };
    put(b, x, 2);
}

static void put_str(buf_t *b, const char *s, size_t n)
{
    put16(b, (uint16_t)n);
    put(b, s, n);
}

/* Prefix body with fixed header (type byte + remaining length) and send. */
static bool send_packet(jcl_mqtt_t *m, uint8_t type, const buf_t *body)
{
    uint8_t hdr[5];
    size_t h = 0;
    hdr[h++] = type;
    size_t rem = body ? body->len : 0;
    do {
        uint8_t d = rem % 128;
        rem /= 128;
        if (rem) d |= 0x80;
        hdr[h++] = d;
    } while (rem && h < 5);
    if (!send_all(m, hdr, h)) {
        return false;
    }
    return !body || !body->len || send_all(m, body->b, body->len);
}

/* ---- connect ---- */

static bool parse_uri(const char *uri, char *host, size_t hcap, char *port, size_t pcap)
{
    const char *p = uri;
    if (strncmp(p, "mqtt://", 7) == 0) {
        p += 7;
    } else if (strstr(p, "://")) {
        return false; /* mqtts:// etc. not supported */
    }
    const char *colon = strrchr(p, ':');
    const char *end = p + strlen(p);
    while (end > p && end[-1] == '/') end--;
    size_t hl = (colon && colon < end ? (size_t)(colon - p) : (size_t)(end - p));
    if (hl == 0 || hl >= hcap) {
        return false;
    }
    memcpy(host, p, hl);
    host[hl] = '\0';
    if (colon && colon < end) {
        size_t pl = (size_t)(end - colon - 1);
        if (pl == 0 || pl >= pcap) return false;
        memcpy(port, colon + 1, pl);
        port[pl] = '\0';
    } else {
        snprintf(port, pcap, "1883");
    }
    return true;
}

static void set_nonblock(sock_t s, bool on)
{
#ifdef _WIN32
    u_long v = on ? 1 : 0;
    ioctlsocket(s, FIONBIO, &v);
#else
    int fl = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, on ? (fl | O_NONBLOCK) : (fl & ~O_NONBLOCK));
#endif
}

static bool tcp_connect(jcl_mqtt_t *m, const char *host, const char *port, int timeout_ms)
{
    struct addrinfo hints = { 0 }, *res = NULL;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port, &hints, &res) != 0 || !res) {
        set_err(m, "can't resolve %s", host);
        return false;
    }
    for (struct addrinfo *a = res; a; a = a->ai_next) {
        sock_t s = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (s == SOCK_BAD) continue;
        set_nonblock(s, true);
        int rc = connect(s, a->ai_addr, (int)a->ai_addrlen);
        if (rc != 0 && SOCK_EAGAIN(sock_errno())) {
            fd_set wf, ef;
            FD_ZERO(&wf);
            FD_ZERO(&ef);
            FD_SET(s, &wf);
            FD_SET(s, &ef);
            struct timeval tv = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
            rc = select((int)s + 1, NULL, &wf, &ef, &tv) == 1 && FD_ISSET(s, &wf) ? 0 : -1;
            if (rc == 0) {
                int soerr = 0;
                socklen_t sl = sizeof(soerr);
                getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&soerr, &sl);
                rc = soerr ? -1 : 0;
            }
        }
        if (rc == 0) {
            set_nonblock(s, false);
            int one = 1;
            setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof(one));
            m->s = s;
            freeaddrinfo(res);
            return true;
        }
        sock_close(s);
    }
    freeaddrinfo(res);
    set_err(m, "can't connect to %s", host);
    return false;
}

static bool wait_readable(jcl_mqtt_t *m, int timeout_ms)
{
    fd_set rf;
    FD_ZERO(&rf);
    FD_SET(m->s, &rf);
    struct timeval tv = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
    return select((int)m->s + 1, &rf, NULL, NULL, &tv) == 1;
}

/* Read into rx buffer; false on EOF/error. */
static bool fill(jcl_mqtt_t *m)
{
    if (m->rx_cap - m->rx_len < 4096) {
        m->rx_cap = m->rx_cap ? m->rx_cap * 2 : 16384;
        m->rx = realloc(m->rx, m->rx_cap);
    }
    int r = recv(m->s, (char *)m->rx + m->rx_len, (int)(m->rx_cap - m->rx_len), 0);
    if (r <= 0) {
        set_err(m, "connection closed%s", NULL);
        drop(m);
        return false;
    }
    m->rx_len += (size_t)r;
    m->last_rx = now_s();
    return true;
}

/* If a complete packet is buffered, return its total length and set type/body. */
static size_t next_packet(jcl_mqtt_t *m, uint8_t *type, const uint8_t **body, size_t *blen)
{
    if (m->rx_len < 2) return 0;
    size_t rem = 0, mul = 1, i = 1;
    for (;; i++) {
        if (i >= m->rx_len || i > 4) return 0;
        rem += (m->rx[i] & 0x7f) * mul;
        mul *= 128;
        if (!(m->rx[i] & 0x80)) break;
    }
    size_t total = i + 1 + rem;
    if (m->rx_len < total) return 0;
    *type = m->rx[0];
    *body = m->rx + i + 1;
    *blen = rem;
    return total;
}

static void consume(jcl_mqtt_t *m, size_t n)
{
    memmove(m->rx, m->rx + n, m->rx_len - n);
    m->rx_len -= n;
}

bool jcl_mqtt_connect(jcl_mqtt_t *m, const jcl_mqtt_opts_t *o, char *err, int errcap)
{
    jcl_mqtt_disconnect(m);
    char host[256], port[16];
    bool ok = false;
    if (!parse_uri(o->uri ? o->uri : "", host, sizeof(host), port, sizeof(port))) {
        set_err(m, "bad broker URI (expected mqtt://host[:port])%s", NULL);
        goto out;
    }
    int timeout = o->timeout_ms > 0 ? o->timeout_ms : 3000;
    if (!tcp_connect(m, host, port, timeout)) {
        goto out;
    }
    m->keepalive_s = o->keepalive_s > 0 ? o->keepalive_s : 30;

    buf_t b = { 0 };
    put_str(&b, "MQTT", 4);
    put8(&b, 4); /* protocol level 3.1.1 */
    uint8_t flags = 0x02; /* clean session */
    if (o->will_topic) flags |= 0x04 | (o->will_retain ? 0x20 : 0);
    if (o->username && o->username[0]) flags |= 0x80;
    if (o->password && o->password[0]) flags |= 0x40;
    put8(&b, flags);
    put16(&b, (uint16_t)m->keepalive_s);
    const char *cid = o->client_id ? o->client_id : "bletrack";
    put_str(&b, cid, strlen(cid));
    if (o->will_topic) {
        put_str(&b, o->will_topic, strlen(o->will_topic));
        const char *wm = o->will_msg ? o->will_msg : "";
        put_str(&b, wm, strlen(wm));
    }
    if (flags & 0x80) put_str(&b, o->username, strlen(o->username));
    if (flags & 0x40) put_str(&b, o->password, strlen(o->password));
    bool sent = send_packet(m, 0x10, &b);
    free(b.b);
    if (!sent) goto out;

    /* CONNACK */
    double deadline = now_s() + timeout / 1000.0;
    for (;;) {
        uint8_t type;
        const uint8_t *body;
        size_t blen;
        size_t n = next_packet(m, &type, &body, &blen);
        if (n) {
            if ((type & 0xf0) == 0x20 && blen >= 2) {
                uint8_t rc = body[1];
                consume(m, n);
                if (rc != 0) {
                    static const char *why[] = { "", "bad protocol version", "client id rejected",
                                                 "server unavailable", "bad username or password",
                                                 "not authorized" };
                    set_err(m, "broker refused: %s", rc < 6 ? why[rc] : "unknown");
                    drop(m);
                    goto out;
                }
                break;
            }
            consume(m, n);
            continue;
        }
        double left = deadline - now_s();
        if (left <= 0 || !wait_readable(m, (int)(left * 1000))) {
            set_err(m, "no CONNACK from broker%s", NULL);
            drop(m);
            goto out;
        }
        if (!fill(m)) goto out;
    }
    m->up = true;
    m->ping_out = false;
    m->last_rx = now_s();
    ok = true;
out:
    if (!ok && err) {
        snprintf(err, errcap, "%s", m->err);
    }
    return ok;
}

void jcl_mqtt_disconnect(jcl_mqtt_t *m)
{
    if (m->up) {
        uint8_t d[2] = { 0xe0, 0x00 };
        send_all(m, d, 2);
    }
    drop(m);
}

bool jcl_mqtt_subscribe(jcl_mqtt_t *m, const char *filter)
{
    if (!m->up) return false;
    buf_t b = { 0 };
    put16(&b, m->next_id++);
    if (!m->next_id) m->next_id = 1;
    put_str(&b, filter, strlen(filter));
    put8(&b, 0); /* QoS 0 */
    bool ok = send_packet(m, 0x82, &b);
    free(b.b);
    return ok;
}

bool jcl_mqtt_publish(jcl_mqtt_t *m, const char *topic, const void *data, size_t len, bool retain)
{
    if (!m->up) return false;
    buf_t b = { 0 };
    put_str(&b, topic, strlen(topic));
    if (len) put(&b, data, len);
    bool ok = send_packet(m, (uint8_t)(0x30 | (retain ? 1 : 0)), &b);
    free(b.b);
    return ok;
}

static void handle_publish(jcl_mqtt_t *m, uint8_t type, const uint8_t *body, size_t blen,
                           jcl_mqtt_msg_cb cb, void *user)
{
    if (blen < 2) return;
    size_t tl = (size_t)body[0] << 8 | body[1];
    if (2 + tl > blen) return;
    int qos = (type >> 1) & 3;
    size_t off = 2 + tl;
    uint16_t pid = 0;
    if (qos > 0) {
        if (off + 2 > blen) return;
        pid = (uint16_t)(body[off] << 8 | body[off + 1]);
        off += 2;
    }
    char topic[512];
    if (tl >= sizeof(topic)) return;
    memcpy(topic, body + 2, tl);
    topic[tl] = '\0';
    if (cb) cb(user, topic, body + off, blen - off);
    if (qos == 1) {
        uint8_t ack[4] = { 0x40, 0x02, (uint8_t)(pid >> 8), (uint8_t)pid };
        send_all(m, ack, 4);
    }
}

bool jcl_mqtt_loop(jcl_mqtt_t *m, int timeout_ms, jcl_mqtt_msg_cb cb, void *user)
{
    if (!m->up) return false;

    if (wait_readable(m, timeout_ms)) {
        if (!fill(m)) return false;
    }
    for (;;) {
        uint8_t type;
        const uint8_t *body;
        size_t blen;
        size_t n = next_packet(m, &type, &body, &blen);
        if (!n) break;
        switch (type & 0xf0) {
        case 0x30: handle_publish(m, type, body, blen, cb, user); break;
        case 0xd0: m->ping_out = false; break; /* PINGRESP */
        default: break;                        /* SUBACK etc. */
        }
        consume(m, n);
        if (!m->up) return false;
    }

    double t = now_s();
    if (m->ping_out && t - m->last_rx > m->keepalive_s * 1.5) {
        set_err(m, "broker not responding%s", NULL);
        drop(m);
        return false;
    }
    if (!m->ping_out && t - m->last_tx > m->keepalive_s * 0.5) {
        uint8_t p[2] = { 0xc0, 0x00 };
        if (!send_all(m, p, 2)) return false;
        m->ping_out = true;
    }
    return m->up;
}
