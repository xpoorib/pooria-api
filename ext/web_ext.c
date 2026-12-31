#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE /* expose strcasecmp/strcasestr/_SC_* under -std=c11 */
#endif
#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#include <strings.h> /* strcasecmp: strings.h on macOS/BSD, string.h suffices on glibc */
/* POORIA Web native extension — HTTP/1.1 client and server engine.
 *
 * CLIENT (web_http_request)
 *   One request per call over TCP (http://) or TLS (https://, Mbed TLS with
 *   certificate verification on by default). Supports Content-Length,
 *   chunked transfer-encoding, and read-to-close bodies; enforces header
 *   and body size limits; returns Map {status, status_text, headers,
 *   body, url}. Redirects are NOT followed automatically: Web.get follows
 *   them in POORIA (lib/Web.pooria) with an explicit hop limit so the policy
 *   is visible in library code.
 *
 * SERVER ENGINE (web_server_*)
 *   A single-threaded, poll(2)-based HTTP/1.1 engine. web_server_poll
 *   reads from every open connection without blocking, accumulates
 *   requests with hard limits (request line 8 KiB, headers 32 KiB, body
 *   configurable, default 1 MiB), enforces idle and header timeouts, and
 *   returns the complete requests as Maps. POORIA code (the router)
 *   computes a response and calls web_respond; the engine writes it and
 *   keeps the connection alive (HTTP/1.1 keep-alive) or closes it.
 *   The handler runs synchronously on the one VM: the engine multiplexes
 *   I/O across many connections, not handler execution. That limitation
 *   is documented, not hidden.
 *
 * ERRORS: "http" for protocol errors and network failures, "tls" for
 * TLS failures, "fault" for bad arguments/handles.
 */
#include "pooria.h"
#include "../src/common.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600 /* Vista+: WSAPoll */
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
/* mingw-w64 (UCRT64) ships no <poll.h>: map the poll API onto WSAPoll */
typedef struct por_pollfd { SOCKET fd; SHORT events; SHORT revents; } por_pollfd;
#define pollfd por_pollfd
#ifndef POLLIN
#define POLLIN 0x001
#endif
#ifndef POLLOUT
#define POLLOUT 0x004
#endif
typedef ULONG nfds_t;
#define poll(fds, n, timeout) WSAPoll((WSAPOLLFD *)(void *)(fds), (ULONG)(n), (timeout))
/* UCRT's string.h hides strcasestr under -std=c11 */
static char *por_strcasestr(const char *h, const char *n) {
  size_t nl = strlen(n);
  if (nl == 0) return (char *)h;
  for (; *h; h++) if (strncmp(h, n, nl) == 0) return (char *)h;
  return NULL;
}
#define strcasestr por_strcasestr
typedef SOCKET wsock_t;
#define WS_INVALID INVALID_SOCKET
#define ws_close closesocket
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
typedef int wsock_t;
#define WS_INVALID (-1)
#define ws_close close
#endif

#if defined(POR_EXT_TLS)
#include "mbedtls/build_info.h"
#include "mbedtls/ssl.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/error.h"
#include "mbedtls/net_sockets.h"
#endif

#define SLOT_HTTP_SERVER 40
#define SLOT_HTTP_CLIENT 41

#define MAX_REQ_LINE   8192
#define MAX_HDR_BYTES  32768
#define MAX_CONNS      256
#define DEFAULT_MAX_BODY (1024 * 1024)
#define DEFAULT_HEADER_TIMEOUT_MS 10000
#define DEFAULT_IDLE_TIMEOUT_MS 30000

/* ===================== shared helpers ==================================== */

static int wsinited = 0;
static void ws_init(void) {
  if (wsinited) return;
#ifdef _WIN32
  WSADATA w; WSAStartup(MAKEWORD(2, 2), &w);
#endif
  wsinited = 1;
}

static int ws_nonblock(wsock_t fd, int on) {
#ifdef _WIN32
  u_long m = on ? 1 : 0;
  return ioctlsocket(fd, FIONBIO, &m) == 0 ? 0 : -1;
#else
  int fl = fcntl(fd, F_GETFL, 0);
  if (fl < 0) return -1;
  if (on) fl |= O_NONBLOCK; else fl &= ~O_NONBLOCK;
  return fcntl(fd, F_SETFL, fl);
#endif
}

static int ws_poll1(wsock_t fd, int wr, int timeout_ms) {
#ifdef _WIN32
  fd_set rd, w; FD_ZERO(&rd); FD_ZERO(&w);
  if (wr) FD_SET(fd, &w); else FD_SET(fd, &rd);
  struct timeval tv = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
  int r = select(0, wr ? NULL : &rd, wr ? &w : NULL, NULL, &tv);
  return r > 0 ? 1 : (r == 0 ? 0 : -1);
#else
  struct pollfd p = { fd, wr ? POLLOUT : POLLIN, 0 };
  int r = poll(&p, 1, timeout_ms);
  if (r < 0) return errno == EINTR ? 0 : -1;
  if (r == 0) return 0;
  return 1;
#endif
}

static wsock_t ws_connect(const char *host, int port, int timeout_ms, char *err, size_t errsz) {
  struct addrinfo hints, *res = NULL;
  memset(&hints, 0, sizeof hints);
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  char pb[16];
  snprintf(pb, sizeof pb, "%d", port);
  if (getaddrinfo(host, pb, &hints, &res) != 0 || !res) {
    snprintf(err, errsz, "cannot resolve '%s'", host);
    return WS_INVALID;
  }
  wsock_t out = WS_INVALID;
  int lerr = 0;
  for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
    wsock_t fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (fd == WS_INVALID) { lerr = errno; continue; }
    ws_nonblock(fd, 1);
    int r = connect(fd, ai->ai_addr, ai->ai_addrlen);
    if (r != 0) {
#ifdef _WIN32
      int we = WSAGetLastError();
      if (we != WSAEWOULDBLOCK && we != WSAEINPROGRESS) { ws_close(fd); lerr = we; continue; }
#else
      if (errno != EINPROGRESS) { lerr = errno; ws_close(fd); continue; }
#endif
      int w = ws_poll1(fd, 1, timeout_ms);
      if (w <= 0) { ws_close(fd); lerr = ETIMEDOUT; continue; }
      int soerr = 0; socklen_t sl = sizeof soerr;
      getsockopt(fd, SOL_SOCKET, SO_ERROR, (char *)&soerr, &sl);
      if (soerr != 0) { ws_close(fd); lerr = soerr; continue; }
    }
    ws_nonblock(fd, 0);
    out = fd;
    break;
  }
  freeaddrinfo(res);
  if (out == WS_INVALID)
    snprintf(err, errsz, "connect to %s:%d failed: %s", host, port,
             lerr == ETIMEDOUT ? "timed out" : strerror(lerr));
  return out;
}

/* ===================== HTTP client ======================================= */

typedef struct {
  wsock_t fd;
#if defined(POR_EXT_TLS)
  int tls;
  mbedtls_ssl_context ssl;
  mbedtls_ssl_config conf;
  int ssl_inited, conf_inited;
#endif
  double deadline;
  int timeout_ms;
} HttpClient;

