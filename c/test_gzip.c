/* Accept-Encoding negotiation and gzip config. The wire cases live
   in c/test_gzip.py. This file checks the parser, the flags, and one
   in-process rewrite so a broken compressor fails without a socket. */

#include "host_gzip.h"
#include "muro_http.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

static int failures;
static int checks;

static void expect(int cond, const char *msg) {
  checks++;
  if (cond) return;
  fprintf(stderr, "FAIL %s\n", msg);
  failures++;
}

static int acc(const char *s) {
  if (!s) return host_gzip_accepts(NULL, 0);
  return host_gzip_accepts((const uint8_t *)s, strlen(s));
}

static int gunzip(const uint8_t *z, size_t zn, uint8_t *dst, size_t cap, size_t *out) {
  z_stream s;
  int rc;
  memset(&s, 0, sizeof s);
  if (inflateInit2(&s, 15 + 16) != Z_OK) return -1;
  s.next_in = (Bytef *)z;
  s.avail_in = (uInt)zn;
  s.next_out = dst;
  s.avail_out = (uInt)cap;
  rc = inflate(&s, Z_FINISH);
  *out = cap - (size_t)s.avail_out;
  inflateEnd(&s);
  return rc == Z_STREAM_END ? 0 : -1;
}

static int header_has(const MuroHttpResponse *resp, const char *line) {
  size_t n;
  size_t i;
  if (!resp->headers || !line) return 0;
  n = strlen(line);
  if (resp->headers_len < n) return 0;
  for (i = 0; i + n <= resp->headers_len; i++) {
    if (memcmp(resp->headers + i, line, n) == 0) return 1;
  }
  return 0;
}

static void check_table(void) {
  char junk[4096];
  expect(acc("gzip") == 1, "gzip");
  expect(acc("GZIP") == 1, "GZIP");
  expect(acc("x-gzip") == 1, "x-gzip");
  expect(acc("gzip, br") == 1, "gzip, br");
  expect(acc("br, gzip;q=0.5") == 1, "br, gzip;q=0.5");
  expect(acc("gzip;q=0") == 0, "gzip;q=0");
  expect(acc("gzip;q=0.000") == 0, "gzip;q=0.000");
  expect(acc("gzip;q=0.001") == 1, "gzip;q=0.001");
  expect(acc("gzip ; q = 0.8") == 1, "ows around equals");
  expect(acc("gzip ; q=0.8") == 1, "ows around semicolon");
  expect(acc("gzip;q=1.0") == 1, "q=1.0");
  expect(acc("gzip;q=1.") == 1, "q=1.");
  expect(acc("gzip;q=1.000") == 1, "q=1.000");
  expect(acc("gzip;q=1.001") == 0, "q=1.001");
  expect(acc("gzip;q=") == 0, "q empty");
  expect(acc("gzip;Q=0.8") == 1, "Q case");
  expect(acc("*") == 1, "star");
  expect(acc("*;q=0") == 0, "star q=0");
  expect(acc("gzip;q=0, *") == 0, "explicit zero beats star");
  expect(acc("*;q=0, gzip") == 1, "gzip after star zero");
  expect(acc("identity") == 0, "identity");
  expect(acc("identity;q=0") == 0, "identity q=0");
  expect(acc("br") == 0, "br");
  expect(acc("") == 0, "empty");
  expect(acc(NULL) == 0, "null");
  expect(acc("gzip;q=0.5;foo=bar") == 1, "extra param");
  expect(acc("gzip;q=0, gzip;q=0.5") == 1, "max q");
  expect(acc("x-gzip;q=0, *") == 0, "x-gzip zero beats star");
  expect(acc("gzip;q=1.001, *") == 1, "invalid q is not a listing");
  expect(acc("gzip;q=0.") == 0, "q=0.");
  memset(junk, 'Z', sizeof junk);
  expect(host_gzip_accepts((const uint8_t *)junk, sizeof junk) == 0, "4KiB junk");
}

static int arg1(MuroHttpConfig *cfg, const char *flag, const char *val) {
  char *av[4];
  int idx = 1;
  int argc = val ? 3 : 2;
  av[0] = "t";
  av[1] = (char *)flag;
  av[2] = (char *)val;
  av[3] = NULL;
  return muro_http_config_arg(cfg, &idx, argc, av);
}

