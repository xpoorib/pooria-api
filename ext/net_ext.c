#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
/* POORIA Network native extension — TCP, UDP, DNS and TLS sockets.
 *
 * Sockets are opaque handles (slot SLOT_NET_SOCK): stale handles raise a
 * catchable "fault" error; open sockets are closed by the runtime's
 * shutdown hook if the program forgets. All blocking operations take a
 * timeout (ms); a timeout is reported as a value ("timeout"), never as a
 * hang and never as a silent failure:
 *
 *   net_recv(...)  -> Map { kind: "data"|"eof"|"timeout", data: Text }
 *   net_accept(...)-> Int handle, or nil on timeout
 *
 * TLS is Mbed TLS 3.6.2 (vendor/mbedtls). Certificate verification is ON
 * by default and requires a CA bundle: SSL_CERT_FILE / SSL_CERT_DIR or
 * the system bundle paths (/etc/ssl/certs/ca-certificates.crt,
 * /etc/pki/tls/certs/ca-bundle.crt, /etc/ssl/cert.pem). When no bundle
 * is found, verified TLS fails with a clear "tls" error; an explicit
 * verify=0 (documented as insecure) skips verification.
 *
 * Errors: "net" for socket/system failures, "tls" for TLS handshake or
 * verification failures, "fault" for bad handles/arguments, "dns" for
 * resolution failures.
 */
#include "pooria.h"
#include "../src/common.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET por_sock_t;
#define POR_INVALID_SOCK INVALID_SOCKET
#define por_closesock closesocket
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>
typedef int por_sock_t;
#define POR_INVALID_SOCK (-1)
#define por_closesock close
#endif

#if defined(POR_EXT_TLS)
#include "mbedtls/build_info.h"
#include "mbedtls/ssl.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/error.h"
#include "mbedtls/pk.h"
#endif

#define SLOT_NET_SOCK 30

typedef struct {
  por_sock_t fd;
  int udp;
  int listener;
#if defined(POR_EXT_TLS)
  int tls;
  mbedtls_ssl_context ssl;
  mbedtls_ssl_config conf;
  mbedtls_x509_crt ca;
  mbedtls_x509_crt cert;
  mbedtls_pk_context pkey;
  int ssl_inited, conf_inited, ca_inited, cert_inited, pkey_inited;
  char *sni_host;
  char *cert_pem;   /* server listener: PEM kept for accepted connections */
  char *key_pem;
  int tls_mode;     /* 1 = client, 2 = server */
#endif
  int timeout_ms;
} Sock;

static int g_net_inited = 0;

static void net_platform_init(void) {
  if (g_net_inited) return;
#ifdef _WIN32
  WSADATA wsa;
  WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
  g_net_inited = 1;
}

static Sock *sock_from_handle(VM *vm, Value hv, const char *fn) {
  Sock *s = (Sock *)por_handle_get(SLOT_NET_SOCK, (void *)(uintptr_t)hv.i);
  if (!s) por_throw_msg(vm, "fault", "%s: invalid or closed socket handle", fn);
  return s;
}

static void sock_close_inner(Sock *s) {
  if (!s) return;
#if defined(POR_EXT_TLS)
  if (s->tls) {
    if (s->ssl_inited) { mbedtls_ssl_close_notify(&s->ssl); mbedtls_ssl_free(&s->ssl); }
  }
  if (s->conf_inited) mbedtls_ssl_config_free(&s->conf);
  if (s->ca_inited) mbedtls_x509_crt_free(&s->ca);
  if (s->cert_inited) mbedtls_x509_crt_free(&s->cert);
  if (s->pkey_inited) mbedtls_pk_free(&s->pkey);
  free(s->sni_host);
  s->sni_host = NULL;
  free(s->cert_pem);
  free(s->key_pem);
  s->cert_pem = NULL;
  s->key_pem = NULL;
#endif
  if (s->fd != POR_INVALID_SOCK) por_closesock(s->fd);
  s->fd = POR_INVALID_SOCK;
}

static void free_sock(void *ptr) {
  Sock *s = ptr;
  if (!s) return;
  sock_close_inner(s);
  free(s);
}

/* ---- socket helpers ------------------------------------------------------ */

static int set_nonblocking(por_sock_t fd, int on) {
#ifdef _WIN32
  u_long mode = on ? 1 : 0;
  return ioctlsocket(fd, FIONBIO, &mode) == 0 ? 0 : -1;
#else
  int flags = fcntl(fd, F_GETFL, 0);
  if (flags < 0) return -1;
  if (on) flags |= O_NONBLOCK; else flags &= ~O_NONBLOCK;
  return fcntl(fd, F_SETFL, flags);
#endif
}

/* Wait for fd readiness. Returns 1 ready, 0 timeout, -1 error. */
static int wait_fd(por_sock_t fd, int write_ev, int timeout_ms) {
  if (timeout_ms < 0) timeout_ms = 0;
#ifdef _WIN32
  fd_set rd, wr;
  FD_ZERO(&rd); FD_ZERO(&wr);
  if (write_ev) FD_SET(fd, &wr); else FD_SET(fd, &rd);
  struct timeval tv;
  tv.tv_sec = timeout_ms / 1000;
  tv.tv_usec = (timeout_ms % 1000) * 1000;
  int r = select(0, write_ev ? NULL : &rd, write_ev ? &wr : NULL, NULL, &tv);
  return r > 0 ? 1 : (r == 0 ? 0 : -1);
#else
  struct pollfd p;
  p.fd = fd;
  p.events = write_ev ? POLLOUT : POLLIN;
  p.revents = 0;
  int r = poll(&p, 1, timeout_ms);
  if (r < 0) return errno == EINTR ? 0 : -1;
  if (r == 0) return 0;
  return 1;
#endif
}

/* Blocking-with-timeout connect on an already non-blocking socket. */
static int connect_timeout(por_sock_t fd, const struct sockaddr *sa, socklen_t salen, int timeout_ms) {
  int r = connect(fd, sa, salen);
  if (r == 0) return 0;
#ifdef _WIN32
  int err = WSAGetLastError();
  if (err != WSAEWOULDBLOCK && err != WSAEINPROGRESS) return -1;
#else
  if (errno != EINPROGRESS) return -1;
#endif
  int w = wait_fd(fd, 1, timeout_ms);
  if (w <= 0) return -2; /* timeout */
  int soerr = 0;
  socklen_t len = sizeof soerr;
  if (getsockopt(fd, SOL_SOCKET, SO_ERROR, (char *)&soerr, &len) != 0) return -1;
  if (soerr != 0) {
#ifdef _WIN32
    WSASetLastError(soerr);
#else
    errno = soerr;
#endif
    return -1;
  }
  return 0;
}

