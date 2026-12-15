#ifndef POR_HTTP_H
#define POR_HTTP_H
/* Fetching registry metadata and package artifacts.
 *
 * - file:// URLs and plain local paths are read directly (no network, used
 *   by the mock registry in tests);
 * - http(s):// uses the system `curl` binary via fork+exec (no shell, so
 *   URLs can never inject commands) with timeouts and size limits.
 * No credentials are ever placed on a command line or in a log. */

#include <stddef.h>
#include <stdint.h>

typedef struct {
  int timeout_s;   /* <=0 = default (30) */
  long max_bytes;  /* <=0 = default (64 MiB) */
} HttpOpts;

#define HTTP_DEFAULT_TIMEOUT 30
#define HTTP_DEFAULT_MAX_BYTES (64L * 1024L * 1024L)

/* 1 when the URL is handled without curl (file:// or a local path). */
int http_is_local(const char *url);

/* Map file:// URLs to a filesystem path (other URLs returned unchanged). */
const char *http_local_path(const char *url);

/* 1 when curl is usable for http(s) URLs. */
int http_curl_available(void);

/* Fetch url into dest_path (created via a private temp file, then renamed).
 * Returns 0 on success; err explains failures (HTTP status, timeout,
 * oversized, missing file). */
int http_fetch(const char *url, const char *dest_path,
               const HttpOpts *opts, char *err, size_t errsz);

/* Fetch into memory. Caller frees *out. */
int http_fetch_mem(const char *url, uint8_t **out, size_t *out_len,
                   const HttpOpts *opts, char *err, size_t errsz);

#endif
