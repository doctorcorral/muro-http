/* A second server on the HTTP/1.1 core. GET answers hello.
   POST / answers the same static hello, so a bench can compare that
   body with other servers. Any other POST still echoes the body.
   Any other method is 405. No SQLite, no JWT, and no challenge route.
   GET, HEAD, and POST /gz/<n> return an n-byte JSON body. Other
   paths, including HEAD of anything else, stay as they are. */

#include "muro_http.h"
#ifdef MURO_HTTP_TLS
#include "host_tls.h"
#endif

#include <stdlib.h>
#include <string.h>

/* Pointers stored on resp must outlive this function. The host copies
   them after the return. type is static. The reasons and the fixed
   bodies are string literals. A buffered POST echoes the request
   body, which stays live through that copy. A streamed body is copied
   into echo_buf before the return. The host copies that too, before
   another request reuses the buffer. A pointer into this stack would
   dangle. */
static uint8_t *echo_buf;
static size_t echo_len;
static size_t echo_cap;

static int slurp_body(const MuroHttpRequest *req, const uint8_t **p, size_t *n) {
  if (req->body.n > 0 && req->body.p) {
    *p = req->body.p;
    *n = req->body.n;
    return 0;
  }
  if (!req->body_in) {
    *p = (const uint8_t *)"";
    *n = 0;
    return 0;
  }
  echo_len = 0;
  for (;;) {
    int r;
    if (echo_len == echo_cap) {
      size_t nc = echo_cap == 0 ? 4096 : echo_cap * 2;
      uint8_t *np = realloc(echo_buf, nc);
      if (!np) return -1;
      echo_buf = np;
      echo_cap = nc;
    }
    r = muro_http_body_read(req->body_in, echo_buf + echo_len, echo_cap - echo_len);
    if (r < 0) return -1;
    if (r == 0) break;
    echo_len += (size_t)r;
  }
  *p = echo_buf;
  *n = echo_len;
  return 0;
}

/* /gz/<n> is a compressible body for the gzip tests. n is at most
   GZ_MAX. The bytes live in gz_body until the host copies them.
   Query keys are an allowlist. A value that is not listed is
   ignored, and the raw query is never copied into a header. */
enum { GZ_MAX = 256 * 1024 };

static uint8_t gz_body[GZ_MAX];
static char gz_hdr[512];
static size_t gz_pull_left;

static int gz_pull(uint8_t *dst, size_t cap, void *user) {
  size_t *left = user;
  size_t n;
  if (!left) return -1;
  n = cap;
  if (n > *left) n = *left;
  if (n == 0) return 0;
  memset(dst, 'p', n);
  *left -= n;
  return (int)n;
}

static int q_eq(const MuroHttpRequest *req, const char *key, const char *val) {
  const uint8_t *q;
  size_t n, i, kn, vn;
  if (!req->query.p || !key || !val) return 0;
  q = req->query.p;
  n = req->query.n;
  kn = strlen(key);
  vn = strlen(val);
  i = 0;
  while (i < n) {
    size_t ks = i;
    size_t ke;
    size_t vs;
    size_t ve;
    while (i < n && q[i] != '&' && q[i] != '=') i++;
    ke = i;
    if (i < n && q[i] == '=') {
      i++;
      vs = i;
      while (i < n && q[i] != '&') i++;
      ve = i;
    } else {
      vs = i;
      ve = i;
    }
    if (ke - ks == kn && memcmp(q + ks, key, kn) == 0 && ve - vs == vn &&
        memcmp(q + vs, val, vn) == 0)
      return 1;
    if (i < n && q[i] == '&') i++;
  }
  return 0;
}

static int gz_len(const MuroHttpRequest *req, size_t *out) {
  const uint8_t *p;
  size_t n, i, v;
  if (!req->path.p || req->path.n < 5 || memcmp(req->path.p, "/gz/", 4) != 0) return 0;
  p = req->path.p + 4;
  n = req->path.n - 4;
  if (n == 0) return 0;
  v = 0;
  for (i = 0; i < n; i++) {
    if (p[i] < '0' || p[i] > '9') return 0;
    if (v > (GZ_MAX - (size_t)(p[i] - '0')) / 10) return -1;
    v = v * 10 + (size_t)(p[i] - '0');
  }
  if (v > GZ_MAX) return -1;
  *out = v;
  return 1;
}