/* Resolve host+port to a connected socket (tries each address). */
static por_sock_t tcp_connect_inner(const char *host, int port, int timeout_ms,
                                    char *err, size_t errsz) {
  struct addrinfo hints, *res = NULL;
  memset(&hints, 0, sizeof hints);
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  char portbuf[16];
  snprintf(portbuf, sizeof portbuf, "%d", port);
  int rc = getaddrinfo(host, portbuf, &hints, &res);
  if (rc != 0 || !res) {
    snprintf(err, errsz, "cannot resolve '%s'", host);
    return POR_INVALID_SOCK;
  }
  por_sock_t out = POR_INVALID_SOCK;
  int last_errno = 0;
  for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
    por_sock_t fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (fd == POR_INVALID_SOCK) { last_errno = errno; continue; }
    set_nonblocking(fd, 1);
    int c = connect_timeout(fd, ai->ai_addr, ai->ai_addrlen, timeout_ms);
    if (c == 0) { out = fd; break; }
    if (c == -2) last_errno = ETIMEDOUT; else last_errno = errno;
    por_closesock(fd);
  }
  freeaddrinfo(res);
  if (out == POR_INVALID_SOCK) {
    snprintf(err, errsz, "connect to %s:%d failed: %s", host, port,
             last_errno == ETIMEDOUT ? "timed out" : strerror(last_errno));
    return POR_INVALID_SOCK;
  }
  set_nonblocking(out, 0);
  return out;
}

/* ---- TCP natives ---------------------------------------------------------- */

static Value n_net_tcp_connect(VM *vm, Value *args, int argc) {
  net_platform_init();
  Value hv = POR_ARG_TEXT(vm, args, argc, 0, "Network.tcp_connect");
  Value pv = POR_ARG_INT(vm, args, argc, 1, "Network.tcp_connect");
  if (vm->has_error) return val_nil();
  int timeout_ms = 10000;
  if (argc > 2) {
    if (args[2].tag != VAL_INT) { por_throw_msg(vm, "fault", "Network.tcp_connect: timeout must be Int"); return val_nil(); }
    timeout_ms = (int)args[2].i;
  }
  if (pv.i < 1 || pv.i > 65535) { por_throw_msg(vm, "fault", "Network.tcp_connect: port must be 1..65535"); return val_nil(); }
  char err[512] = "";
  por_sock_t fd = tcp_connect_inner(((Str *)hv.o)->bytes, (int)pv.i, timeout_ms, err, sizeof err);
  if (fd == POR_INVALID_SOCK) { por_throw_msg(vm, "net", "Network.tcp_connect: %s", err); return val_nil(); }
  int one = 1;
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);
  Sock *s = por_calloc(1, sizeof *s);
  s->fd = fd;
  s->timeout_ms = timeout_ms;
  void *h = por_handle_new(SLOT_NET_SOCK, s);
  if (!h) { free_sock(s); por_throw_msg(vm, "fault", "Network.tcp_connect: too many sockets"); return val_nil(); }
  return val_int((int64_t)(uintptr_t)h);
}

static Value n_net_tcp_listen(VM *vm, Value *args, int argc) {
  net_platform_init();
  Value hv = POR_ARG_TEXT(vm, args, argc, 0, "Network.tcp_listen");
  Value pv = POR_ARG_INT(vm, args, argc, 1, "Network.tcp_listen");
  if (vm->has_error) return val_nil();
  int backlog = 128;
  if (argc > 2 && args[2].tag == VAL_INT) backlog = (int)args[2].i;
  if (pv.i < 0 || pv.i > 65535) { por_throw_msg(vm, "fault", "Network.tcp_listen: port must be 0..65535"); return val_nil(); }
  const char *host = ((Str *)hv.o)->bytes;
  struct addrinfo hints, *res = NULL;
  memset(&hints, 0, sizeof hints);
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = AI_PASSIVE;
  char portbuf[16];
  snprintf(portbuf, sizeof portbuf, "%d", (int)pv.i);
  int rc = getaddrinfo(host[0] ? host : NULL, portbuf, &hints, &res);
  if (rc != 0 || !res) { por_throw_msg(vm, "net", "Network.tcp_listen: cannot resolve '%s'", host); return val_nil(); }
  por_sock_t fd = POR_INVALID_SOCK;
  int last_errno = 0;
  for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
    por_sock_t cfd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (cfd == POR_INVALID_SOCK) { last_errno = errno; continue; }
    int one = 1;
    setsockopt(cfd, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof one);
    if (bind(cfd, ai->ai_addr, ai->ai_addrlen) == 0 && listen(cfd, backlog) == 0) { fd = cfd; break; }
    last_errno = errno;
    por_closesock(cfd);
  }
  freeaddrinfo(res);
  if (fd == POR_INVALID_SOCK) {
    por_throw_msg(vm, "net", "Network.tcp_listen: cannot listen on %s:%d: %s",
                  host[0] ? host : "0.0.0.0", (int)pv.i, strerror(last_errno));
    return val_nil();
  }
  Sock *s = por_calloc(1, sizeof *s);
  s->fd = fd;
  s->listener = 1;
  s->timeout_ms = 0;
  void *h = por_handle_new(SLOT_NET_SOCK, s);
  if (!h) { free_sock(s); por_throw_msg(vm, "fault", "Network.tcp_listen: too many sockets"); return val_nil(); }
  return val_int((int64_t)(uintptr_t)h);
}

static Value n_net_accept(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "Network.accept");
  if (vm->has_error) return val_nil();
  int timeout_ms = 0;
  if (argc > 1) {
    if (args[1].tag != VAL_INT) { por_throw_msg(vm, "fault", "Network.accept: timeout must be Int"); return val_nil(); }
    timeout_ms = (int)args[1].i;
  }
  Sock *s = sock_from_handle(vm, hv, "Network.accept");
  if (!s) return val_nil();
  if (!s->listener) { por_throw_msg(vm, "fault", "Network.accept: handle is not a listening socket"); return val_nil(); }
  int w = wait_fd(s->fd, 0, timeout_ms);
  if (w == 0) return val_nil(); /* timeout */
  if (w < 0) { por_throw_msg(vm, "net", "Network.accept: %s", strerror(errno)); return val_nil(); }
  por_sock_t cfd = accept(s->fd, NULL, NULL);
  if (cfd == POR_INVALID_SOCK) { por_throw_msg(vm, "net", "Network.accept: %s", strerror(errno)); return val_nil(); }
  int one = 1;
  setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);
  Sock *c = por_calloc(1, sizeof *c);
  c->fd = cfd;
  c->timeout_ms = 30000;
  void *ch = por_handle_new(SLOT_NET_SOCK, c);
  if (!ch) { free_sock(c); por_throw_msg(vm, "fault", "Network.accept: too many sockets"); return val_nil(); }
  return val_int((int64_t)(uintptr_t)ch);
}

