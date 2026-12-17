/* POORIA static file server (`por serve`).
 *
 * A small, dependency-free HTTP/1.1 server for static files used by the
 * SDK command `por serve`. It lives in the extension layer so the compiler
 * itself does not link networking code. Behaviour:
 *   - binds host:port (SO_REUSEADDR), accepts with poll(2) so Ctrl-C works
 *   - GET and HEAD only (405 otherwise), HTTP/1.0 and HTTP/1.1
 *   - normalises the request path, rejects any traversal component ("..")
 *     and NUL/control bytes, serves index.html for directory requests
 *   - sends Content-Type from a fixed extension table, Content-Length,
 *     Cache-Control: no-cache, X-Content-Type-Options: nosniff
 *   - optional Content-Security-Policy is NOT added: static hosting should
 *     not guess the site's policy.
 *   - logs one line per request to stdout unless POR_QUIET is set.
 */
#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "../src/common.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <signal.h>    /* signal/SIGINT in por_sdk_serve_static */
#include <sys/stat.h>  /* struct _stat/_S_IFDIR/_S_IFREG */
typedef SOCKET ssock_t;
#define SS_INVALID INVALID_SOCKET
#define ss_close closesocket
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
typedef int ssock_t;
#define SS_INVALID (-1)
#define ss_close close
#endif

static const char *ss_mime(const char *path) {
  const char *dot = strrchr(path, '.');
  if (!dot) return "application/octet-stream";
  if (strcmp(dot, ".html") == 0 || strcmp(dot, ".htm") == 0) return "text/html; charset=utf-8";
  if (strcmp(dot, ".css") == 0) return "text/css; charset=utf-8";
  if (strcmp(dot, ".js") == 0 || strcmp(dot, ".mjs") == 0) return "text/javascript; charset=utf-8";
  if (strcmp(dot, ".json") == 0) return "application/json; charset=utf-8";
  if (strcmp(dot, ".txt") == 0 || strcmp(dot, ".md") == 0) return "text/plain; charset=utf-8";
  if (strcmp(dot, ".xml") == 0) return "application/xml; charset=utf-8";
  if (strcmp(dot, ".png") == 0) return "image/png";
  if (strcmp(dot, ".jpg") == 0 || strcmp(dot, ".jpeg") == 0) return "image/jpeg";
  if (strcmp(dot, ".gif") == 0) return "image/gif";
  if (strcmp(dot, ".svg") == 0) return "image/svg+xml";
  if (strcmp(dot, ".ico") == 0) return "image/x-icon";
  if (strcmp(dot, ".webp") == 0) return "image/webp";
  if (strcmp(dot, ".woff") == 0) return "font/woff";
  if (strcmp(dot, ".woff2") == 0) return "font/woff2";
  if (strcmp(dot, ".wasm") == 0) return "application/wasm";
  if (strcmp(dot, ".pdf") == 0) return "application/pdf";
  if (strcmp(dot, ".mp4") == 0) return "video/mp4";
  if (strcmp(dot, ".pbc") == 0) return "application/octet-stream";
  return "application/octet-stream";
}

static int ss_send_all(ssock_t fd, const char *buf, size_t len) {
  size_t off = 0;
  while (off < len) {
#ifdef MSG_NOSIGNAL
    ssize_t n = send(fd, buf + off, len - off, MSG_NOSIGNAL);
#else
    ssize_t n = send(fd, buf + off, len - off, 0);
#endif
    if (n <= 0) {
      if (n < 0 && errno == EINTR) continue;
      return -1;
    }
    off += (size_t)n;
  }
  return 0;
}

static void ss_respond(ssock_t fd, int status, const char *reason, const char *ctype,
                       const char *body, size_t blen) {
  char hdr[768];
  int n = snprintf(hdr, sizeof hdr,
                   "HTTP/1.1 %d %s\r\n"
                   "Content-Type: %s\r\n"
                   "Content-Length: %zu\r\n"
                   "Cache-Control: no-cache\r\n"
                   "X-Content-Type-Options: nosniff\r\n"
                   "Connection: close\r\n\r\n",
                   status, reason, ctype, blen);
  if (n < 0) return;
  if (n >= (int)sizeof hdr) n = (int)sizeof hdr - 1;
  ss_send_all(fd, hdr, (size_t)n);
  if (blen) ss_send_all(fd, body, blen);
}