#if defined(POR_EXT_TLS)
static mbedtls_ctr_drbg_context g_hc_drbg;
static mbedtls_entropy_context g_hc_entropy;
static int g_hc_rng = 0;
static int hc_rng(void) {
  if (g_hc_rng) return 0;
  mbedtls_ctr_drbg_init(&g_hc_drbg);
  mbedtls_entropy_init(&g_hc_entropy);
  static const char p[] = "pooria-web-http";
  if (mbedtls_ctr_drbg_seed(&g_hc_drbg, mbedtls_entropy_func, &g_hc_entropy,
                            (const unsigned char *)p, sizeof p - 1) != 0) return -1;
  g_hc_rng = 1;
  return 0;
}
static mbedtls_x509_crt g_hc_ca;
static int g_hc_ca_state = 0;
static int hc_ca_load(char *err, size_t errsz) {
  if (g_hc_ca_state == 1) return 0;
  if (g_hc_ca_state == -1) { snprintf(err, errsz, "no CA certificate bundle found (set SSL_CERT_FILE)"); return -1; }
  mbedtls_x509_crt_init(&g_hc_ca);
  const char *envf = getenv("SSL_CERT_FILE");
  const char *envd = getenv("SSL_CERT_DIR");
  int ok = 0;
  if (envf && *envf && mbedtls_x509_crt_parse_file(&g_hc_ca, envf) == 0) ok = 1;
  if (!ok) {
    const char *sys[] = { "/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt",
                          "/etc/ssl/cert.pem", "/etc/pki/tls/cacert.pem" };
    for (size_t i = 0; i < sizeof sys / sizeof sys[0] && !ok; i++)
      if (mbedtls_x509_crt_parse_file(&g_hc_ca, sys[i]) == 0) ok = 1;
  }
  if (!ok && envd && *envd && mbedtls_x509_crt_parse_path(&g_hc_ca, envd) >= 0) ok = 1;
  if (!ok) { mbedtls_x509_crt_free(&g_hc_ca); g_hc_ca_state = -1; snprintf(err, errsz, "no CA certificate bundle found"); return -1; }
  g_hc_ca_state = 1;
  return 0;
}
static int hc_bio_send(void *ctx, const unsigned char *buf, size_t len) {
  HttpClient *c = ctx;
  int w = ws_poll1(c->fd, 1, 500);
  if (w == 0) return MBEDTLS_ERR_SSL_WANT_WRITE;
  if (w < 0) return MBEDTLS_ERR_NET_SEND_FAILED;
  int n = (int)send(c->fd, (const char *)buf, len, 0);
  if (n < 0) {
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return MBEDTLS_ERR_SSL_WANT_WRITE;
    return MBEDTLS_ERR_NET_SEND_FAILED;
  }
  return n;
}
static int hc_bio_recv(void *ctx, unsigned char *buf, size_t len) {
  HttpClient *c = ctx;
  int w = ws_poll1(c->fd, 0, 500);
  if (w == 0) return MBEDTLS_ERR_SSL_WANT_READ;
  if (w < 0) return MBEDTLS_ERR_NET_RECV_FAILED;
  int n = (int)recv(c->fd, (char *)buf, len, 0);
  if (n < 0) {
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return MBEDTLS_ERR_SSL_WANT_READ;
    return MBEDTLS_ERR_NET_RECV_FAILED;
  }
  if (n == 0) return MBEDTLS_ERR_SSL_CONN_EOF;
  return n;
}
#endif

static int hc_write(HttpClient *c, const char *data, size_t len) {
  size_t off = 0;
  while (off < len) {
    if (por_monotonic() > c->deadline) return -2;
#if defined(POR_EXT_TLS)
    if (c->tls) {
      int rc = mbedtls_ssl_write(&c->ssl, (const unsigned char *)data + off, len - off);
      if (rc > 0) { off += (size_t)rc; continue; }
      if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
      return -1;
    }
#endif
    int n = (int)send(c->fd, data + off, len - off, 0);
    if (n > 0) { off += (size_t)n; continue; }
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) continue;
    return -1;
  }
  return 0;
}