static void check_config(void) {
  MuroHttpConfig cfg;
  char *usage = NULL;
  size_t usage_n = 0;
  FILE *mem;
  char *av[8];
  unsetenv("MURO_HTTP_GZIP");
  unsetenv("MURO_HTTP_GZIP_MIN_BYTES");
  unsetenv("MURO_HTTP_GZIP_LEVEL");
  muro_http_config_init(&cfg);
  expect(cfg.gzip == 0, "default off");
  expect(cfg.gzip_min_bytes == 256, "default min");
  expect(cfg.gzip_level == 1, "default level");
  expect(arg1(&cfg, "--gzip", NULL) == 1 && cfg.gzip == 1, "flag gzip");
  {
    char *one[] = {"t", "--gzip", "--port", "9"};
    int idx = 1;
    muro_http_config_init(&cfg);
    expect(muro_http_config_arg(&cfg, &idx, 4, one) == 1 && idx == 1 && cfg.gzip == 1,
           "gzip does not consume the next argument");
  }
  muro_http_config_init(&cfg);
  expect(arg1(&cfg, "--gzip-min-bytes", "0") == 1 && cfg.gzip_min_bytes == 0, "min 0");
  expect(arg1(&cfg, "--gzip-min-bytes", "1000") == 1 && cfg.gzip_min_bytes == 1000, "min 1000");
  expect(arg1(&cfg, "--gzip-min-bytes", "-1") == -1, "min negative");
  expect(arg1(&cfg, "--gzip-level", "9") == 1 && cfg.gzip_level == 9, "level 9");
  expect(arg1(&cfg, "--gzip-level", "1") == 1 && cfg.gzip_level == 1, "level 1");
  expect(arg1(&cfg, "--gzip-level", "0") == -1, "level 0");
  expect(arg1(&cfg, "--gzip-level", "10") == -1, "level 10");
  expect(arg1(&cfg, "--gzip-level", "x") == -1, "level junk");
  expect(arg1(&cfg, "--gzip-level", NULL) == -1, "level missing");
  setenv("MURO_HTTP_GZIP", "1", 1);
  setenv("MURO_HTTP_GZIP_MIN_BYTES", "1000", 1);
  setenv("MURO_HTTP_GZIP_LEVEL", "6", 1);
  muro_http_config_init(&cfg);
  expect(muro_http_config_env(&cfg) == 0 && cfg.gzip == 1 && cfg.gzip_min_bytes == 1000 &&
             cfg.gzip_level == 6,
         "env values");
  setenv("MURO_HTTP_GZIP", "0", 1);
  muro_http_config_init(&cfg);
  expect(muro_http_config_env(&cfg) == 0 && cfg.gzip == 0, "env zero");
  setenv("MURO_HTTP_GZIP", "true", 1);
  muro_http_config_init(&cfg);
  expect(muro_http_config_env(&cfg) == -1, "env true");
  setenv("MURO_HTTP_GZIP", "", 1);
  muro_http_config_init(&cfg);
  expect(muro_http_config_env(&cfg) == -1, "env empty");
  setenv("MURO_HTTP_GZIP", "2", 1);
  muro_http_config_init(&cfg);
  expect(muro_http_config_env(&cfg) == -1, "env two");
  setenv("MURO_HTTP_GZIP", "on", 1);
  muro_http_config_init(&cfg);
  expect(muro_http_config_env(&cfg) == -1, "env on");
  setenv("MURO_HTTP_GZIP_LEVEL", "0", 1);
  setenv("MURO_HTTP_GZIP", "1", 1);
  muro_http_config_init(&cfg);
  expect(muro_http_config_env(&cfg) == -1, "env level 0");
  unsetenv("MURO_HTTP_GZIP");
  unsetenv("MURO_HTTP_GZIP_MIN_BYTES");
  unsetenv("MURO_HTTP_GZIP_LEVEL");
  setenv("MURO_HTTP_GZIP", "0", 1);
  av[0] = "t";
  av[1] = "--gzip";
  av[2] = "--gzip-min-bytes";
  av[3] = "50";
  av[4] = "--gzip-level";
  av[5] = "4";
  av[6] = NULL;
  muro_http_config_init(&cfg);
  expect(muro_http_config_parse(&cfg, 6, av) == 0 && cfg.gzip == 1 && cfg.gzip_min_bytes == 50 &&
             cfg.gzip_level == 4,
         "flag overrides env");
  unsetenv("MURO_HTTP_GZIP");
  muro_http_config_init(&cfg);
  mem = open_memstream(&usage, &usage_n);
  expect(mem != NULL, "usage stream");
  if (mem) {
    muro_http_config_usage(mem, &cfg);
    fclose(mem);
    expect(usage && strstr(usage, "  --gzip ") != NULL, "usage gzip");
    expect(usage && strstr(usage, "--gzip-min-bytes") != NULL, "usage min");
    expect(usage && strstr(usage, "--gzip-level") != NULL, "usage level");
    expect(usage && strstr(usage, "MURO_HTTP_GZIP") != NULL, "usage env");
    expect(usage && strstr(usage, "MURO_HTTP_GZIP_MIN_BYTES") != NULL, "usage env min");
    expect(usage && strstr(usage, "MURO_HTTP_GZIP_LEVEL") != NULL, "usage env level");
    free(usage);
  }
}

static void fill_req(MuroHttpRequest *req, const char *raw) {
  memset(req, 0, sizeof *req);
  req->buf = (const uint8_t *)raw;
  req->buf_n = strlen(raw);
}

