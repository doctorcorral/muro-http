/* A test server on the HTTP/1.1 core whose handler has a visible side
   effect. Every request bumps one counter, and the response body
   starts with the value it got: "n=1\n", "n=2\n", and so on. A handler
   that runs twice for one request skips a number. GET /big pads the
   body to 3000 bytes so one response is larger than a small write.
   Any other path is the short body. Used by c/test_pipebatch and
   c/test_tls.py. Not for benchmarks. */

#include "muro_http.h"
#ifdef MURO_HTTP_TLS
#include "host_tls.h"
#endif

#include <stdio.h>
#include <string.h>

static unsigned long hits;
static char body[3200];

static int on_req(const MuroHttpRequest *req, MuroHttpResponse *resp, void *user) {
  static const char type[] = "Content-Type: text/plain\r\n";
  int n;
  (void)user;
  hits += 1;
  resp->headers = type;
  resp->headers_len = sizeof type - 1;
  if (!(req->method.n == 3 && memcmp(req->method.p, "GET", 3) == 0)) {
    resp->status = 405;
    resp->reason = "Method Not Allowed";
    resp->reason_len = 18;
    resp->body = (const uint8_t *)"method\n";
    resp->body_len = 7;
    return 0;
  }
  n = snprintf(body, sizeof body, "n=%lu\n", hits);
  if (req->path.n == 4 && memcmp(req->path.p, "/big", 4) == 0) {
    memset(body + n, 'x', 3000 - (size_t)n - 1);
    body[2999] = '\n';
    n = 3000;
  }
  resp->status = 200;
  resp->reason = "OK";
  resp->reason_len = 2;
  resp->body = (const uint8_t *)body;
  resp->body_len = (size_t)n;
  return 0;
}

int main(int argc, char **argv) {
  MuroHttpConfig cfg;
  int rc;
  muro_http_config_init(&cfg);
  cfg.name = "muro-count";
  rc = muro_http_config_parse(&cfg, argc, argv);
  if (rc > 0) return 0;
  if (rc < 0) return 2;
#ifdef MURO_HTTP_TLS
  if (muro_http_tls_attach(&cfg) < 0) return 2;
#endif
  rc = muro_http_serve(&cfg, on_req, NULL);
  if (rc == -2) return 2;
  return rc == 0 ? 0 : 1;
}