static void fill_gz(size_t n) {
  static const char pre[] = "{\"ok\":true,\"pad\":\"";
  static const char suf[] = "\"}";
  size_t pn = sizeof pre - 1;
  size_t sn = sizeof suf - 1;
  if (n < pn + sn) {
    memset(gz_body, 'x', n);
    return;
  }
  memcpy(gz_body, pre, pn);
  if (n > pn + sn) memset(gz_body + pn, 'a', n - pn - sn);
  memcpy(gz_body + n - sn, suf, sn);
}

static void fill_bin(size_t n) {
  size_t i;
  for (i = 0; i < n; i++) gz_body[i] = (uint8_t)((i * 131u + 17u) & 255u);
}

static int hdr_add(size_t *u, const char *s) {
  size_t n = strlen(s);
  if (*u + n >= sizeof gz_hdr) return -1;
  memcpy(gz_hdr + *u, s, n);
  *u += n;
  gz_hdr[*u] = 0;
  return 0;
}

static int gz_route(const MuroHttpRequest *req, MuroHttpResponse *resp) {
  size_t n = 0;
  size_t u = 0;
  int which;
  int get, head, post;
  const char *ct = "Content-Type: application/json\r\n";
  which = gz_len(req, &n);
  if (which == 0) return 0;
  get = req->method.n == 3 && req->method.p && memcmp(req->method.p, "GET", 3) == 0;
  head = req->method.n == 4 && req->method.p && memcmp(req->method.p, "HEAD", 4) == 0;
  post = req->method.n == 4 && req->method.p && memcmp(req->method.p, "POST", 4) == 0;
  if (!get && !head && !post) return 0;
  resp->status = 400;
  resp->reason = "Bad Request";
  resp->reason_len = 11;
  resp->body = (const uint8_t *)"bad\n";
  resp->body_len = 4;
  if (which < 0) return 1;
  if (post && !(req->body.n > 0 && req->body.p) && req->body_in) {
    uint8_t dump[512];
    for (;;) {
      int r = muro_http_body_read(req->body_in, dump, sizeof dump);
      if (r < 0) return 1;
      if (r == 0) break;
    }
  }
  if (q_eq(req, "ct", "png")) ct = "Content-Type: image/png\r\n";
  else if (q_eq(req, "ct", "text")) ct = "Content-Type: text/plain\r\n";
  else if (q_eq(req, "ct", "plus")) ct = "Content-Type: application/problem+json\r\n";
  else if (q_eq(req, "ct", "xml")) ct = "Content-Type: image/svg+xml\r\n";
  else if (q_eq(req, "ct", "js")) ct = "Content-Type: application/javascript\r\n";
  else if (q_eq(req, "ct", "xhtml")) ct = "Content-Type: application/xhtml+xml\r\n";
  else if (q_eq(req, "ct", "axml")) ct = "Content-Type: application/xml\r\n";
  else if (q_eq(req, "ct", "bin")) ct = "Content-Type: application/octet-stream\r\n";
  else if (q_eq(req, "ct", "sse")) ct = "Content-Type: text/event-stream\r\n";
  if (!q_eq(req, "ct", "none") && hdr_add(&u, ct) < 0) return 1;
  if (q_eq(req, "ce", "deflate") && hdr_add(&u, "Content-Encoding: deflate\r\n") < 0) return 1;
  if (q_eq(req, "cc", "no-transform") && hdr_add(&u, "Cache-Control: no-transform\r\n") < 0) return 1;
  if (q_eq(req, "cc", "mixed") && hdr_add(&u, "Cache-Control: public, no-transform\r\n") < 0) return 1;
  if (q_eq(req, "etag", "strong") && hdr_add(&u, "ETag: \"gz\"\r\n") < 0) return 1;
  if (q_eq(req, "etag", "weak") && hdr_add(&u, "ETag: W/\"gz\"\r\n") < 0) return 1;
  if (q_eq(req, "vary", "lang") && hdr_add(&u, "Vary: Accept-Language\r\n") < 0) return 1;
  if (q_eq(req, "vary", "star") && hdr_add(&u, "Vary: *\r\n") < 0) return 1;
  if (q_eq(req, "vary", "ae") && hdr_add(&u, "Vary: Accept-Encoding\r\n") < 0) return 1;
  if (q_eq(req, "vary", "both") && hdr_add(&u, "Vary: Accept-Language, Accept-Encoding\r\n") < 0) return 1;
  if (q_eq(req, "vary", "empty") && hdr_add(&u, "Vary:\r\n") < 0) return 1;
  if (q_eq(req, "vary", "blank") && hdr_add(&u, "Vary: \r\n") < 0) return 1;
  if (q_eq(req, "cr", "1") && hdr_add(&u, "Content-Range: bytes 0-1/2\r\n") < 0) return 1;
  resp->headers = gz_hdr;
  resp->headers_len = u;
  resp->status = 200;
  resp->reason = "OK";
  resp->reason_len = 2;
  if (q_eq(req, "status", "204")) {
    resp->status = 204;
    resp->reason = "No Content";
    resp->reason_len = 10;
  } else if (q_eq(req, "status", "205")) {
    resp->status = 205;
    resp->reason = "Reset Content";
    resp->reason_len = 13;
  } else if (q_eq(req, "status", "206")) {
    resp->status = 206;
    resp->reason = "Partial Content";
    resp->reason_len = 15;
  } else if (q_eq(req, "status", "304")) {
    resp->status = 304;
    resp->reason = "Not Modified";
    resp->reason_len = 12;
  } else if (q_eq(req, "status", "404")) {
    resp->status = 404;
    resp->reason = "Not Found";
    resp->reason_len = 9;
  } else if (q_eq(req, "status", "416")) {
    resp->status = 416;
    resp->reason = "Range Not Satisfiable";
    resp->reason_len = 21;
  }
  if (q_eq(req, "pull", "open") || q_eq(req, "pull", "len")) {
    gz_pull_left = 300;
    resp->pull = gz_pull;
    resp->pull_user = &gz_pull_left;
    resp->body = NULL;
    resp->body_len = 0;
    if (q_eq(req, "pull", "len")) {
      resp->has_length = 1;
      resp->content_length = 300;
    }
    return 1;
  }
  if (q_eq(req, "pad", "bin")) fill_bin(n);
  else fill_gz(n);
  resp->body = gz_body;
  resp->body_len = n;
  return 1;
}