/* URL decode %XX and '+' (in path, '+' is literal; only %XX decoded). */
static int ss_url_decode(const char *in, char *out, size_t outsz) {
  size_t o = 0;
  for (const char *p = in; *p; p++) {
    unsigned char c = (unsigned char)*p;
    if (c == '%' && p[1] && p[2]) {
      int hi = p[1] >= '0' && p[1] <= '9' ? p[1] - '0'
               : p[1] >= 'a' && p[1] <= 'f' ? p[1] - 'a' + 10
               : p[1] >= 'A' && p[1] <= 'F' ? p[1] - 'A' + 10 : -1;
      int lo = p[2] >= '0' && p[2] <= '9' ? p[2] - '0'
               : p[2] >= 'a' && p[2] <= 'f' ? p[2] - 'a' + 10
               : p[2] >= 'A' && p[2] <= 'F' ? p[2] - 'A' + 10 : -1;
      if (hi < 0 || lo < 0) return -1;
      c = (unsigned char)((hi << 4) | lo);
      p += 2;
    }
    if (c == 0) return -1;
    if (o + 1 >= outsz) return -1;
    out[o++] = (char)c;
  }
  out[o] = 0;
  return 0;
}

/* Reject traversal: no segment equal to "..", no backslash, no leading
 * slash doubling issues. Returns 0 when safe. */
static int ss_path_safe(const char *rel) {
  if (!rel) return -1;
  if (rel[0] == '/') return -1;
  const char *p = rel;
  while (*p) {
    const char *seg = p;
    while (*p && *p != '/') {
      if (*p == '\\' || (unsigned char)*p < 0x20) return -1;
      p++;
    }
    size_t len = (size_t)(p - seg);
    if (len == 2 && seg[0] == '.' && seg[1] == '.') return -1;
    if (*p == '/') p++;
  }
  return 0;
}