static Value n_net_send(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "Network.send");
  Value dv = POR_ARG_TEXT(vm, args, argc, 1, "Network.send");
  if (vm->has_error) return val_nil();
  Sock *s = sock_from_handle(vm, hv, "Network.send");
  if (!s) return val_nil();
  Str *d = (Str *)dv.o;
#if defined(POR_EXT_TLS)
  if (s->tls) {
    size_t off = 0;
    int timeout = s->timeout_ms > 0 ? s->timeout_ms : 30000;
    double deadline = por_monotonic() + timeout / 1000.0;
    while (off < (size_t)d->len) {
      int rc = mbedtls_ssl_write(&s->ssl, (const unsigned char *)d->bytes + off, (size_t)d->len - off);
      if (rc > 0) { off += (size_t)rc; continue; }
      if (rc == MBEDTLS_ERR_SSL_WANT_WRITE || rc == MBEDTLS_ERR_SSL_WANT_READ) {
        if (por_monotonic() > deadline) { por_throw_msg(vm, "net", "Network.send: timed out"); return val_nil(); }
        wait_fd(s->fd, rc == MBEDTLS_ERR_SSL_WANT_WRITE, 100);
        continue;
      }
      char e[128];
      mbedtls_strerror(rc, e, sizeof e);
      por_throw_msg(vm, "tls", "Network.send: %s", e);
      return val_nil();
    }
    return val_int((int64_t)off);
  }
#endif
  size_t off = 0;
  double deadline = por_monotonic() + (s->timeout_ms > 0 ? s->timeout_ms : 30000) / 1000.0;
  while (off < (size_t)d->len) {
    int n = (int)send(s->fd, d->bytes + off, (size_t)((int)d->len - (int)off), 0);
    if (n > 0) { off += (size_t)n; continue; }
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
      if (por_monotonic() > deadline) { por_throw_msg(vm, "net", "Network.send: timed out"); return val_nil(); }
      wait_fd(s->fd, 1, 100);
      continue;
    }
    por_throw_msg(vm, "net", "Network.send: %s", strerror(errno));
    return val_nil();
  }
  return val_int((int64_t)off);
}

static Value recv_map(VM *vm, const char *kind, const char *data, int len) {
  Map *m = map_new(vm, 4);
  vm_push(vm, val_obj((Obj *)m));
  Str *k1 = str_new(vm, "kind", 4); vm_push(vm, val_obj((Obj *)k1));
  map_set(vm, m, vm_pop(vm), val_obj((Obj *)str_new(vm, kind, (int)strlen(kind))));
  Str *k2 = str_new(vm, "data", 4); vm_push(vm, val_obj((Obj *)k2));
  map_set(vm, m, vm_pop(vm), val_obj((Obj *)str_new(vm, data ? data : "", data ? len : 0)));
  vm_pop(vm);
  return val_obj((Obj *)m);
}

/* net_recv(handle, max_bytes, timeout_ms) -> {kind, data}
 * kind: "data" | "eof" | "timeout" */
static Value n_net_recv(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "Network.recv");
  if (vm->has_error) return val_nil();
  int maxb = 65536;
  if (argc > 1 && args[1].tag == VAL_INT) {
    if (args[1].i < 1 || args[1].i > 16 * 1024 * 1024) {
      por_throw_msg(vm, "fault", "Network.recv: max_bytes must be 1..16777216");
      return val_nil();
    }
    maxb = (int)args[1].i;
  }
  int timeout_ms = 30000;
  if (argc > 2 && args[2].tag == VAL_INT) timeout_ms = (int)args[2].i;
  Sock *s = sock_from_handle(vm, hv, "Network.recv");
  if (!s) return val_nil();
  char *buf = por_alloc((size_t)maxb + 1);
  double deadline = por_monotonic() + timeout_ms / 1000.0;
#if defined(POR_EXT_TLS)
  if (s->tls) {
    for (;;) {
      int rc = mbedtls_ssl_read(&s->ssl, (unsigned char *)buf, (size_t)maxb);
      if (rc > 0) {
        Value r = recv_map(vm, "data", buf, rc);
        free(buf);
        return r;
      }
      if (rc == 0 || rc == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) {
        Value r = recv_map(vm, "eof", "", 0);
        free(buf);
        return r;
      }
      if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
        if (por_monotonic() > deadline) {
          Value r = recv_map(vm, "timeout", "", 0);
          free(buf);
          return r;
        }
        wait_fd(s->fd, rc == MBEDTLS_ERR_SSL_WANT_WRITE, 100);
        continue;
      }
      char e[128];
      mbedtls_strerror(rc, e, sizeof e);
      free(buf);
      por_throw_msg(vm, "tls", "Network.recv: %s", e);
      return val_nil();
    }
  }
#endif
  for (;;) {
    int n = (int)recv(s->fd, buf, (size_t)maxb, 0);
    if (n > 0) {
      Value r = recv_map(vm, "data", buf, n);
      free(buf);
      return r;
    }
    if (n == 0) {
      Value r = recv_map(vm, "eof", "", 0);
      free(buf);
      return r;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
      if (por_monotonic() > deadline) {
        Value r = recv_map(vm, "timeout", "", 0);
        free(buf);
        return r;
      }
      wait_fd(s->fd, 0, 100);
      continue;
    }
    free(buf);
    por_throw_msg(vm, "net", "Network.recv: %s", strerror(errno));
    return val_nil();
  }
}

static Value n_net_close(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "Network.close");
  if (vm->has_error) return val_nil();
  Sock *s = (Sock *)por_handle_take(SLOT_NET_SOCK, (void *)(uintptr_t)hv.i);
  if (!s) { por_throw_msg(vm, "fault", "Network.close: invalid or closed socket handle"); return val_nil(); }
  free_sock(s);
  return val_nil();
}