static int on_req(const MuroHttpRequest *req, MuroHttpResponse *resp, void *user) {
  static const char type[] = "Content-Type: text/plain\r\n";
  const uint8_t *body = NULL;
  size_t body_n = 0;
  (void)user;
  if (gz_route(req, resp)) return 0;
  resp->headers = type;
  resp->headers_len = sizeof type - 1;
  if (req->method.n == 3 && memcmp(req->method.p, "GET", 3) == 0) {
    resp->status = 200;
    resp->reason = "OK";
    resp->reason_len = 2;
    resp->body = (const uint8_t *)"hello\n";
    resp->body_len = 6;
    return 0;
  }
  if (req->method.n == 4 && memcmp(req->method.p, "POST", 4) == 0) {
    /* POST / is the bench route: the same static body as GET.
       A buffered body is already consumed. A streamed body is
       discarded so the next request on the connection stays framed.
       POST /echo and every other path still echo, for the tests. */
    if (req->path.n == 1 && req->path.p && req->path.p[0] == '/') {
      if (!(req->body.n > 0 && req->body.p) && req->body_in) {
        uint8_t dump[512];
        for (;;) {
          int r = muro_http_body_read(req->body_in, dump, sizeof dump);
          if (r < 0) {
            resp->status = 400;
            resp->reason = "Bad Request";
            resp->reason_len = 11;
            resp->body = (const uint8_t *)"bad\n";
            resp->body_len = 4;
            return 0;
          }
          if (r == 0) break;
        }
      }
      resp->status = 200;
      resp->reason = "OK";
      resp->reason_len = 2;
      resp->body = (const uint8_t *)"hello\n";
      resp->body_len = 6;
      return 0;
    }
    if (slurp_body(req, &body, &body_n) < 0) {
      resp->status = 400;
      resp->reason = "Bad Request";
      resp->reason_len = 11;
      resp->body = (const uint8_t *)"bad\n";
      resp->body_len = 4;
      return 0;
    }
    resp->status = 200;
    resp->reason = "OK";
    resp->reason_len = 2;
    resp->body = body;
    resp->body_len = body_n;
    return 0;
  }
  resp->status = 405;
  resp->reason = "Method Not Allowed";
  resp->reason_len = 18;
  resp->body = (const uint8_t *)"method\n";
  resp->body_len = 7;
  return 0;
}

int main(int argc, char **argv) {
  MuroHttpConfig cfg;
  int rc;
  muro_http_config_init(&cfg);
  cfg.name = "muro-hello";
  rc = muro_http_config_parse(&cfg, argc, argv);
  if (rc > 0) return 0;
  if (rc < 0) return 2;
#ifdef MURO_HTTP_TLS
  /* The -tls build. Without --tls-cert and --tls-key it is plain HTTP. */
  if (muro_http_tls_attach(&cfg) < 0) return 2;
#endif
  rc = muro_http_serve(&cfg, on_req, NULL);
  if (rc == -2) return 2;
  return rc == 0 ? 0 : 1;
}