/* Returns bytes read, 0 EOF, -1 error, -2 timeout. */
static int hc_read(HttpClient *c, char *buf, int cap) {
  for (;;) {
    if (por_monotonic() > c->deadline) return -2;
#if defined(POR_EXT_TLS)
    if (c->tls) {
      int rc = mbedtls_ssl_read(&c->ssl, (unsigned char *)buf, (size_t)cap);
      if (rc > 0) return rc;
      if (rc == 0 || rc == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return 0;
      if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
      return -1;
    }
#endif
    int n = (int)recv(c->fd, buf, (size_t)cap, 0);
    if (n > 0) return n;
    if (n == 0) return 0;
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue;
    return -1;
  }
}

static void hc_close(HttpClient *c) {
#if defined(POR_EXT_TLS)
  if (c->tls) {
    if (c->ssl_inited) { mbedtls_ssl_close_notify(&c->ssl); mbedtls_ssl_free(&c->ssl); }
    if (c->conf_inited) mbedtls_ssl_config_free(&c->conf);
  }
#endif
  if (c->fd != WS_INVALID) ws_close(c->fd);
  c->fd = WS_INVALID;
}

typedef struct {
  char *name, *value;
} Hdr;

typedef struct {
  Hdr *h; int n, cap;
} Headers;

static void headers_add(Headers *hs, const char *name, int nlen, const char *value, int vlen) {
  if (hs->n == hs->cap) {
    hs->cap = hs->cap ? hs->cap * 2 : 16;
    hs->h = por_realloc(hs->h, sizeof(Hdr) * (size_t)hs->cap);
  }
  hs->h[hs->n].name = por_strndup(name, (size_t)nlen);
  hs->h[hs->n].value = por_strndup(value, (size_t)vlen);
  hs->n++;
}
static const char *headers_get(const Headers *hs, const char *name) {
  for (int i = 0; i < hs->n; i++)
    if (strcasecmp(hs->h[i].name, name) == 0) return hs->h[i].value;
  return NULL;
}
static void headers_free(Headers *hs) {
  for (int i = 0; i < hs->n; i++) { free(hs->h[i].name); free(hs->h[i].value); }
  free(hs->h);
  memset(hs, 0, sizeof *hs);
}

/* Parse "http://host[:port]/path" or https://... Returns 0 on success. */
static int parse_url(const char *url, int *tls, char *host, size_t hostsz,
                     int *port, char *path, size_t pathsz) {
  const char *p = url;
  *tls = 0;
  if (strncmp(p, "http://", 7) == 0) { p += 7; }
  else if (strncmp(p, "https://", 8) == 0) { p += 8; *tls = 1; }
  else return -1;
  const char *slash = strchr(p, '/');
  size_t hostlen = slash ? (size_t)(slash - p) : strlen(p);
  if (hostlen == 0) return -1;
  const char *colon = NULL;
  for (const char *q = p; q < p + hostlen; q++) if (*q == ':') colon = q;
  const char *hp = p;
  size_t hplen = hostlen;
  *port = *tls ? 443 : 80;
  if (colon) {
    hplen = (size_t)(colon - p);
    int pv = atoi(colon + 1);
    if (pv < 1 || pv > 65535) return -1;
    *port = pv;
  }
  if (hplen == 0 || hplen >= hostsz) return -1;
  memcpy(host, hp, hplen);
  host[hplen] = 0;
  if (slash) {
    if (strlen(slash) >= pathsz) return -1;
    snprintf(path, pathsz, "%s", slash);
  } else snprintf(path, pathsz, "/");
  return 0;
}

/* Decode a chunked body incrementally from an already-buffered reader.
 * `pending` holds bytes read past the headers; returns 0 on success and
 * fills the out buffer and outlen (heap-allocated). */
static int read_chunked(HttpClient *c, const char *pending, int pending_len,
                        char **out, int *outlen, char *err, size_t errsz,
                        long max_body) {
  Buf raw;
  buf_init(&raw);
  if (pending_len > 0) buf_write(&raw, pending, (size_t)pending_len);
  int pos = 0; /* parse offset into raw */
  Buf body;
  buf_init(&body);
  char tmp[8192];
  for (;;) {
    /* ensure a line with CRLF */
    int nl = -1;
    for (;;) {
      for (int i = pos; i + 1 < (int)raw.len; i++)
        if (raw.data[i] == '\r' && raw.data[i + 1] == '\n') { nl = i; break; }
      if (nl >= 0) break;
      int n = hc_read(c, tmp, sizeof tmp);
      if (n == -2) { snprintf(err, errsz, "timeout reading chunked body"); goto fail; }
      if (n <= 0) { snprintf(err, errsz, "connection closed in chunked body"); goto fail; }
      buf_write(&raw, tmp, (size_t)n);
      if (raw.len > (size_t)max_body * 2 + 65536) { snprintf(err, errsz, "chunked body too large"); goto fail; }
    }
    int linelen = nl - pos;
    char line[256];
    if (linelen >= (int)sizeof line) linelen = (int)sizeof line - 1;
    memcpy(line, raw.data + pos, (size_t)linelen);
    line[linelen] = 0;
    char *semi = strchr(line, ';');
    if (semi) *semi = 0;
    long clen = strtol(line, NULL, 16);
    pos = nl + 2;
    if (clen < 0 || body.len + (size_t)clen > (size_t)max_body) { snprintf(err, errsz, "chunk too large"); goto fail; }
    if (clen == 0) {
      /* trailers until empty line */
      for (;;) {
        while ((int)raw.len - pos < 2) {
          int n = hc_read(c, tmp, sizeof tmp);
          if (n == -2) { snprintf(err, errsz, "timeout reading chunk trailer"); goto fail; }
          if (n <= 0) break;
          buf_write(&raw, tmp, (size_t)n);
        }
        if ((int)raw.len - pos >= 2 && raw.data[pos] == '\r' && raw.data[pos + 1] == '\n') break;
        int i = pos;
        while (i + 1 < (int)raw.len && !(raw.data[i] == '\r' && raw.data[i + 1] == '\n')) i++;
        if (i + 1 >= (int)raw.len) break;
        pos = i + 2;
      }
      break;
    }
    while ((int)raw.len - pos < (int)clen + 2) {
      int n = hc_read(c, tmp, sizeof tmp);
      if (n == -2) { snprintf(err, errsz, "timeout reading chunk data"); goto fail; }
      if (n <= 0) { snprintf(err, errsz, "connection closed in chunk data"); goto fail; }
      buf_write(&raw, tmp, (size_t)n);
    }
    buf_write(&body, raw.data + pos, (size_t)clen);
    pos += (int)clen + 2;
  }
  buf_free(&raw);
  *outlen = (int)body.len;
  *out = body.data ? body.data : por_strdup("");
  return 0;
fail:
  buf_free(&raw);
  buf_free(&body);
  return -1;
}

/* web_http_request(method, url, headers, body, timeout_ms, verify_tls)
 * headers: Map[Text, Text] or nil; body: Text or nil.
 * Returns Map {status, status_text, headers, body, url, tls}. */
static Value n_web_http_request(VM *vm, Value *args, int argc) {
  ws_init();
  if (argc < 2) { por_throw_msg(vm, "fault", "Web.request: expected at least 2 arguments"); return val_nil(); }
  Value mv = POR_ARG_TEXT(vm, args, argc, 0, "Web.request");
  Value uv = POR_ARG_TEXT(vm, args, argc, 1, "Web.request");
  if (vm->has_error) return val_nil();
  Value hv = argc > 2 ? args[2] : val_nil();
  Value bv = argc > 3 ? args[3] : val_nil();
  int timeout_ms = 30000;
  if (argc > 4 && args[4].tag == VAL_INT) timeout_ms = (int)args[4].i;
  int verify = 1;
  if (argc > 5 && args[5].tag == VAL_BOOL) verify = args[5].b;
  if (timeout_ms <= 0) timeout_ms = 30000;
  const char *method = ((Str *)mv.o)->bytes;
  const char *url = ((Str *)uv.o)->bytes;
  int tls = 0, port = 0;
  char host[256], path[2048];
  if (parse_url(url, &tls, host, sizeof host, &port, path, sizeof path) != 0) {
    por_throw_msg(vm, "http", "Web.request: invalid url '%s' (need http:// or https://)", url);
    return val_nil();
  }
  if (tls) {
#if !defined(POR_EXT_TLS)
    por_throw_msg(vm, "http", "Web.request: https is not available in this build (POR_TLS=0)");
    return val_nil();
#else
    if (hc_rng() != 0) { por_throw_msg(vm, "tls", "Web.request: RNG unavailable"); return val_nil(); }
#endif
  }
  char err[512] = "";
  wsock_t fd = ws_connect(host, port, timeout_ms, err, sizeof err);
  if (fd == WS_INVALID) { por_throw_msg(vm, "http", "Web.request: %s", err); return val_nil(); }
  HttpClient c;
  memset(&c, 0, sizeof c);
  c.fd = fd;
  c.timeout_ms = timeout_ms;
  c.deadline = por_monotonic() + timeout_ms / 1000.0;
#if defined(POR_EXT_TLS)
  if (tls) {
    c.tls = 1;
    mbedtls_ssl_init(&c.ssl);
    c.ssl_inited = 1;
    mbedtls_ssl_config_init(&c.conf);
    c.conf_inited = 1;
    if (mbedtls_ssl_config_defaults(&c.conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
      hc_close(&c);
      por_throw_msg(vm, "tls", "Web.request: TLS config failed");
      return val_nil();
    }
    mbedtls_ssl_conf_rng(&c.conf, mbedtls_ctr_drbg_random, &g_hc_drbg);
    if (verify) {
      char ce[256] = "";
      if (hc_ca_load(ce, sizeof ce) != 0) {
        hc_close(&c);
        por_throw_msg(vm, "tls", "Web.request: %s", ce);
        return val_nil();
      }
      mbedtls_ssl_conf_ca_chain(&c.conf, &g_hc_ca, NULL);
      mbedtls_ssl_conf_authmode(&c.conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    } else {
      mbedtls_ssl_conf_authmode(&c.conf, MBEDTLS_SSL_VERIFY_NONE);
    }
    if (mbedtls_ssl_setup(&c.ssl, &c.conf) != 0) {
      hc_close(&c);
      por_throw_msg(vm, "tls", "Web.request: TLS setup failed");
      return val_nil();
    }
    mbedtls_ssl_set_hostname(&c.ssl, host);
    mbedtls_ssl_set_bio(&c.ssl, &c, hc_bio_send, hc_bio_recv, NULL);
    for (;;) {
      int rc = mbedtls_ssl_handshake(&c.ssl);
      if (rc == 0) break;
      if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
        if (por_monotonic() > c.deadline) { hc_close(&c); por_throw_msg(vm, "tls", "Web.request: TLS handshake timed out"); return val_nil(); }
        continue;
      }
      uint32_t vr = mbedtls_ssl_get_verify_result(&c.ssl);
      if (vr != 0) {
        char vb[256];
        mbedtls_x509_crt_verify_info(vb, sizeof vb, "  ", vr);
        hc_close(&c);
        por_throw_msg(vm, "tls", "Web.request: certificate verification failed for '%s': %s", host, vb);
        return val_nil();
      }
      char te[128]; mbedtls_strerror(rc, te, sizeof te);
      hc_close(&c);
      por_throw_msg(vm, "tls", "Web.request: TLS handshake failed: %s", te);
      return val_nil();
    }
  }
#endif

  /* build the request */
  Buf req;
  buf_init(&req);
  const char *bodyptr = NULL;
  int bodylen = 0;
  if (is_obj(bv, OBJ_STR)) { bodyptr = ((Str *)bv.o)->bytes; bodylen = ((Str *)bv.o)->len; }
  char hostport[300];
  if ((tls && port == 443) || (!tls && port == 80)) snprintf(hostport, sizeof hostport, "%s", host);
  else snprintf(hostport, sizeof hostport, "%s:%d", host, port);
  buf_printf(&req, "%s %s HTTP/1.1\r\nHost: %s\r\nConnection: close\r\nUser-Agent: pooria-web/1.0\r\n",
             method, path, hostport);
  int has_ct = 0, has_accept = 0, has_cl = 0;
  if (is_obj(hv, OBJ_MAP)) {
    Map *hm = (Map *)hv.o;
    for (int i = 0; i < hm->cap; i++) {
      if (hm->state[i] != 1) continue;
      Value k = hm->keys[i], v = hm->vals[i];
      if (!is_obj(k, OBJ_STR) || !is_obj(v, OBJ_STR)) continue;
      Str *ks = (Str *)k.o, *vs = (Str *)v.o;
      if (strchr(ks->bytes, '\r') || strchr(ks->bytes, '\n') || strchr(vs->bytes, '\r') || strchr(vs->bytes, '\n')) {
        buf_free(&req);
        hc_close(&c);
        por_throw_msg(vm, "fault", "Web.request: header name/value must not contain CR or LF");
        return val_nil();
      }
      if (strcasecmp(ks->bytes, "host") == 0 || strcasecmp(ks->bytes, "connection") == 0 ||
          strcasecmp(ks->bytes, "content-length") == 0) continue;
      if (strcasecmp(ks->bytes, "content-type") == 0) has_ct = 1;
      if (strcasecmp(ks->bytes, "accept") == 0) has_accept = 1;
      buf_printf(&req, "%s: %s\r\n", ks->bytes, vs->bytes);
    }
  }
  (void)has_cl;
  if (bodylen > 0) {
    if (!has_ct) buf_printf(&req, "Content-Type: text/plain\r\n");
    buf_printf(&req, "Content-Length: %d\r\n", bodylen);
  } else if (strcmp(method, "POST") == 0 || strcmp(method, "PUT") == 0 || strcmp(method, "PATCH") == 0) {
    buf_printf(&req, "Content-Length: 0\r\n");
  }
  (void)has_accept;
  buf_puts(&req, "\r\n");
  if (bodylen > 0) buf_write(&req, bodyptr, (size_t)bodylen);
  int wr = hc_write(&c, req.data, req.len);
  buf_free(&req);
  if (wr == -2) { hc_close(&c); por_throw_msg(vm, "http", "Web.request: send timed out"); return val_nil(); }
  if (wr != 0) { hc_close(&c); por_throw_msg(vm, "http", "Web.request: send failed"); return val_nil(); }

  /* read the response head */
  Buf raw;
  buf_init(&raw);
  char tmp[8192];
  int hdr_end = -1;
  while (hdr_end < 0) {
    int n = hc_read(&c, tmp, sizeof tmp);
    if (n == -2) { buf_free(&raw); hc_close(&c); por_throw_msg(vm, "http", "Web.request: response timed out"); return val_nil(); }
    if (n <= 0) { buf_free(&raw); hc_close(&c); por_throw_msg(vm, "http", "Web.request: connection closed before response"); return val_nil(); }
    buf_write(&raw, tmp, (size_t)n);
    if (raw.len > MAX_HDR_BYTES) { buf_free(&raw); hc_close(&c); por_throw_msg(vm, "http", "Web.request: response headers too large"); return val_nil(); }
    for (int i = 0; i + 3 < (int)raw.len; i++)
      if (raw.data[i] == '\r' && raw.data[i + 1] == '\n' && raw.data[i + 2] == '\r' && raw.data[i + 3] == '\n') {
        hdr_end = i + 4;
        break;
      }
  }
  /* status line */
  char *nl = strstr(raw.data, "\r\n");
  if (!nl) { buf_free(&raw); hc_close(&c); por_throw_msg(vm, "http", "Web.request: malformed status line"); return val_nil(); }
  int status = 0;
  char status_text[128] = "";
  if (sscanf(raw.data, "HTTP/%*d.%*d %d %127[^\r\n]", &status, status_text) < 1) {
    buf_free(&raw); hc_close(&c);
    por_throw_msg(vm, "http", "Web.request: malformed status line");
    return val_nil();
  }
  Headers hs;
  memset(&hs, 0, sizeof hs);
  char *hp = nl + 2;
  while (hp < raw.data + hdr_end - 2) {
    char *e = strstr(hp, "\r\n");
    if (!e || e == hp) break;
    char *colon = memchr(hp, ':', (size_t)(e - hp));
    if (colon) {
      const char *v = colon + 1;
      while (v < e && (*v == ' ' || *v == '\t')) v++;
      headers_add(&hs, hp, (int)(colon - hp), v, (int)(e - v));
    }
    hp = e + 2;
  }
  const char *te = headers_get(&hs, "transfer-encoding");
  const char *cl = headers_get(&hs, "content-length");
  char *body = NULL;
  int body_out_len = 0;
  char *pending = raw.data + hdr_end;
  int pending_len = (int)(raw.len - (size_t)hdr_end);
  if (status == 204 || status == 304 || strcmp(method, "HEAD") == 0) {
    body = por_strdup("");
    body_out_len = 0;
  } else if (te && strcasestr(te, "chunked")) {
    if (read_chunked(&c, pending, pending_len, &body, &body_out_len, err, sizeof err, 16 * 1024 * 1024) != 0) {
      headers_free(&hs); buf_free(&raw); hc_close(&c);
      por_throw_msg(vm, "http", "Web.request: %s", err);
      return val_nil();
    }
  } else if (cl) {
    long need = strtol(cl, NULL, 10);
    if (need < 0 || need > 16 * 1024 * 1024) {
      headers_free(&hs); buf_free(&raw); hc_close(&c);
      por_throw_msg(vm, "http", "Web.request: response body too large");
      return val_nil();
    }
    Buf b;
    buf_init(&b);
    if (pending_len > 0) buf_write(&b, pending, (size_t)((long)pending_len < need ? pending_len : need));
    while ((long)b.len < need) {
      int n = hc_read(&c, tmp, sizeof tmp);
      if (n == -2) { headers_free(&hs); buf_free(&raw); buf_free(&b); hc_close(&c); por_throw_msg(vm, "http", "Web.request: body timed out"); return val_nil(); }
      if (n <= 0) break;
      long take = need - (long)b.len;
      buf_write(&b, tmp, (size_t)((long)n < take ? n : take));
    }
    body = b.data ? b.data : por_strdup("");
    body_out_len = (int)b.len;
  } else {
    Buf b;
    buf_init(&b);
    if (pending_len > 0) buf_write(&b, pending, (size_t)pending_len);
    for (;;) {
      int n = hc_read(&c, tmp, sizeof tmp);
      if (n == -2) { headers_free(&hs); buf_free(&raw); buf_free(&b); hc_close(&c); por_throw_msg(vm, "http", "Web.request: body timed out"); return val_nil(); }
      if (n <= 0) break;
      buf_write(&b, tmp, (size_t)n);
      if (b.len > 16 * 1024 * 1024) { headers_free(&hs); buf_free(&raw); buf_free(&b); hc_close(&c); por_throw_msg(vm, "http", "Web.request: response body too large"); return val_nil(); }
    }
    body = b.data ? b.data : por_strdup("");
    body_out_len = (int)b.len;
  }
  hc_close(&c);

  /* build the result map */
  Map *rm = map_new(vm, 8);
  vm_push(vm, val_obj((Obj *)rm));
#define PUTSTR(key, s_, slen_) do { \
    Str *ks_ = str_new(vm, (key), (int)strlen(key)); vm_push(vm, val_obj((Obj *)ks_)); \
    Value vv_ = val_obj((Obj *)str_new(vm, (s_), (int)(slen_))); vm_push(vm, vv_); \
    do { Value _v_ = vm_pop(vm); Value _k_ = vm_pop(vm); map_set(vm, rm, _k_, _v_); } while (0); } while (0)
#define PUTVAL(key, val_) do { \
    Str *ks_ = str_new(vm, (key), (int)strlen(key)); vm_push(vm, val_obj((Obj *)ks_)); \
    Value vv_ = (val_); vm_push(vm, vv_); \
    do { Value _v_ = vm_pop(vm); Value _k_ = vm_pop(vm); map_set(vm, rm, _k_, _v_); } while (0); } while (0)
  PUTVAL("status", val_int(status));
  PUTSTR("status_text", status_text, strlen(status_text));
  {
    Map *hmap = map_new(vm, hs.n > 0 ? hs.n : 1);
    vm_push(vm, val_obj((Obj *)hmap));
    for (int i = 0; i < hs.n; i++) {
      Str *ks = str_new(vm, hs.h[i].name, (int)strlen(hs.h[i].name));
      vm_push(vm, val_obj((Obj *)ks));
      Value vv = val_obj((Obj *)str_new(vm, hs.h[i].value, (int)strlen(hs.h[i].value)));
      vm_push(vm, vv);
      do { Value _v_ = vm_pop(vm); Value _k_ = vm_pop(vm); map_set(vm, hmap, _k_, _v_); } while (0);
    }
    Value hmapv = vm_pop(vm);
    vm_push(vm, hmapv);
    Str *hk = str_new(vm, "headers", 7); vm_push(vm, val_obj((Obj *)hk));
    do { Value _k_ = vm_pop(vm); Value _v_ = vm_pop(vm); map_set(vm, rm, _k_, _v_); } while (0);
  }
  PUTSTR("body", body, body_out_len);
  PUTSTR("url", url, strlen(url));
  PUTVAL("tls", val_bool(tls));
#undef PUTSTR
#undef PUTVAL
  headers_free(&hs);
  buf_free(&raw);
  free(body);
  vm_pop(vm); /* rm */
  return val_obj((Obj *)rm);
}