static Value n_net_set_timeout(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "Network.set_timeout");
  Value tv = POR_ARG_INT(vm, args, argc, 1, "Network.set_timeout");
  if (vm->has_error) return val_nil();
  Sock *s = sock_from_handle(vm, hv, "Network.set_timeout");
  if (!s) return val_nil();
  if (tv.i < 0) { por_throw_msg(vm, "fault", "Network.set_timeout: timeout must be >= 0"); return val_nil(); }
  s->timeout_ms = (int)tv.i;
  return val_nil();
}

static Value addr_map(VM *vm, Sock *s, int peer) {
  struct sockaddr_storage ss;
  socklen_t len = sizeof ss;
  int rc = peer ? getpeername(s->fd, (struct sockaddr *)&ss, &len) : getsockname(s->fd, (struct sockaddr *)&ss, &len);
  char host[128] = "";
  int port = 0;
  if (rc == 0) {
    if (ss.ss_family == AF_INET) {
      struct sockaddr_in *a = (struct sockaddr_in *)&ss;
      inet_ntop(AF_INET, &a->sin_addr, host, sizeof host);
      port = ntohs(a->sin_port);
    } else if (ss.ss_family == AF_INET6) {
      struct sockaddr_in6 *a = (struct sockaddr_in6 *)&ss;
      inet_ntop(AF_INET6, &a->sin6_addr, host, sizeof host);
      port = ntohs(a->sin6_port);
    }
  }
  Map *m = map_new(vm, 4);
  vm_push(vm, val_obj((Obj *)m));
  Str *k1 = str_new(vm, "host", 4); vm_push(vm, val_obj((Obj *)k1));
  map_set(vm, m, vm_pop(vm), val_obj((Obj *)str_new(vm, host, (int)strlen(host))));
  Str *k2 = str_new(vm, "port", 4); vm_push(vm, val_obj((Obj *)k2));
  map_set(vm, m, vm_pop(vm), val_int(port));
  vm_pop(vm);
  return val_obj((Obj *)m);
}

static Value n_net_peer_addr(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "Network.peer_addr");
  if (vm->has_error) return val_nil();
  Sock *s = sock_from_handle(vm, hv, "Network.peer_addr");
  if (!s) return val_nil();
  return addr_map(vm, s, 1);
}
static Value n_net_local_addr(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "Network.local_addr");
  if (vm->has_error) return val_nil();
  Sock *s = sock_from_handle(vm, hv, "Network.local_addr");
  if (!s) return val_nil();
  return addr_map(vm, s, 0);
}

/* ---- UDP ------------------------------------------------------------------ */

static Value n_net_udp_bind(VM *vm, Value *args, int argc) {
  net_platform_init();
  Value hv = POR_ARG_TEXT(vm, args, argc, 0, "Network.udp_bind");
  Value pv = POR_ARG_INT(vm, args, argc, 1, "Network.udp_bind");
  if (vm->has_error) return val_nil();
  if (pv.i < 0 || pv.i > 65535) { por_throw_msg(vm, "fault", "Network.udp_bind: port must be 0..65535"); return val_nil(); }
  struct addrinfo hints, *res = NULL;
  memset(&hints, 0, sizeof hints);
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_DGRAM;
  hints.ai_flags = AI_PASSIVE;
  char portbuf[16];
  snprintf(portbuf, sizeof portbuf, "%d", (int)pv.i);
  const char *host = ((Str *)hv.o)->bytes;
  if (getaddrinfo(host[0] ? host : NULL, portbuf, &hints, &res) != 0 || !res) {
    por_throw_msg(vm, "net", "Network.udp_bind: cannot resolve '%s'", host);
    return val_nil();
  }
  por_sock_t fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
  if (fd == POR_INVALID_SOCK || bind(fd, res->ai_addr, res->ai_addrlen) != 0) {
    int e = errno;
    freeaddrinfo(res);
    if (fd != POR_INVALID_SOCK) por_closesock(fd);
    por_throw_msg(vm, "net", "Network.udp_bind: %s", strerror(e));
    return val_nil();
  }
  freeaddrinfo(res);
  set_nonblocking(fd, 1);
  Sock *s = por_calloc(1, sizeof *s);
  s->fd = fd;
  s->udp = 1;
  s->timeout_ms = 0;
  void *h = por_handle_new(SLOT_NET_SOCK, s);
  if (!h) { free_sock(s); por_throw_msg(vm, "fault", "Network.udp_bind: too many sockets"); return val_nil(); }
  return val_int((int64_t)(uintptr_t)h);
}

static Value n_net_udp_send(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "Network.udp_send");
  Value hostv = POR_ARG_TEXT(vm, args, argc, 1, "Network.udp_send");
  Value pv = POR_ARG_INT(vm, args, argc, 2, "Network.udp_send");
  Value dv = POR_ARG_TEXT(vm, args, argc, 3, "Network.udp_send");
  if (vm->has_error) return val_nil();
  Sock *s = sock_from_handle(vm, hv, "Network.udp_send");
  if (!s || !s->udp) { if (s) por_throw_msg(vm, "fault", "Network.udp_send: handle is not a UDP socket"); return val_nil(); }
  if (pv.i < 1 || pv.i > 65535) { por_throw_msg(vm, "fault", "Network.udp_send: port must be 1..65535"); return val_nil(); }
  struct addrinfo hints, *res = NULL;
  memset(&hints, 0, sizeof hints);
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_DGRAM;
  char portbuf[16];
  snprintf(portbuf, sizeof portbuf, "%d", (int)pv.i);
  if (getaddrinfo(((Str *)hostv.o)->bytes, portbuf, &hints, &res) != 0 || !res) {
    por_throw_msg(vm, "dns", "Network.udp_send: cannot resolve '%s'", ((Str *)hostv.o)->bytes);
    return val_nil();
  }
  Str *d = (Str *)dv.o;
  int n = (int)sendto(s->fd, d->bytes, (size_t)d->len, 0, res->ai_addr, res->ai_addrlen);
  int e = errno;
  freeaddrinfo(res);
  if (n < 0) { por_throw_msg(vm, "net", "Network.udp_send: %s", strerror(e)); return val_nil(); }
  return val_int(n);
}