static void ss_handle(ssock_t fd, const char *root) {
  char req[16384];
  size_t got = 0;
  /* read until end of headers or limit */
  while (got < sizeof req - 1) {
    ssize_t n = recv(fd, req + got, sizeof req - 1 - got, 0);
    if (n <= 0) break;
    got += (size_t)n;
    req[got] = 0;
    if (strstr(req, "\r\n\r\n")) break;
    if (got == sizeof req - 1) break;
  }
  req[got] = 0;
  if (got == 0) return;
  const char *eol = strstr(req, "\r\n");
  if (!eol) eol = req + strlen(req);
  /* parse "METHOD TARGET HTTP/1.x" */
  char method[16], target[2048];
  const char *sp1 = memchr(req, ' ', (size_t)(eol - req));
  if (!sp1) { ss_respond(fd, 400, "Bad Request", "text/plain", "bad request\n", 12); return; }
  size_t mlen = (size_t)(sp1 - req);
  if (mlen >= sizeof method) mlen = sizeof method - 1;
  memcpy(method, req, mlen);
  method[mlen] = 0;
  const char *tstart = sp1 + 1;
  const char *sp2 = memchr(tstart, ' ', (size_t)(eol - tstart));
  size_t tlen = sp2 ? (size_t)(sp2 - tstart) : (size_t)(eol - tstart);
  if (tlen == 0 || tlen >= sizeof target) {
    ss_respond(fd, 400, "Bad Request", "text/plain", "bad request\n", 12);
    return;
  }
  memcpy(target, tstart, tlen);
  target[tlen] = 0;
  int is_head = strcmp(method, "HEAD") == 0;
  if (strcmp(method, "GET") != 0 && !is_head) {
    ss_respond(fd, 405, "Method Not Allowed", "text/plain", "method not allowed\n", 19);
    return;
  }
  /* strip query/fragment */
  char *q = target;
  char *qq = strchr(q, '?');
  if (qq) *qq = 0;
  char *hh = strchr(q, '#');
  if (hh) *hh = 0;
  char decoded[2048];
  if (ss_url_decode(q, decoded, sizeof decoded) != 0) {
    ss_respond(fd, 400, "Bad Request", "text/plain", "bad request\n", 12);
    return;
  }
  if (strcmp(decoded, "/") == 0) snprintf(decoded, sizeof decoded, "index.html");
  else if (decoded[0] == '/') memmove(decoded, decoded + 1, strlen(decoded));
  if (ss_path_safe(decoded) != 0) {
    ss_respond(fd, 403, "Forbidden", "text/plain", "forbidden\n", 10);
    return;
  }
  char full[4096];
  snprintf(full, sizeof full, "%s/%s", root, decoded);
#ifdef _WIN32
  struct _stat st;
  int ok = _stat(full, &st) == 0;
  int isdir = ok && (st.st_mode & _S_IFDIR) != 0;
  long fsize = ok ? (long)st.st_size : -1;
#else
  struct stat st;
  int ok = stat(full, &st) == 0;
  int isdir = ok && S_ISDIR(st.st_mode);
  long fsize = ok ? (long)st.st_size : -1;
#endif
  if (ok && isdir) {
    size_t fl = strlen(full);
    if (fl + 12 < sizeof full) strcat(full, "/index.html");
    else { ss_respond(fd, 404, "Not Found", "text/plain", "not found\n", 10); return; }
#ifdef _WIN32
    ok = _stat(full, &st) == 0 && (st.st_mode & _S_IFREG) != 0;
    fsize = ok ? (long)st.st_size : -1;
#else
    ok = stat(full, &st) == 0 && S_ISREG(st.st_mode);
    fsize = ok ? (long)st.st_size : -1;
#endif
  }
  if (!ok || fsize < 0) {
    ss_respond(fd, 404, "Not Found", "text/plain", "not found\n", 10);
    return;
  }
  FILE *f = fopen(full, "rb");
  if (!f) {
    ss_respond(fd, 403, "Forbidden", "text/plain", "forbidden\n", 10);
    return;
  }
  const char *ctype = ss_mime(full);
  char hdr[768];
  int n = snprintf(hdr, sizeof hdr,
                   "HTTP/1.1 200 OK\r\n"
                   "Content-Type: %s\r\n"
                   "Content-Length: %ld\r\n"
                   "Cache-Control: no-cache\r\n"
                   "X-Content-Type-Options: nosniff\r\n"
                   "Connection: close\r\n\r\n",
                   ctype, fsize);
  if (n > 0) ss_send_all(fd, hdr, (size_t)n);
  if (!is_head) {
    char buf[16384];
    size_t r;
    while ((r = fread(buf, 1, sizeof buf, f)) > 0) {
      if (ss_send_all(fd, buf, r) != 0) break;
    }
  }
  fclose(f);
}

int por_sdk_serve_static(const char *host, int port, const char *dir) {
#ifdef _WIN32
  WSADATA w;
  WSAStartup(MAKEWORD(2, 2), &w);
  signal(SIGINT, SIG_DFL);
#else
  signal(SIGPIPE, SIG_IGN);
#endif
  ssock_t srv = socket(AF_INET, SOCK_STREAM, 0);
  if (srv == SS_INVALID) {
    fprintf(stderr, "por serve: socket: %s\n", strerror(errno));
    return 1;
  }
  int yes = 1;
  setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof yes);
  struct sockaddr_in addr;
  memset(&addr, 0, sizeof addr);
  addr.sin_family = AF_INET;
  addr.sin_port = htons((unsigned short)port);
  if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
  }
  if (bind(srv, (struct sockaddr *)&addr, sizeof addr) != 0) {
    fprintf(stderr, "por serve: bind %s:%d: %s\n", host, port, strerror(errno));
    ss_close(srv);
    return 1;
  }
  if (listen(srv, 64) != 0) {
    fprintf(stderr, "por serve: listen: %s\n", strerror(errno));
    ss_close(srv);
    return 1;
  }
  printf("serving %s on http://%s:%d (Ctrl-C to stop)\n", dir, host, port);
  fflush(stdout);
  for (;;) {
#ifndef _WIN32
    struct pollfd pfd;
    pfd.fd = srv;
    pfd.events = POLLIN;
    int pr = poll(&pfd, 1, 500);
    if (pr < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (pr == 0) continue;
#endif
    struct sockaddr_in cli;
    socklen_t clilen = sizeof cli;
    ssock_t c = accept(srv, (struct sockaddr *)&cli, &clilen);
    if (c == SS_INVALID) continue;
    ss_handle(c, dir);
    ss_close(c);
  }
  ss_close(srv);
  return 0;
}