/* ===================== HTTP server engine ================================ */

typedef enum {
  CONN_READING = 0,
  CONN_DISPATCHED, /* request handed to POORIA; awaiting web_respond */
  CONN_WRITING      /* response being written; awaiting flush */
} ConnState;

typedef struct {
  ConnState state;
  wsock_t fd;
  Buf in;          /* unread raw bytes */
  Buf out;         /* pending response bytes */
  size_t out_off;
  double opened;
  double last_activity;
  int keep_alive;
  int conn_id;     /* stable id exposed to POORIA as req["__conn"] */
  char *remote_host;
  int remote_port;
  /* parsed request (valid for DISPATCHED) */
  char *method;
  char *target;
  char *version;
  Headers req_headers;
  char *req_body;
  int req_body_len;
  int has_body_len;
} HttpConn;

typedef struct {
  wsock_t listen_fd;
  HttpConn *conns;
  int n_conns, cap_conns;
  long max_body;
  long max_headers;
  int header_timeout_ms;
  int idle_timeout_ms;
  int stopping;
  int port;
  char host[128];
} HttpServer;

static void buf_reset(Buf *b) { b->len = 0; if (b->data) b->data[0] = 0; }

static void conn_reset(HttpConn *c) {
  buf_free(&c->in);
  buf_free(&c->out);
  free(c->remote_host);
  free(c->method);
  free(c->target);
  free(c->version);
  free(c->req_body);
  headers_free(&c->req_headers);
  memset(c, 0, sizeof *c);
  c->fd = WS_INVALID;
}