static Value n_net_udp_recv(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "Network.udp_recv");
  if (vm->has_error) return val_nil();
  int maxb = 65536;
  if (argc > 1 && args[1].tag == VAL_INT) {
    if (args[1].i < 1 || args[1].i > 65536) { por_throw_msg(vm, "fault", "Network.udp_recv: max_bytes must be 1..65536"); return val_nil(); }
    maxb = (int)args[1].i;
  }
  int timeout_ms = 30000;
  if (argc > 2 && args[2].tag == VAL_INT) timeout_ms = (int)args[2].i;
  Sock *s = sock_from_handle(vm, hv, "Network.udp_recv");
  if (!s) return val_nil();
  int w = wait_fd(s->fd, 0, timeout_ms);
  if (w == 0) {
    Map *m = map_new(vm, 4);
    vm_push(vm, val_obj((Obj *)m));
    Str *k = str_new(vm, "kind", 4); vm_push(vm, val_obj((Obj *)k));
    map_set(vm, m, vm_pop(vm), val_obj((Obj *)str_new(vm, "timeout", 7)));
    vm_pop(vm);
    return val_obj((Obj *)m);
  }
  if (w < 0) { por_throw_msg(vm, "net", "Network.udp_recv: %s", strerror(errno)); return val_nil(); }
  char *buf = por_alloc((size_t)maxb + 1);
  struct sockaddr_storage ss;
  socklen_t slen = sizeof ss;
  int n = (int)recvfrom(s->fd, buf, (size_t)maxb, 0, (struct sockaddr *)&ss, &slen);
  if (n < 0) {
    int e = errno;
    free(buf);
    por_throw_msg(vm, "net", "Network.udp_recv: %s", strerror(e));
    return val_nil();
  }
  char host[128] = "";
  int port = 0;
  if (ss.ss_family == AF_INET) {
    struct sockaddr_in *a = (struct sockaddr_in *)&ss;
    inet_ntop(AF_INET, &a->sin_addr, host, sizeof host);
    port = ntohs(a->sin_port);
  }
  Map *m = map_new(vm, 8);
  vm_push(vm, val_obj((Obj *)m));
  Str *k;
  k = str_new(vm, "kind", 4); vm_push(vm, val_obj((Obj *)k));
  map_set(vm, m, vm_pop(vm), val_obj((Obj *)str_new(vm, "data", 4)));
  k = str_new(vm, "data", 4); vm_push(vm, val_obj((Obj *)k));
  map_set(vm, m, vm_pop(vm), val_obj((Obj *)str_new(vm, buf, n)));
  k = str_new(vm, "host", 4); vm_push(vm, val_obj((Obj *)k));
  map_set(vm, m, vm_pop(vm), val_obj((Obj *)str_new(vm, host, (int)strlen(host))));
  k = str_new(vm, "port", 4); vm_push(vm, val_obj((Obj *)k));
  map_set(vm, m, vm_pop(vm), val_int(port));
  vm_pop(vm);
  free(buf);
  return val_obj((Obj *)m);
}

/* ---- DNS ------------------------------------------------------------------- */

static Value n_net_resolve(VM *vm, Value *args, int argc) {
  net_platform_init();
  Value hv = POR_ARG_TEXT(vm, args, argc, 0, "Network.resolve");
  if (vm->has_error) return val_nil();
  struct addrinfo hints, *res = NULL;
  memset(&hints, 0, sizeof hints);
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  int rc = getaddrinfo(((Str *)hv.o)->bytes, NULL, &hints, &res);
  if (rc != 0 || !res) {
    por_throw_msg(vm, "dns", "Network.resolve: cannot resolve '%s': %s",
                  ((Str *)hv.o)->bytes, rc == 0 ? "no addresses" : gai_strerror(rc));
    return val_nil();
  }
  List *l = list_new(vm, 4);
  vm_push(vm, val_obj((Obj *)l));
  for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
    char host[128] = "";
    const char *fam = "other";
    if (ai->ai_family == AF_INET) {
      struct sockaddr_in *a = (struct sockaddr_in *)ai->ai_addr;
      inet_ntop(AF_INET, &a->sin_addr, host, sizeof host);
      fam = "ipv4";
    } else if (ai->ai_family == AF_INET6) {
      struct sockaddr_in6 *a = (struct sockaddr_in6 *)ai->ai_addr;
      inet_ntop(AF_INET6, &a->sin6_addr, host, sizeof host);
      fam = "ipv6";
    } else continue;
    Map *m = map_new(vm, 4);
    vm_push(vm, val_obj((Obj *)m));
    Str *k = str_new(vm, "address", 7); vm_push(vm, val_obj((Obj *)k));
    map_set(vm, m, vm_pop(vm), val_obj((Obj *)str_new(vm, host, (int)strlen(host))));
    k = str_new(vm, "family", 6); vm_push(vm, val_obj((Obj *)k));
    map_set(vm, m, vm_pop(vm), val_obj((Obj *)str_new(vm, fam, (int)strlen(fam))));
    vm_pop(vm);
    Value mv = val_obj((Obj *)m);
    vm_push(vm, mv);
    list_push_value(vm, l, vm_pop(vm));
  }
  freeaddrinfo(res);
  vm_pop(vm);
  return val_obj((Obj *)l);
}

static Value n_net_resolve_one(VM *vm, Value *args, int argc) {
  net_platform_init();
  Value hv = POR_ARG_TEXT(vm, args, argc, 0, "Network.resolve_one");
  if (vm->has_error) return val_nil();
  struct addrinfo hints, *res = NULL;
  memset(&hints, 0, sizeof hints);
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  int rc = getaddrinfo(((Str *)hv.o)->bytes, NULL, &hints, &res);
  if (rc != 0 || !res) {
    por_throw_msg(vm, "dns", "Network.resolve_one: cannot resolve '%s'", ((Str *)hv.o)->bytes);
    return val_nil();
  }
  char host[128] = "";
  for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
    if (ai->ai_family == AF_INET) {
      struct sockaddr_in *a = (struct sockaddr_in *)ai->ai_addr;
      inet_ntop(AF_INET, &a->sin_addr, host, sizeof host);
      break;
    }
  }
  freeaddrinfo(res);
  if (!host[0]) { por_throw_msg(vm, "dns", "Network.resolve_one: no IPv4 address for '%s'", ((Str *)hv.o)->bytes); return val_nil(); }
  return val_obj((Obj *)str_new(vm, host, (int)strlen(host)));
}

/* ---- TLS -------------------------------------------------------------------- */

#if defined(POR_EXT_TLS)

static mbedtls_ctr_drbg_context g_tls_drbg;
static mbedtls_entropy_context g_tls_entropy;
static int g_tls_rng = 0;