static void check_apply(void) {
  MuroHttpConfig cfg;
  MuroHttpRequest req;
  MuroHttpResponse resp;
  static const char type[] = "Content-Type: application/json\r\n";
  static const char strong[] = "Content-Type: application/json\r\nETag: \"gz\"\r\n";
  static const char weak[] = "Content-Type: application/json\r\nETag: W/\"gz\"\r\n";
  static const char two[] =
      "GET /gz/256 HTTP/1.1\r\nHost: t\r\nAccept-Encoding: br\r\nAccept-Encoding: gzip\r\n\r\n";
  static const char none[] = "GET /gz/256 HTTP/1.1\r\nHost: t\r\n\r\n";
  static const char zero[] = "GET /gz/256 HTTP/1.1\r\nHost: t\r\nAccept-Encoding: gzip;q=0\r\n\r\n";
  uint8_t body[256];
  uint8_t plain[256];
  size_t pn = 0;
  memset(body, 'a', sizeof body);
  muro_http_config_init(&cfg);
  cfg.gzip = 1;
  expect(host_gzip_install(&cfg) == 0, "install");
  fill_req(&req, two);
  memset(&resp, 0, sizeof resp);
  resp.status = 200;
  resp.reason = "OK";
  resp.reason_len = 2;
  resp.headers = type;
  resp.headers_len = sizeof type - 1;
  resp.body = body;
  resp.body_len = sizeof body;
  host_gzip_apply(&req, &resp, 0, 69632);
  expect(header_has(&resp, "Content-Encoding: gzip\r\n"), "apply encoding");
  expect(header_has(&resp, "Vary: Accept-Encoding\r\n"), "apply vary");
  expect(header_has(&resp, "Content-Type: application/json\r\n"), "apply type");
  expect(resp.body_len > 0 && resp.body_len < sizeof body, "apply smaller");
  expect(gunzip(resp.body, resp.body_len, plain, sizeof plain, &pn) == 0 && pn == sizeof body &&
             memcmp(plain, body, sizeof body) == 0,
         "apply round trip");
  fill_req(&req, none);
  memset(&resp, 0, sizeof resp);
  resp.status = 200;
  resp.reason = "OK";
  resp.reason_len = 2;
  resp.headers = type;
  resp.headers_len = sizeof type - 1;
  resp.body = body;
  resp.body_len = sizeof body;
  host_gzip_apply(&req, &resp, 0, 69632);
  expect(!header_has(&resp, "Content-Encoding:"), "absent encoding");
  expect(header_has(&resp, "Vary: Accept-Encoding\r\n"), "absent vary");
  expect(resp.body == body && resp.body_len == sizeof body, "absent body");
  fill_req(&req, zero);
  memset(&resp, 0, sizeof resp);
  resp.status = 200;
  resp.reason = "OK";
  resp.reason_len = 2;
  resp.headers = strong;
  resp.headers_len = sizeof strong - 1;
  resp.body = body;
  resp.body_len = sizeof body;
  host_gzip_apply(&req, &resp, 1, 69632);
  expect(!header_has(&resp, "Content-Encoding:"), "head encoding");
  expect(header_has(&resp, "Vary: Accept-Encoding\r\n"), "head vary");
  expect(header_has(&resp, "ETag: \"gz\"\r\n"), "head etag stays strong");
  expect(resp.body == body, "head body");
  fill_req(&req, two);
  memset(&resp, 0, sizeof resp);
  resp.status = 200;
  resp.reason = "OK";
  resp.reason_len = 2;
  resp.headers = strong;
  resp.headers_len = sizeof strong - 1;
  resp.body = body;
  resp.body_len = sizeof body;
  host_gzip_apply(&req, &resp, 0, 69632);
  expect(header_has(&resp, "ETag: W/\"gz\"\r\n"), "strong becomes weak");
  expect(!header_has(&resp, "ETag: \"gz\"\r\n"), "strong form gone");
  memset(&resp, 0, sizeof resp);
  resp.status = 200;
  resp.reason = "OK";
  resp.reason_len = 2;
  resp.headers = weak;
  resp.headers_len = sizeof weak - 1;
  resp.body = body;
  resp.body_len = sizeof body;
  host_gzip_apply(&req, &resp, 0, 69632);
  expect(header_has(&resp, "ETag: W/\"gz\"\r\n"), "weak stays");
  expect(!header_has(&resp, "ETag: W/W/"), "weak not doubled");
  host_gzip_shutdown();
  muro_http_config_init(&cfg);
  expect(host_gzip_install(&cfg) == 0, "install off");
  fill_req(&req, two);
  memset(&resp, 0, sizeof resp);
  resp.status = 200;
  resp.reason = "OK";
  resp.reason_len = 2;
  resp.headers = type;
  resp.headers_len = sizeof type - 1;
  resp.body = body;
  resp.body_len = sizeof body;
  host_gzip_apply(&req, &resp, 0, 69632);
  expect(resp.body == body && resp.headers == type, "off leaves the response");
  host_gzip_shutdown();
}

int main(void) {
  check_table();
  check_config();
  check_apply();
  if (failures) {
    fprintf(stderr, "%d failures in %d checks\n", failures, checks);
    return 1;
  }
  printf("ok %d\n", checks);
  return 0;
}