static void server_free(void *ptr) {
  HttpServer *s = ptr;
  if (!s) return;
  for (int i = 0; i < s->n_conns; i++) {
    if (s->conns[i].fd != WS_INVALID) ws_close(s->conns[i].fd);
    conn_reset(&s->conns[i]);
  }
  free(s->conns);
  if (s->listen_fd != WS_INVALID) ws_close(s->listen_fd);
  free(s);
}

static Value n_web_server(VM *vm, Value *args, int argc) {
  ws_init();
  Value hv = POR_ARG_TEXT(vm, args, argc, 0, "Web.server");
  Value pv = POR_ARG_INT(vm, args, argc, 1, "Web.server");
  if (vm->has_error) return val_nil();
  if (pv.i < 0 || pv.i > 65535) { por_throw_msg(vm, "fault", "Web.server: port must be 0..65535"); return val_nil(); }
  const char *host = ((Str *)hv.o)->bytes;
  struct addrinfo hints, *res = NULL;
  memset(&hints, 0, sizeof hints);
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = AI_PASSIVE;
  char pb[16];
  snprintf(pb, sizeof pb, "%d", (int)pv.i);
  if (getaddrinfo(host[0] ? host : NULL, pb, &hints, &res) != 0 || !res) {
    por_throw_msg(vm, "http", "Web.server: cannot resolve '%s'", host);
    return val_nil();
  }
  wsock_t fd = WS_INVALID;
  int lerr = 0;
  for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
    wsock_t cfd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (cfd == WS_INVALID) { lerr = errno; continue; }
    int one = 1;
    setsockopt(cfd, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof one);
    if (bind(cfd, ai->ai_addr, ai->ai_addrlen) == 0 && listen(cfd, 256) == 0) { fd = cfd; break; }
    lerr = errno;
    ws_close(cfd);
  }
  freeaddrinfo(res);
  if (fd == WS_INVALID) {
    por_throw_msg(vm, "http", "Web.server: cannot listen on %s:%d: %s", host[0] ? host : "0.0.0.0", (int)pv.i, strerror(lerr));
    return val_nil();
  }
  ws_nonblock(fd, 1);
  HttpServer *s = por_calloc(1, sizeof *s);
  s->listen_fd = fd;
  s->max_body = DEFAULT_MAX_BODY;
  s->max_headers = MAX_HDR_BYTES;
  s->header_timeout_ms = DEFAULT_HEADER_TIMEOUT_MS;
  s->idle_timeout_ms = DEFAULT_IDLE_TIMEOUT_MS;
  s->port = (int)pv.i;
  snprintf(s->host, sizeof s->host, "%s", host);
  void *h = por_handle_new(SLOT_HTTP_SERVER, s);
  if (!h) { server_free(s); por_throw_msg(vm, "fault", "Web.server: too many servers"); return val_nil(); }
  if (s->port == 0) {
    struct sockaddr_storage ss; socklen_t sl = sizeof ss;
    if (getsockname(fd, (struct sockaddr *)&ss, &sl) == 0) {
      if (ss.ss_family == AF_INET) s->port = ntohs(((struct sockaddr_in *)&ss)->sin_port);
      else if (ss.ss_family == AF_INET6) s->port = ntohs(((struct sockaddr_in6 *)&ss)->sin6_port);
    }
  }
  return val_int((int64_t)(uintptr_t)h);
}

static Value n_web_server_port(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "Web.server_port");
  if (vm->has_error) return val_nil();
  HttpServer *s = (HttpServer *)por_handle_get(SLOT_HTTP_SERVER, (void *)(uintptr_t)hv.i);
  if (!s) { por_throw_msg(vm, "fault", "Web.server_port: invalid server handle"); return val_nil(); }
  return val_int(s->port);
}

static Value n_web_server_config(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "Web.server_config");
  if (vm->has_error) return val_nil();
  HttpServer *s = (HttpServer *)por_handle_get(SLOT_HTTP_SERVER, (void *)(uintptr_t)hv.i);
  if (!s) { por_throw_msg(vm, "fault", "Web.server_config: invalid server handle"); return val_nil(); }
  if (argc > 1 && args[1].tag == VAL_INT) {
    if (args[1].i < 0) { por_throw_msg(vm, "fault", "Web.server_config: max_body must be >= 0"); return val_nil(); }
    s->max_body = (long)args[1].i;
  }
  if (argc > 2 && args[2].tag == VAL_INT && args[2].i > 0) s->header_timeout_ms = (int)args[2].i;
  if (argc > 3 && args[3].tag == VAL_INT && args[3].i > 0) s->idle_timeout_ms = (int)args[3].i;
  return val_nil();
}

static Value n_web_stop(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "Web.stop");
  if (vm->has_error) return val_nil();
  HttpServer *s = (HttpServer *)por_handle_get(SLOT_HTTP_SERVER, (void *)(uintptr_t)hv.i);
  if (!s) { por_throw_msg(vm, "fault", "Web.stop: invalid server handle"); return val_nil(); }
  s->stopping = 1;
  return val_nil();
}

static Value n_web_server_close(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "Web.close");
  if (vm->has_error) return val_nil();
  HttpServer *s = (HttpServer *)por_handle_take(SLOT_HTTP_SERVER, (void *)(uintptr_t)hv.i);
  if (!s) { por_throw_msg(vm, "fault", "Web.close: invalid server handle"); return val_nil(); }
  server_free(s);
  return val_nil();
}

static const char *find_header(const Headers *hs, const char *name) {
  for (int i = 0; i < hs->n; i++)
    if (strcasecmp(hs->h[i].name, name) == 0) return hs->h[i].value;
  return NULL;
}

/* Refill a connection's input buffer from its socket. Returns 1 got data,
 * 0 EOF/error (connection should close), -1 nothing available now. */
static int conn_fill(HttpConn *c) {
  char tmp[8192];
  int n = (int)recv(c->fd, tmp, sizeof tmp, 0);
  if (n > 0) {
    buf_write(&c->in, tmp, (size_t)n);
    c->last_activity = por_monotonic();
    return 1;
  }
  if (n == 0) return 0;
  if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return -1;
  return 0;
}

/* Try to parse a complete request from c->in. Returns 1 when a request is
 * complete and parsed, 0 when more data is needed, -1 on protocol error
 * (respond 400/413/431 and close). */