static int tls_rng_ensure(void) {
  if (g_tls_rng) return 0;
  mbedtls_ctr_drbg_init(&g_tls_drbg);
  mbedtls_entropy_init(&g_tls_entropy);
  static const char pers[] = "pooria-net-tls";
  if (mbedtls_ctr_drbg_seed(&g_tls_drbg, mbedtls_entropy_func, &g_tls_entropy,
                            (const unsigned char *)pers, sizeof pers - 1) != 0)
    return -1;
  g_tls_rng = 1;
  return 0;
}

/* Accumulated CA bundle: parsed lazily from the system bundle. */
static mbedtls_x509_crt g_ca_bundle;
static int g_ca_state = 0; /* 0 = not tried, 1 = loaded, -1 = none found */

static int ca_bundle_load(char *err, size_t errsz) {
  if (g_ca_state == 1) return 0;
  if (g_ca_state == -1) { snprintf(err, errsz, "no CA certificate bundle found (set SSL_CERT_FILE)"); return -1; }
  mbedtls_x509_crt_init(&g_ca_bundle);
  const char *paths[6];
  int n = 0;
  const char *envf = getenv("SSL_CERT_FILE");
  if (envf && *envf) paths[n++] = envf;
  const char *envd = getenv("SSL_CERT_DIR");
  if (envd && *envd) paths[n++] = NULL; /* handled below via dir scan not needed: fall through */
  paths[n++] = "/etc/ssl/certs/ca-certificates.crt";
  paths[n++] = "/etc/pki/tls/certs/ca-bundle.crt";
  paths[n++] = "/etc/ssl/cert.pem";
  paths[n++] = "/etc/pki/tls/cacert.pem";
  int loaded = 0;
  for (int i = 0; i < n; i++) {
    if (!paths[i]) continue;
    if (mbedtls_x509_crt_parse_file(&g_ca_bundle, paths[i]) == 0) { loaded = 1; break; }
  }
  if (!loaded && envd && *envd) {
    /* directory of individual PEM files */
    mbedtls_x509_crt_free(&g_ca_bundle);
    mbedtls_x509_crt_init(&g_ca_bundle);
    if (mbedtls_x509_crt_parse_path(&g_ca_bundle, envd) >= 0) loaded = 1;
  }
  if (!loaded) {
    mbedtls_x509_crt_free(&g_ca_bundle);
    g_ca_state = -1;
    snprintf(err, errsz, "no CA certificate bundle found (set SSL_CERT_FILE or SSL_CERT_DIR)");
    return -1;
  }
  g_ca_state = 1;
  return 0;
}

/* BIO callbacks: non-blocking socket + poll with the socket's timeout. */
static int bio_send(void *ctx, const unsigned char *buf, size_t len) {
  Sock *s = (Sock *)ctx;
  int w = wait_fd(s->fd, 1, s->timeout_ms > 0 ? s->timeout_ms : 30000);
  if (w == 0) return MBEDTLS_ERR_SSL_WANT_WRITE;
  if (w < 0) return MBEDTLS_ERR_NET_SEND_FAILED;
  int n = (int)send(s->fd, (const char *)buf, len, 0);
  if (n < 0) {
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return MBEDTLS_ERR_SSL_WANT_WRITE;
    return MBEDTLS_ERR_NET_SEND_FAILED;
  }
  return n;
}
static int bio_recv(void *ctx, unsigned char *buf, size_t len) {
  Sock *s = (Sock *)ctx;
  int w = wait_fd(s->fd, 0, s->timeout_ms > 0 ? s->timeout_ms : 30000);
  if (w == 0) return MBEDTLS_ERR_SSL_WANT_READ;
  if (w < 0) return MBEDTLS_ERR_NET_RECV_FAILED;
  int n = (int)recv(s->fd, (char *)buf, len, 0);
  if (n < 0) {
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return MBEDTLS_ERR_SSL_WANT_READ;
    return MBEDTLS_ERR_NET_RECV_FAILED;
  }
  if (n == 0) return MBEDTLS_ERR_SSL_CONN_EOF;
  return n;
}