static int conn_parse(HttpConn *c, long max_body, long max_headers) {
  /* header terminator */
  int hdr_end = -1;
  for (int i = 0; i + 3 < (int)c->in.len; i++) {
    if (c->in.data[i] == '\r' && c->in.data[i + 1] == '\n' &&
        c->in.data[i + 2] == '\r' && c->in.data[i + 3] == '\n') { hdr_end = i; break; }
  }
  if (hdr_end < 0) {
    if ((long)c->in.len > max_headers) return -2; /* 431 */
    return 0;
  }
  if (hdr_end > MAX_REQ_LINE * 2) return -1;
  /* request line */
  char *line_end = memchr(c->in.data, '\r', (size_t)hdr_end);
  if (!line_end) return -1;
  int linelen = (int)(line_end - c->in.data);
  if (linelen > MAX_REQ_LINE) return -1;
  char line[MAX_REQ_LINE + 1];
  memcpy(line, c->in.data, (size_t)linelen);
  line[linelen] = 0;
  char method[32], target[4096], version[16];
  if (sscanf(line, "%31s %4095s %15s", method, target, version) != 3) return -1;
  if (strcmp(version, "HTTP/1.1") != 0 && strcmp(version, "HTTP/1.0") != 0) return -1;
  /* headers */
  Headers hs;
  memset(&hs, 0, sizeof hs);
  char *p = line_end + 2;
  /* hdr_limit points AT the CR of the terminating CRLF CRLF; the last
   * header's own CR lives there, so the search range must include it. */
  char *hdr_limit = c->in.data + hdr_end + 1;
  while (p < hdr_limit) {
    char *e = memchr(p, '\r', (size_t)(hdr_limit - p));
    if (!e || e == p) break;
    char *colon = memchr(p, ':', (size_t)(e - p));
    if (colon) {
      const char *v = colon + 1;
      while (v < e && (*v == ' ' || *v == '\t')) v++;
      while (e > v && (e[-1] == ' ' || e[-1] == '\t')) e--;
      headers_add(&hs, p, (int)(colon - p), v, (int)(e - v));
    }
    p = e + 2;
  }
  const char *te = find_header(&hs, "transfer-encoding");
  const char *cl = find_header(&hs, "content-length");
  long blen = 0;
  int chunked = te && strcasestr(te, "chunked") != NULL;
  if (cl && !chunked) {
    char *endp = NULL;
    blen = strtol(cl, &endp, 10);
    if (blen < 0 || endp == cl || *endp) { headers_free(&hs); return -1; }
    if (blen > max_body) { headers_free(&hs); return -2; } /* 413 */
  }
  int body_start = hdr_end + 4;
  int avail = (int)c->in.len - body_start;
  if (!chunked) {
    if (avail < blen) return 0; /* wait for the body */
    c->method = por_strdup(method);
    c->target = por_strdup(target);
    c->version = por_strdup(version);
    c->req_headers = hs;
    c->req_body = por_alloc((size_t)blen + 1);
    if (blen > 0) memcpy(c->req_body, c->in.data + body_start, (size_t)blen);
    c->req_body[blen] = 0;
    c->req_body_len = (int)blen;
    c->has_body_len = 1;
    const char *connh = find_header(&hs, "connection");
    c->keep_alive = (strcmp(version, "HTTP/1.1") == 0) ?
                    !(connh && strcasecmp(connh, "close") == 0) :
                    (connh && strcasecmp(connh, "keep-alive") == 0);
    /* consume */
    int used = body_start + (int)blen;
    memmove(c->in.data, c->in.data + used, c->in.len - (size_t)used);
    c->in.len -= (size_t)used;
    if (c->in.data) c->in.data[c->in.len] = 0;
    return 1;
  }
  /* chunked request bodies: decode from buffered data; wait if incomplete */
  {
    int pos = body_start;
    Buf body;
    buf_init(&body);
    for (;;) {
      int nl = -1;
      for (int i = pos; i + 1 < (int)c->in.len; i++)
        if (c->in.data[i] == '\r' && c->in.data[i + 1] == '\n') { nl = i; break; }
      if (nl < 0) { buf_free(&body); headers_free(&hs); return 0; }
      char szline[128];
      int l = nl - pos;
      if (l >= (int)sizeof szline) { buf_free(&body); headers_free(&hs); return -1; }
      memcpy(szline, c->in.data + pos, (size_t)l);
      szline[l] = 0;
      char *semi = strchr(szline, ';');
      if (semi) *semi = 0;
      long clen = strtol(szline, NULL, 16);
      if (clen < 0) { buf_free(&body); headers_free(&hs); return -1; }
      pos = nl + 2;
      if (clen == 0) {
        /* skip trailers to blank line */
        while ((int)c->in.len - pos < 2) { buf_free(&body); headers_free(&hs); return 0; }
        while (!(c->in.data[pos] == '\r' && c->in.data[pos + 1] == '\n')) {
          int e = pos;
          while (e + 1 < (int)c->in.len && !(c->in.data[e] == '\r' && c->in.data[e + 1] == '\n')) e++;
          if (e + 1 >= (int)c->in.len) { buf_free(&body); headers_free(&hs); return 0; }
          pos = e + 2;
        }
        pos += 2;
        break;
      }
      if ((long)body.len + clen > max_body) { buf_free(&body); headers_free(&hs); return -2; }
      if ((int)c->in.len - pos < (int)clen + 2) { buf_free(&body); headers_free(&hs); return 0; }
      buf_write(&body, c->in.data + pos, (size_t)clen);
      pos += (int)clen + 2;
    }
    c->method = por_strdup(method);
    c->target = por_strdup(target);
    c->version = por_strdup(version);
    c->req_headers = hs;
    c->req_body = body.data ? body.data : por_strdup("");
    c->req_body_len = (int)body.len;
    c->has_body_len = 1;
    const char *connh = find_header(&hs, "connection");
    c->keep_alive = (strcmp(version, "HTTP/1.1") == 0) ?
                    !(connh && strcasecmp(connh, "close") == 0) :
                    (connh && strcasecmp(connh, "keep-alive") == 0);
    memmove(c->in.data, c->in.data + pos, c->in.len - (size_t)pos);
    c->in.len -= (size_t)pos;
    if (c->in.data) c->in.data[c->in.len] = 0;
    return 1;
  }
}

static void conn_queue_error(HttpConn *c, int status, const char *msg) {
  Buf *o = &c->out;
  const char *reason = status == 413 ? "Payload Too Large" : status == 431 ? "Request Header Fields Too Large" : "Bad Request";
  buf_printf(o, "HTTP/1.1 %d %s\r\nContent-Type: text/plain\r\nContent-Length: %d\r\nConnection: close\r\n\r\n%s",
             status, reason, (int)strlen(msg), msg);
  c->keep_alive = 0;
  c->state = CONN_WRITING;
}

/* Build the request Map for POORIA. Includes an internal field "__conn"
 * (index into the server conn array) that web_respond uses. */
static Value conn_request_map(VM *vm, HttpConn *c, int conn_index) {
  Map *m = map_new(vm, 12);
  vm_push(vm, val_obj((Obj *)m));
#define SMAP(key, val, vlen) do { \
    Str *ks_ = str_new(vm, (key), (int)strlen(key)); vm_push(vm, val_obj((Obj *)ks_)); \
    Value vv_ = val_obj((Obj *)str_new(vm, (val), (int)(vlen))); vm_push(vm, vv_); \
    do { Value _v_ = vm_pop(vm); Value _k_ = vm_pop(vm); map_set(vm, m, _k_, _v_); } while (0); } while (0)
#define VMAP(key, val) do { \
    Str *ks_ = str_new(vm, (key), (int)strlen(key)); vm_push(vm, val_obj((Obj *)ks_)); \
    Value vv_ = (val); vm_push(vm, vv_); \
    do { Value _v_ = vm_pop(vm); Value _k_ = vm_pop(vm); map_set(vm, m, _k_, _v_); } while (0); } while (0)
  SMAP("method", c->method, strlen(c->method));
  /* split target into path and query */
  const char *q = strchr(c->target, '?');
  if (q) {
    SMAP("path", c->target, (int)(q - c->target));
    SMAP("query", q + 1, strlen(q + 1));
    SMAP("target", c->target, strlen(c->target));
  } else {
    SMAP("path", c->target, strlen(c->target));
    SMAP("query", "", 0);
    SMAP("target", c->target, strlen(c->target));
  }
  /* percent-decode path in place into a fresh string */
  {
    const char *p = c->target;
    const char *pe = q ? q : c->target + strlen(c->target);
    Buf b; buf_init(&b);
    for (const char *x = p; x < pe; x++) {
      if (*x == '%' && x + 2 < pe + 1 && isxdigit((unsigned char)x[1]) && isxdigit((unsigned char)x[2])) {
        char hex[3] = { x[1], x[2], 0 };
        buf_putc(&b, (char)strtol(hex, NULL, 16));
        x += 2;
      } else buf_putc(&b, *x);
    }
    Value pv = val_obj((Obj *)str_new(vm, b.data ? b.data : "", (int)b.len));
    vm_push(vm, pv);
    Str *pk = str_new(vm, "decoded_path", 12); vm_push(vm, val_obj((Obj *)pk));
    do { Value _k_ = vm_pop(vm); Value _v_ = vm_pop(vm); map_set(vm, m, _k_, _v_); } while (0);
    buf_free(&b);
  }
  SMAP("version", c->version, strlen(c->version));
  /* headers map (lowercased names) */
  {
    Map *hm = map_new(vm, c->req_headers.n > 0 ? c->req_headers.n : 1);
    vm_push(vm, val_obj((Obj *)hm));
    for (int i = 0; i < c->req_headers.n; i++) {
      char lname[256];
      int ln = (int)strlen(c->req_headers.h[i].name);
      if (ln > 255) ln = 255;
      for (int k = 0; k < ln; k++) { char ch = c->req_headers.h[i].name[k]; lname[k] = (char)tolower((unsigned char)ch); }
      lname[ln] = 0;
      Str *ks = str_new(vm, lname, ln); vm_push(vm, val_obj((Obj *)ks));
      Value vv = val_obj((Obj *)str_new(vm, c->req_headers.h[i].value, (int)strlen(c->req_headers.h[i].value)));
      vm_push(vm, vv);
      do { Value _v_ = vm_pop(vm); Value _k_ = vm_pop(vm); map_set(vm, hm, _k_, _v_); } while (0);
    }
    Value hmv = vm_pop(vm);
    vm_push(vm, hmv);
    Str *hk = str_new(vm, "headers", 7); vm_push(vm, val_obj((Obj *)hk));
    do { Value _k_ = vm_pop(vm); Value _v_ = vm_pop(vm); map_set(vm, m, _k_, _v_); } while (0);
  }
  {
    Value bdv = val_obj((Obj *)str_new(vm, c->req_body ? c->req_body : "", c->req_body_len));
    vm_push(vm, bdv);
    Str *bk = str_new(vm, "body", 4); vm_push(vm, val_obj((Obj *)bk));
    do { Value _k_ = vm_pop(vm); Value _v_ = vm_pop(vm); map_set(vm, m, _k_, _v_); } while (0);
  }
  {
    const char *rh = c->remote_host ? c->remote_host : "";
    SMAP("remote_host", rh, strlen(rh));
    VMAP("remote_port", val_int(c->remote_port));
  }
  VMAP("__conn", val_int(conn_index));
  vm_pop(vm);
  return val_obj((Obj *)m);
#undef SMAP
#undef VMAP
}

/* ---- stable slot ids ----------------------------------------------------
 * POORIA receives indices into the server's connection array. Because dead
 * connections are compacted out, indices shift. Instead of exposing raw
 * indices we assign each connection a monotonically increasing id (conn_id)
 * that never changes while the connection lives. */
typedef struct { int conn_id; } ConnIdRef;

static int s_next_conn_id = 1;

static HttpConn *server_find_conn(HttpServer *s, int conn_id) {
  for (int i = 0; i < s->n_conns; i++)
    if (s->conns[i].fd != WS_INVALID && s->conns[i].conn_id == conn_id) return &s->conns[i];
  return NULL;
}

/* web_poll(server, timeout_ms) -> List of request Maps.
 * Advances all I/O, accepts new connections, parses complete requests and
 * returns them. POORIA responds to each with web_respond(server, req,
 * status, headers, body); req["__conn"] identifies the connection. */
static Value n_web_poll(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "Web.poll");
  if (vm->has_error) return val_nil();
  int timeout_ms = 100;
  if (argc > 1 && args[1].tag == VAL_INT) timeout_ms = (int)args[1].i;
  if (timeout_ms < 0) timeout_ms = 0;
  if (timeout_ms > 60000) timeout_ms = 60000;
  HttpServer *s = (HttpServer *)por_handle_get(SLOT_HTTP_SERVER, (void *)(uintptr_t)hv.i);
  if (!s) { por_throw_msg(vm, "fault", "Web.poll: invalid server handle"); return val_nil(); }

  List *out = list_new(vm, 8);
  vm_push(vm, val_obj((Obj *)out));
  double now = por_monotonic();

  enum { MAXPF = MAX_CONNS + 2 };
  struct pollfd pfds[MAXPF];
  int pmap[MAXPF];
  int npf = 0;
  pfds[npf].fd = s->listen_fd;
  pfds[npf].events = POLLIN;
  pfds[npf].revents = 0;
  pmap[npf] = -1;
  npf++;
  for (int i = 0; i < s->n_conns && npf < MAXPF; i++) {
    HttpConn *c = &s->conns[i];
    if (c->fd == WS_INVALID || c->state == CONN_DISPATCHED) continue;
    pfds[npf].fd = c->fd;
    pfds[npf].events = c->state == CONN_WRITING ? POLLOUT : POLLIN;
    pfds[npf].revents = 0;
    pmap[npf] = i;
    npf++;
  }
  int pr = poll(pfds, (nfds_t)npf, timeout_ms);
#ifdef _WIN32
  if (pr < 0) pr = 0; /* WSAPoll errors: errno is not set on Winsock */
#else
  if (pr < 0 && errno != EINTR) pr = 0;
#endif

  /* accept new connections */
  if (pfds[0].revents & POLLIN) {
    for (;;) {
      struct sockaddr_storage ss;
      socklen_t sl = sizeof ss;
      wsock_t cfd = accept(s->listen_fd, (struct sockaddr *)&ss, &sl);
      if (cfd == WS_INVALID) break;
      if (s->n_conns >= MAX_CONNS) { ws_close(cfd); continue; }
      if (s->n_conns == s->cap_conns) {
        int newcap = s->cap_conns ? s->cap_conns * 2 : 16;
        if (newcap > MAX_CONNS) newcap = MAX_CONNS;
        s->conns = por_realloc(s->conns, sizeof(HttpConn) * (size_t)newcap);
        s->cap_conns = newcap;
      }
      HttpConn *c = &s->conns[s->n_conns];
      memset(c, 0, sizeof *c);
      c->fd = cfd;
      c->conn_id = s_next_conn_id++;
      c->opened = c->last_activity = por_monotonic();
      ws_nonblock(cfd, 1);
      if (ss.ss_family == AF_INET) {
        struct sockaddr_in *a = (struct sockaddr_in *)&ss;
        char hb[64];
        inet_ntop(AF_INET, &a->sin_addr, hb, sizeof hb);
        c->remote_host = por_strdup(hb);
        c->remote_port = ntohs(a->sin_port);
      } else if (ss.ss_family == AF_INET6) {
        struct sockaddr_in6 *a = (struct sockaddr_in6 *)&ss;
        char hb[64];
        inet_ntop(AF_INET6, &a->sin6_addr, hb, sizeof hb);
        c->remote_host = por_strdup(hb);
        c->remote_port = ntohs(a->sin6_port);
      } else {
        c->remote_host = por_strdup("");
      }
      s->n_conns++;
    }
  }

  /* progress connections */
  now = por_monotonic();
  for (int k = 1; k < npf; k++) {
    int ci = pmap[k];
    if (ci < 0 || ci >= s->n_conns) continue;
    HttpConn *c = &s->conns[ci];
    if (c->fd == WS_INVALID || c->state == CONN_DISPATCHED) continue;
    if (c->state == CONN_WRITING) {
      int sent = (int)send(c->fd, c->out.data + c->out_off, c->out.len - c->out_off, 0);
      if (sent > 0) {
        c->out_off += (size_t)sent;
        c->last_activity = now;
        if (c->out_off < c->out.len) continue;
        if (!c->keep_alive) {
          ws_close(c->fd);
          c->fd = WS_INVALID;
          continue;
        }
        /* keep-alive: reset request state, parse any pipelined request */
        buf_free(&c->out);
        free(c->method); c->method = NULL;
        free(c->target); c->target = NULL;
        free(c->version); c->version = NULL;
        free(c->req_body); c->req_body = NULL;
        headers_free(&c->req_headers);
        c->req_body_len = 0;
        c->out_off = 0;
        c->state = CONN_READING;
      } else if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
        continue;
      } else {
        ws_close(c->fd);
        c->fd = WS_INVALID;
        continue;
      }
    }
    if (c->state != CONN_READING) continue;
    if (pfds[k].revents & (POLLIN | POLLHUP | POLLERR)) {
      int fr = conn_fill(c);
      if (fr == 0 && c->in.len == 0) { ws_close(c->fd); c->fd = WS_INVALID; continue; }
    }
    for (;;) {
      int prc = conn_parse(c, s->max_body, s->max_headers);
      if (prc == 0) break;
      if (prc < 0) {
        conn_queue_error(c, prc == -2 ? 413 : 400, prc == -2 ? "request body too large" : "malformed request");
        break;
      }
      c->state = CONN_DISPATCHED;
      Value reqm = conn_request_map(vm, c, c->conn_id);
      if (vm->has_error) { vm_pop(vm); return val_nil(); }
      vm_push(vm, reqm);
      Value rv = vm_pop(vm);
      list_push_value(vm, out, rv);
      break;
    }
  }

  /* timeouts, then remove closed connections (swapping with the last) */
  now = por_monotonic();
  for (int i = 0; i < s->n_conns; ) {
    HttpConn *c = &s->conns[i];
    if (c->fd != WS_INVALID && c->state == CONN_READING) {
      double age = now - c->opened;
      double idle = now - c->last_activity;
      if (c->in.len == 0 && idle > s->idle_timeout_ms / 1000.0) { ws_close(c->fd); c->fd = WS_INVALID; }
      else if (c->in.len > 0 && age > s->header_timeout_ms / 1000.0) { ws_close(c->fd); c->fd = WS_INVALID; }
    }
    if (c->fd == WS_INVALID) {
      conn_reset(c);
      s->n_conns--;
      if (i != s->n_conns) { s->conns[i] = s->conns[s->n_conns]; memset(&s->conns[s->n_conns], 0, sizeof(HttpConn)); s->conns[s->n_conns].fd = WS_INVALID; }
      continue;
    }
    i++;
  }

  /* compact the connection array: after removal, entries past n_conns are
   * dead; swap-removal above preserved all live entries because fresh
   * entries are set to fd = WS_INVALID only by conn_reset. */
  vm_pop(vm);
  return val_obj((Obj *)out);
}