static int tls_handshake(Sock *s, VM *vm, int verify, const char *sni, const char *fn) {
  if (tls_rng_ensure() != 0) { por_throw_msg(vm, "tls", "%s: RNG unavailable", fn); return -1; }
  mbedtls_ssl_init(&s->ssl);
  s->ssl_inited = 1;
  mbedtls_ssl_config_init(&s->conf);
  s->conf_inited = 1;
  int is_server = s->tls == 2;
  if (mbedtls_ssl_config_defaults(&s->conf, is_server ? MBEDTLS_SSL_IS_SERVER : MBEDTLS_SSL_IS_CLIENT,
                                  MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
    por_throw_msg(vm, "tls", "%s: TLS config failed", fn);
    return -1;
  }
  mbedtls_ssl_conf_rng(&s->conf, mbedtls_ctr_drbg_random, &g_tls_drbg);
  if (is_server) {
    mbedtls_ssl_conf_authmode(&s->conf, MBEDTLS_SSL_VERIFY_NONE);
    if (!s->cert_inited || !s->pkey_inited ||
        mbedtls_ssl_conf_own_cert(&s->conf, &s->cert, &s->pkey) != 0) {
      por_throw_msg(vm, "tls", "%s: server certificate/key not loaded", fn);
      return -1;
    }
  } else if (verify) {
    char e[256] = "";
    if (ca_bundle_load(e, sizeof e) != 0) {
      por_throw_msg(vm, "tls", "%s: %s", fn, e);
      return -1;
    }
    mbedtls_ssl_conf_ca_chain(&s->conf, &g_ca_bundle, NULL);
    mbedtls_ssl_conf_authmode(&s->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
  } else {
    mbedtls_ssl_conf_authmode(&s->conf, MBEDTLS_SSL_VERIFY_NONE);
  }
  if (mbedtls_ssl_setup(&s->ssl, &s->conf) != 0) {
    por_throw_msg(vm, "tls", "%s: TLS setup failed", fn);
    return -1;
  }
  if (!is_server && sni && *sni) {
    free(s->sni_host);
    s->sni_host = por_strdup(sni);
    mbedtls_ssl_set_hostname(&s->ssl, s->sni_host);
  }
  mbedtls_ssl_set_bio(&s->ssl, s, bio_send, bio_recv, NULL);
  double deadline = por_monotonic() + (s->timeout_ms > 0 ? s->timeout_ms : 15000) / 1000.0;
  for (;;) {
    int rc = mbedtls_ssl_handshake(&s->ssl);
    if (rc == 0) break;
    if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
      if (por_monotonic() > deadline) { por_throw_msg(vm, "tls", "%s: TLS handshake timed out", fn); return -1; }
      continue;
    }
    uint32_t vr = mbedtls_ssl_get_verify_result(&s->ssl);
    if (vr != 0) {
      char vbuf[256];
      mbedtls_x509_crt_verify_info(vbuf, sizeof vbuf, "  ", vr);
      por_throw_msg(vm, "tls", "%s: certificate verification failed for '%s': %s", fn, sni ? sni : "?", vbuf);
    } else {
      char e[160];
      mbedtls_strerror(rc, e, sizeof e);
      por_throw_msg(vm, "tls", "%s: TLS handshake failed: %s", fn, e);
    }
    return -1;
  }
  return 0;
}

/* net_tls_connect(host, port, timeout_ms, verify) -> handle */
static Value n_net_tls_connect(VM *vm, Value *args, int argc) {
  net_platform_init();
  Value hv = POR_ARG_TEXT(vm, args, argc, 0, "Network.tls_connect");
  Value pv = POR_ARG_INT(vm, args, argc, 1, "Network.tls_connect");
  if (vm->has_error) return val_nil();
  int timeout_ms = 15000;
  if (argc > 2 && args[2].tag == VAL_INT) timeout_ms = (int)args[2].i;
  int verify = 1;
  if (argc > 3 && args[3].tag == VAL_BOOL) verify = args[3].b;
  if (pv.i < 1 || pv.i > 65535) { por_throw_msg(vm, "fault", "Network.tls_connect: port must be 1..65535"); return val_nil(); }
  const char *host = ((Str *)hv.o)->bytes;
  char err[512] = "";
  por_sock_t fd = tcp_connect_inner(host, (int)pv.i, timeout_ms, err, sizeof err);
  if (fd == POR_INVALID_SOCK) { por_throw_msg(vm, "net", "Network.tls_connect: %s", err); return val_nil(); }
  Sock *s = por_calloc(1, sizeof *s);
  s->fd = fd;
  s->timeout_ms = timeout_ms;
  s->tls = 1;
  if (tls_handshake(s, vm, verify, host, "Network.tls_connect") != 0) {
    free_sock(s);
    return val_nil();
  }
  void *h = por_handle_new(SLOT_NET_SOCK, s);
  if (!h) { free_sock(s); por_throw_msg(vm, "fault", "Network.tls_connect: too many sockets"); return val_nil(); }
  return val_int((int64_t)(uintptr_t)h);
}

/* net_tls_listen(host, port, cert_pem, key_pem, backlog) -> listener */
static Value n_net_tls_listen(VM *vm, Value *args, int argc) {
  net_platform_init();
  if (argc < 4) { por_throw_msg(vm, "fault", "Network.tls_listen: expected 5 arguments"); return val_nil(); }
  Value hv = args[0], pv = args[1], cv = args[2], kv = args[3];
  if (!por_is_text(hv) || pv.tag != VAL_INT || !por_is_text(cv) || !por_is_text(kv)) {
    por_throw_msg(vm, "fault", "Network.tls_listen: expected (Text, Int, Text, Text, Int)");
    return val_nil();
  }
  if (pv.i < 0 || pv.i > 65535) { por_throw_msg(vm, "fault", "Network.tls_listen: port must be 0..65535"); return val_nil(); }
  int backlog = 128;
  if (argc > 4 && args[4].tag == VAL_INT) backlog = (int)args[4].i;
  if (tls_rng_ensure() != 0) { por_throw_msg(vm, "tls", "Network.tls_listen: RNG unavailable"); return val_nil(); }
  /* validate the PEM material before binding the port */
  Str *cs = (Str *)cv.o, *ks = (Str *)kv.o;
  mbedtls_x509_crt cert;
  mbedtls_x509_crt_init(&cert);
  if (mbedtls_x509_crt_parse(&cert, (const unsigned char *)cs->bytes, (size_t)cs->len + 1) != 0) {
    mbedtls_x509_crt_free(&cert);
    por_throw_msg(vm, "tls", "Network.tls_listen: cannot parse certificate PEM");
    return val_nil();
  }
  mbedtls_x509_crt_free(&cert);
  mbedtls_pk_context pk;
  mbedtls_pk_init(&pk);
  if (mbedtls_pk_parse_key(&pk, (const unsigned char *)ks->bytes, (size_t)ks->len + 1,
                           NULL, 0, mbedtls_ctr_drbg_random, &g_tls_drbg) != 0) {
    mbedtls_pk_free(&pk);
    por_throw_msg(vm, "tls", "Network.tls_listen: cannot parse private key PEM");
    return val_nil();
  }
  mbedtls_pk_free(&pk);
  const char *host = ((Str *)hv.o)->bytes;
  struct addrinfo hints, *res = NULL;
  memset(&hints, 0, sizeof hints);
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = AI_PASSIVE;
  char portbuf[16];
  snprintf(portbuf, sizeof portbuf, "%d", (int)pv.i);
  if (getaddrinfo(host[0] ? host : NULL, portbuf, &hints, &res) != 0 || !res) {
    por_throw_msg(vm, "net", "Network.tls_listen: cannot resolve '%s'", host);
    return val_nil();
  }
  por_sock_t fd = POR_INVALID_SOCK;
  int last_errno = 0;
  for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
    por_sock_t cfd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (cfd == POR_INVALID_SOCK) { last_errno = errno; continue; }
    int one = 1;
    setsockopt(cfd, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof one);
    if (bind(cfd, ai->ai_addr, ai->ai_addrlen) == 0 && listen(cfd, backlog) == 0) { fd = cfd; break; }
    last_errno = errno;
    por_closesock(cfd);
  }
  freeaddrinfo(res);
  if (fd == POR_INVALID_SOCK) {
    por_throw_msg(vm, "net", "Network.tls_listen: cannot listen on %s:%d: %s",
                  host[0] ? host : "0.0.0.0", (int)pv.i, strerror(last_errno));
    return val_nil();
  }
  Sock *s = por_calloc(1, sizeof *s);
  s->fd = fd;
  s->listener = 1;
  s->tls = 2;
  s->timeout_ms = 15000;
  s->cert_pem = por_strndup(cs->bytes, (size_t)cs->len);
  s->key_pem = por_strndup(ks->bytes, (size_t)ks->len);
  void *h = por_handle_new(SLOT_NET_SOCK, s);
  if (!h) { free_sock(s); por_throw_msg(vm, "fault", "Network.tls_listen: too many sockets"); return val_nil(); }
  return val_int((int64_t)(uintptr_t)h);
}