static const char *http_reason(int status);
static void build_response(HttpConn *c, int status, const char *status_text,
                           Value hdrs, const char *body, int body_len);

/* web_respond(server, conn_id, status, headers, body) -> Bool
 * conn_id is req["__conn"]. Returns true when the connection was found
 * and the response queued; false if the peer already disconnected. */
static Value n_web_respond(VM *vm, Value *args, int argc) {
  Value sv = POR_ARG_INT(vm, args, argc, 0, "Web.respond");
  Value cv = POR_ARG_INT(vm, args, argc, 1, "Web.respond");
  Value stv = POR_ARG_INT(vm, args, argc, 2, "Web.respond");
  if (vm->has_error) return val_nil();
  Value hdrs = argc > 3 ? args[3] : val_nil();
  Value body = argc > 4 ? args[4] : val_nil();
  HttpServer *s = (HttpServer *)por_handle_get(SLOT_HTTP_SERVER, (void *)(uintptr_t)sv.i);
  if (!s) { por_throw_msg(vm, "fault", "Web.respond: invalid server handle"); return val_nil(); }
  if (stv.i < 100 || stv.i > 599) { por_throw_msg(vm, "fault", "Web.respond: status must be 100..599"); return val_nil(); }
  HttpConn *c = server_find_conn(s, (int)cv.i);
  if (!c || c->state != CONN_DISPATCHED) return val_bool(0);
  const char *bodyptr = "";
  int bodylen = 0;
  if (is_obj(body, OBJ_STR)) { bodyptr = ((Str *)body.o)->bytes; bodylen = ((Str *)body.o)->len; }
  const char *reason = http_reason((int)stv.i);
  build_response(c, (int)stv.i, reason, hdrs, bodyptr, bodylen);
  /* try an immediate non-blocking write so simple responses need no poll */
  int sent = (int)send(c->fd, c->out.data + c->out_off, c->out.len - c->out_off, 0);
  if (sent > 0) {
    c->out_off += (size_t)sent;
    c->last_activity = por_monotonic();
    if (c->out_off >= c->out.len) {
      if (!c->keep_alive) { ws_close(c->fd); c->fd = WS_INVALID; }
      else {
        buf_free(&c->out);
        free(c->method); c->method = NULL;
        free(c->target); c->target = NULL;
        free(c->version); c->version = NULL;
        free(c->req_body); c->req_body = NULL;
        headers_free(&c->req_headers);
        c->req_body_len = 0;
        c->out_off = 0;
        c->state = CONN_READING;
      }
    }
  }
  return val_bool(1);
}

/* web_respond_raw(server, conn_id, bytes) -> Bool — write preformatted
 * HTTP response bytes (used by streaming helpers). */
static Value n_web_respond_raw(VM *vm, Value *args, int argc) {
  Value sv = POR_ARG_INT(vm, args, argc, 0, "Web.respond_raw");
  Value cv = POR_ARG_INT(vm, args, argc, 1, "Web.respond_raw");
  Value bv = POR_ARG_TEXT(vm, args, argc, 2, "Web.respond_raw");
  if (vm->has_error) return val_nil();
  HttpServer *s = (HttpServer *)por_handle_get(SLOT_HTTP_SERVER, (void *)(uintptr_t)sv.i);
  if (!s) { por_throw_msg(vm, "fault", "Web.respond_raw: invalid server handle"); return val_nil(); }
  HttpConn *c = server_find_conn(s, (int)cv.i);
  if (!c || c->state != CONN_DISPATCHED) return val_bool(0);
  buf_reset(&c->out);
  buf_write(&c->out, ((Str *)bv.o)->bytes, (size_t)((Str *)bv.o)->len);
  c->state = CONN_WRITING;
  return val_bool(1);
}

static void build_response(HttpConn *c, int status, const char *status_text,
                           Value hdrs, const char *body, int body_len) {
  buf_reset(&c->out);
  c->out_off = 0;
  buf_printf(&c->out, "HTTP/1.1 %d %s\r\n", status, status_text);
  int has_ct = 0, has_conn = 0;
  Map *hm = is_obj(hdrs, OBJ_MAP) ? (Map *)hdrs.o : NULL;
  if (hm) {
    for (int i = 0; i < hm->cap; i++) {
      if (hm->state[i] != 1) continue;
      Value k = hm->keys[i], v = hm->vals[i];
      if (!is_obj(k, OBJ_STR) || !is_obj(v, OBJ_STR)) continue;
      Str *ks = (Str *)k.o, *vs = (Str *)v.o;
      if (strcasecmp(ks->bytes, "content-length") == 0) continue;
      if (strchr(ks->bytes, '\r') || strchr(ks->bytes, '\n') ||
          strchr(vs->bytes, '\r') || strchr(vs->bytes, '\n')) continue;
      if (strcasecmp(ks->bytes, "content-type") == 0) has_ct = 1;
      if (strcasecmp(ks->bytes, "connection") == 0) has_conn = 1;
      buf_printf(&c->out, "%s: %s\r\n", ks->bytes, vs->bytes);
    }
  }
  if (!has_ct) buf_puts(&c->out, "Content-Type: text/plain; charset=utf-8\r\n");
  if (!has_conn) buf_printf(&c->out, "Connection: %s\r\n", c->keep_alive ? "keep-alive" : "close");
  buf_printf(&c->out, "Content-Length: %d\r\n\r\n", body_len);
  if (body_len > 0) buf_write(&c->out, body, (size_t)body_len);
  c->state = CONN_WRITING;
}


static const char *http_reason(int status) {
  switch (status) {
    case 100: return "Continue";
    case 101: return "Switching Protocols";
    case 200: return "OK";
    case 201: return "Created";
    case 202: return "Accepted";
    case 204: return "No Content";
    case 206: return "Partial Content";
    case 301: return "Moved Permanently";
    case 302: return "Found";
    case 303: return "See Other";
    case 304: return "Not Modified";
    case 307: return "Temporary Redirect";
    case 308: return "Permanent Redirect";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 408: return "Request Timeout";
    case 409: return "Conflict";
    case 410: return "Gone";
    case 413: return "Payload Too Large";
    case 415: return "Unsupported Media Type";
    case 422: return "Unprocessable Entity";
    case 429: return "Too Many Requests";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 502: return "Bad Gateway";
    case 503: return "Service Unavailable";
    case 504: return "Gateway Timeout";
    default: return "Status";
  }
}

static Value n_web_reason(VM *vm, Value *args, int argc) {
  Value sv = POR_ARG_INT(vm, args, argc, 0, "Web.reason");
  if (vm->has_error) return val_nil();
  const char *r = http_reason((int)sv.i);
  return val_obj((Obj *)str_new(vm, r, (int)strlen(r)));
}

int por_ext_web_register(int abi) {
  if (abi != POR_EXT_ABI) return -1;
  int rc = 0;
  rc |= por_register("web_http_request", n_web_http_request, -1);
  rc |= por_register("web_server", n_web_server, -1);
  rc |= por_register("web_server_port", n_web_server_port, 1);
  rc |= por_register("web_server_config", n_web_server_config, -1);
  rc |= por_register("web_server_close", n_web_server_close, 1);
  rc |= por_register("web_stop", n_web_stop, 1);
  rc |= por_register("web_poll", n_web_poll, -1);
  rc |= por_register("web_respond", n_web_respond, -1);
  rc |= por_register("web_respond_raw", n_web_respond_raw, 3);
  rc |= por_register("web_reason", n_web_reason, 1);
  por_handle_set_closer(SLOT_HTTP_SERVER, server_free);
  return rc == 0 ? 0 : -1;
}