/* net_tls_accept(listener, timeout_ms) -> handle or nil */
static Value n_net_tls_accept(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "Network.tls_accept");
  if (vm->has_error) return val_nil();
  int timeout_ms = 0;
  if (argc > 1 && args[1].tag == VAL_INT) timeout_ms = (int)args[1].i;
  Sock *s = sock_from_handle(vm, hv, "Network.tls_accept");
  if (!s) return val_nil();
  if (!s->listener || s->tls != 2) { por_throw_msg(vm, "fault", "Network.tls_accept: handle is not a TLS listener"); return val_nil(); }
  if (!s->cert_pem || !s->key_pem) { por_throw_msg(vm, "tls", "Network.tls_accept: listener has no certificate material"); return val_nil(); }
  int w = wait_fd(s->fd, 0, timeout_ms);
  if (w == 0) return val_nil();
  if (w < 0) { por_throw_msg(vm, "net", "Network.tls_accept: %s", strerror(errno)); return val_nil(); }
  por_sock_t cfd = accept(s->fd, NULL, NULL);
  if (cfd == POR_INVALID_SOCK) { por_throw_msg(vm, "net", "Network.tls_accept: %s", strerror(errno)); return val_nil(); }
  Sock *c = por_calloc(1, sizeof *c);
  c->fd = cfd;
  c->tls = 2;
  c->timeout_ms = s->timeout_ms;
  mbedtls_x509_crt_init(&c->cert); c->cert_inited = 1;
  mbedtls_pk_init(&c->pkey); c->pkey_inited = 1;
  if (mbedtls_x509_crt_parse(&c->cert, (const unsigned char *)s->cert_pem, strlen(s->cert_pem) + 1) != 0 ||
      mbedtls_pk_parse_key(&c->pkey, (const unsigned char *)s->key_pem, strlen(s->key_pem) + 1,
                           NULL, 0, mbedtls_ctr_drbg_random, &g_tls_drbg) != 0) {
    free_sock(c);
    por_throw_msg(vm, "tls", "Network.tls_accept: cannot load server certificate material");
    return val_nil();
  }
  if (tls_handshake(c, vm, 0, NULL, "Network.tls_accept") != 0) {
    free_sock(c);
    return val_nil();
  }
  void *h = por_handle_new(SLOT_NET_SOCK, c);
  if (!h) { free_sock(c); por_throw_msg(vm, "fault", "Network.tls_accept: too many sockets"); return val_nil(); }
  return val_int((int64_t)(uintptr_t)h);
}

/* net_tls_info(handle) -> {protocol, cipher, verified, peer_subject} */
static Value n_net_tls_info(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "Network.tls_info");
  if (vm->has_error) return val_nil();
  Sock *s = sock_from_handle(vm, hv, "Network.tls_info");
  if (!s) return val_nil();
  if (!s->tls || !s->ssl_inited) { por_throw_msg(vm, "fault", "Network.tls_info: socket is not a TLS connection"); return val_nil(); }
  Map *m = map_new(vm, 8);
  vm_push(vm, val_obj((Obj *)m));
  const char *proto = mbedtls_ssl_get_version(&s->ssl);
  const char *cipher = mbedtls_ssl_get_ciphersuite(&s->ssl);
  char subj[512] = "";
  const mbedtls_x509_crt *peer = mbedtls_ssl_get_peer_cert(&s->ssl);
  if (peer) mbedtls_x509_dn_gets(subj, sizeof subj, &peer->subject);
  Str *k;
  k = str_new(vm, "protocol", 8); vm_push(vm, val_obj((Obj *)k));
  map_set(vm, m, vm_pop(vm), val_obj((Obj *)str_new(vm, proto ? proto : "", (int)strlen(proto ? proto : ""))));
  k = str_new(vm, "cipher", 6); vm_push(vm, val_obj((Obj *)k));
  map_set(vm, m, vm_pop(vm), val_obj((Obj *)str_new(vm, cipher ? cipher : "", (int)strlen(cipher ? cipher : ""))));
  k = str_new(vm, "verified", 8); vm_push(vm, val_obj((Obj *)k));
  map_set(vm, m, vm_pop(vm), val_bool(s->tls == 1 ? (mbedtls_ssl_get_verify_result(&s->ssl) == 0) : 0));
  k = str_new(vm, "peer_subject", 12); vm_push(vm, val_obj((Obj *)k));
  map_set(vm, m, vm_pop(vm), val_obj((Obj *)str_new(vm, subj, (int)strlen(subj))));
  vm_pop(vm);
  return val_obj((Obj *)m);
}

#endif /* POR_EXT_TLS */

/* ---- registration ----------------------------------------------------------- */

int por_ext_net_register(int abi) {
  if (abi != POR_EXT_ABI) return -1;
  int rc = 0;
  rc |= por_register("net_tcp_connect", n_net_tcp_connect, -1);
  rc |= por_register("net_tcp_listen", n_net_tcp_listen, -1);
  rc |= por_register("net_accept", n_net_accept, -1);
  rc |= por_register("net_send", n_net_send, 2);
  rc |= por_register("net_recv", n_net_recv, -1);
  rc |= por_register("net_close", n_net_close, 1);
  rc |= por_register("net_set_timeout", n_net_set_timeout, 2);
  rc |= por_register("net_peer_addr", n_net_peer_addr, 1);
  rc |= por_register("net_local_addr", n_net_local_addr, 1);
  rc |= por_register("net_udp_bind", n_net_udp_bind, 2);
  rc |= por_register("net_udp_send", n_net_udp_send, 4);
  rc |= por_register("net_udp_recv", n_net_udp_recv, -1);
  rc |= por_register("net_resolve", n_net_resolve, 1);
  rc |= por_register("net_resolve_one", n_net_resolve_one, 1);
#if defined(POR_EXT_TLS)
  rc |= por_register("net_tls_connect", n_net_tls_connect, -1);
  rc |= por_register("net_tls_listen", n_net_tls_listen, -1);
  rc |= por_register("net_tls_accept", n_net_tls_accept, -1);
  rc |= por_register("net_tls_info", n_net_tls_info, 1);
#endif
  por_handle_set_closer(SLOT_NET_SOCK, free_sock);
  return rc == 0 ? 0 : -1;
}
