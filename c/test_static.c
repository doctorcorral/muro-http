/* Unit tests for the static server's pure helpers. No sockets. */

#include "static_http.h"

#include <stdio.h>
#include <string.h>

static int failures;
static int checks;

static void expect(int cond, const char *name) {
  checks += 1;
  if (cond) return;
  fprintf(stderr, "FAIL %s\n", name);
  failures += 1;
}

static int rel_is(const char *path, int want, const char *rel) {
  char out[4096];
  int rc = static_safe_rel((const uint8_t *)path, strlen(path), out, sizeof out);
  if (rc != want) return 0;
  if (want != 0) return 1;
  return strcmp(out, rel) == 0;
}

static void test_path(void) {
  char big[9000];
  uint8_t raw[16];
  char out[32];
  size_t n = 0;
  expect(rel_is("/static/reset.css", 0, "reset.css"), "plain");
  expect(rel_is("/static/a/b.txt", 0, "a/b.txt"), "nested");
  expect(rel_is("/static/a%20b.txt", 0, "a b.txt"), "space");
  expect(rel_is("/static/caf%C3%A9.txt", 0, "caf\xC3\xA9.txt"), "utf8");
  expect(rel_is("/static/%252e%252e", 0, "%2e%2e"), "double");
  expect(rel_is("/static", 404, NULL), "bare");
  expect(rel_is("/static/", 404, NULL), "slash");
  expect(rel_is("/Static/a", 404, NULL), "case");
  expect(rel_is("/etc/passwd", 404, NULL), "other");
  expect(rel_is("//etc/passwd", 404, NULL), "double-slash-root");
  expect(rel_is("/static/../x", 404, NULL), "dotdot");
  expect(rel_is("/static/%2e%2e", 404, NULL), "enc-dotdot");
  expect(rel_is("/static/%2E%2E", 404, NULL), "enc-dotdot-upper");
  expect(rel_is("/static/..%2f", 404, NULL), "dotdot-slash");
  expect(rel_is("/static/%2e%2e%2f", 404, NULL), "enc-dotdot-slash");
  expect(rel_is("/static/%2e%2e%2fx", 404, NULL), "enc-traversal");
  expect(rel_is("/static/foo/../../etc/passwd", 404, NULL), "nested-dotdot");
  expect(rel_is("/static/./a", 404, NULL), "dot-seg");
  expect(rel_is("/static/%2e", 404, NULL), "enc-dot");
  expect(rel_is("/static/....//", 404, NULL), "empty-seg");
  expect(rel_is("/static/foo//bar", 404, NULL), "double-slash");
  expect(rel_is("/static/foo\\bar", 404, NULL), "backslash");
  expect(rel_is("/static/%5cetc", 404, NULL), "enc-backslash");
  expect(rel_is("/static/%2fetc", 404, NULL), "enc-slash");
  expect(rel_is("/static/%2Fetc", 404, NULL), "enc-slash-upper");
  expect(rel_is("/static/foo%2fbar", 404, NULL), "enc-slash-mid");
  expect(rel_is("/static/.hidden", 404, NULL), "dotfile");
  expect(rel_is("/static/a/.b", 404, NULL), "nested-dotfile");
  expect(rel_is("/static/app.js.br", 404, NULL), "direct-br");
  expect(rel_is("/static/app.js.gz", 404, NULL), "direct-gz");
  expect(rel_is("/static/dir/app.js.br", 404, NULL), "nested-br");
  expect(rel_is("/static/%", 400, NULL), "pct-short");
  expect(rel_is("/static/%4", 400, NULL), "pct-one");
  expect(rel_is("/static/%zz", 400, NULL), "pct-bad");
  expect(rel_is("/static/%00", 400, NULL), "pct-nul");
  expect(rel_is("/static/a%00b", 400, NULL), "pct-nul-mid");
  expect(static_pct_decode((const uint8_t *)"a%2f", 4, (uint8_t *)out, sizeof out, &n) == 0 && n == 2 &&
             out[0] == 'a' && out[1] == '/',
         "decode-once");
  expect(static_pct_decode((const uint8_t *)"%", 1, (uint8_t *)out, sizeof out, &n) < 0, "decode-short");
  raw[0] = '/';
  memcpy(raw + 1, "static/a", 8);
  raw[9] = 0;
  raw[10] = 'b';
  expect(static_safe_rel(raw, 11, out, sizeof out) == 400, "raw-nul");
  memset(big, 'a', sizeof big);
  memcpy(big, "/static/", 8);
  big[sizeof big - 1] = 0;
  expect(static_safe_rel((const uint8_t *)big, sizeof big - 1, out, sizeof out) == 400, "overlong");
  expect(static_content_type("reset.css") && strcmp(static_content_type("reset.css"), "text/css") == 0, "css");
  expect(strcmp(static_content_type("app.js"), "text/javascript") == 0, "js");
  expect(strcmp(static_content_type("a.HTML"), "text/html; charset=utf-8") == 0, "html");
  expect(strcmp(static_content_type("manifest.json"), "application/json") == 0, "json");
  expect(strcmp(static_content_type("logo.svg"), "image/svg+xml") == 0, "svg");
  expect(strcmp(static_content_type("hero.webp"), "image/webp") == 0, "webp");
  expect(strcmp(static_content_type("bold.woff2"), "font/woff2") == 0, "woff2");
  expect(strcmp(static_content_type("a.png"), "image/png") == 0, "png");
  expect(strcmp(static_content_type("a.jpeg"), "image/jpeg") == 0, "jpeg");
  expect(strcmp(static_content_type("a.jpg"), "image/jpeg") == 0, "jpg");
  expect(strcmp(static_content_type("a.gif"), "image/gif") == 0, "gif");
  expect(strcmp(static_content_type("a.ico"), "image/x-icon") == 0, "ico");
  expect(strcmp(static_content_type("a.txt"), "text/plain; charset=utf-8") == 0, "txt");
  expect(strcmp(static_content_type("a.xml"), "application/xml") == 0, "xml");
  expect(strcmp(static_content_type("a.woff"), "font/woff") == 0, "woff");
  expect(strcmp(static_content_type("a.map"), "application/json") == 0, "map");
  expect(strcmp(static_content_type("a.wasm"), "application/wasm") == 0, "wasm");
  expect(strcmp(static_content_type("a.pdf"), "application/pdf") == 0, "pdf");
  expect(strcmp(static_content_type("a.bin"), "application/octet-stream") == 0, "bin");
  expect(strcmp(static_content_type("noext"), "application/octet-stream") == 0, "noext");
  expect(static_is_precompressed_name("app.js.br") == 1, "is-br");
  expect(static_is_precompressed_name("app.js") == 0, "is-not");
}

static void test_ae(void) {
  int br, gz, id, star;
  const char *arena = "br;q=1, gzip;q=0.8";
  expect(static_parse_accept_encoding((const uint8_t *)arena, strlen(arena), &br, &gz, &id, &star) == 0, "ae-ok");
  expect(br == 1000 && gz == 800 && id < 0 && star < 0, "ae-q");
  expect(static_choose_coding(1, br, gz, id, star, 1, 1) == ST_CODING_BR, "prefer-br");
  /* Unlisted identity has implicit q=1, so it beats a lower sibling q. */
  expect(static_choose_coding(1, 800, 800, -1, -1, 1, 1) == ST_CODING_IDENTITY, "implicit-id-wins");
  expect(static_choose_coding(1, 500, 500, 500, -1, 1, 1) == ST_CODING_BR, "tie-all-br");
  expect(static_choose_coding(1, 500, 500, 100, -1, 1, 1) == ST_CODING_BR, "tie-br");
  expect(static_choose_coding(1, 100, 800, 100, -1, 1, 1) == ST_CODING_GZIP, "gzip-higher");
  expect(static_choose_coding(1, 1000, 800, 100, -1, 0, 1) == ST_CODING_GZIP, "br-missing");
  expect(static_choose_coding(1, -1, 800, 800, -1, 0, 1) == ST_CODING_GZIP, "tie-gz-id");
  expect(static_choose_coding(1, 800, -1, 800, -1, 1, 0) == ST_CODING_BR, "tie-br-id");
  expect(static_choose_coding(1, 0, 0, -1, -1, 1, 1) == ST_CODING_IDENTITY, "q0-identity");
  expect(static_choose_coding(1, -1, -1, 0, -1, 0, 0) == ST_CODING_NONE, "identity-q0");
  expect(static_choose_coding(1, 0, 0, 0, -1, 1, 1) == ST_CODING_NONE, "all-q0");
  expect(static_choose_coding(1, 1000, -1, -1, 0, 1, 1) == ST_CODING_BR, "star-q0-br");
  expect(static_choose_coding(1, -1, -1, -1, 0, 1, 1) == ST_CODING_NONE, "star-q0");
  expect(static_choose_coding(1, -1, -1, 1000, 0, 0, 0) == ST_CODING_IDENTITY, "identity-beats-star");
  expect(static_choose_coding(0, 1000, 1000, -1, -1, 1, 1) == ST_CODING_IDENTITY, "absent");
  expect(static_choose_coding(1, -1, -1, -1, 1000, 1, 1) == ST_CODING_BR, "star-both");
  expect(static_parse_accept_encoding((const uint8_t *)"identity;q=1, br;q=0.5",
                                        strlen("identity;q=1, br;q=0.5"), &br, &gz, &id, &star) == 0 &&
             id == 1000 && br == 500,
         "parse-id-1-br-0.5");
  expect(static_choose_coding(1, br, gz, id, star, 1, 1) == ST_CODING_IDENTITY, "id-1-br-0.5");
  expect(static_parse_accept_encoding((const uint8_t *)"identity;q=0.9, gzip;q=0.2",
                                        strlen("identity;q=0.9, gzip;q=0.2"), &br, &gz, &id, &star) == 0 &&
             id == 900 && gz == 200,
         "parse-id-0.9-gz-0.2");
  expect(static_choose_coding(1, br, gz, id, star, 1, 1) == ST_CODING_IDENTITY, "id-0.9-gz-0.2");
  expect(static_parse_accept_encoding((const uint8_t *)"*;q=0.3", 7, &br, &gz, &id, &star) == 0 &&
             star == 300 && id < 0,
         "parse-star-0.3");
  expect(static_choose_coding(1, br, gz, id, star, 1, 1) == ST_CODING_BR, "star-0.3-br");
  expect(static_choose_coding(1, br, gz, id, star, 0, 0) == ST_CODING_IDENTITY, "star-0.3-id");
  expect(static_parse_accept_encoding((const uint8_t *)"GZip;q=0.5, BR", strlen("GZip;q=0.5, BR"), &br, &gz,
                                        &id, &star) == 0 &&
             gz == 500 && br == 1000,
         "case");
  expect(static_parse_accept_encoding((const uint8_t *)"br; q=1", 7, &br, &gz, &id, &star) == 0 && br == 1000,
         "ows");
  expect(static_parse_accept_encoding((const uint8_t *)"br;q=1.000", 10, &br, &gz, &id, &star) == 0 && br == 1000,
         "q-one");
  expect(static_parse_accept_encoding((const uint8_t *)"gzip;q=0.800", 12, &br, &gz, &id, &star) == 0 && gz == 800,
         "q-frac");
  expect(static_parse_accept_encoding((const uint8_t *)"br;q=2", 6, &br, &gz, &id, &star) < 0, "q-bad");
  expect(static_parse_accept_encoding((const uint8_t *)"br;q=1.0001", 11, &br, &gz, &id, &star) < 0, "q-long");
  expect(static_parse_accept_encoding((const uint8_t *)";;;", 3, &br, &gz, &id, &star) < 0, "junk");
  expect(static_parse_accept_encoding((const uint8_t *)"", 0, &br, &gz, &id, &star) == 0 && br < 0, "empty");
  expect(static_parse_accept_encoding((const uint8_t *)"identity;q=0", 12, &br, &gz, &id, &star) == 0 && id == 0,
         "id0");
}

static void test_range(void) {
  uint64_t a = 0, b = 0;
  expect(static_parse_range((const uint8_t *)"bytes=0-1", 9, 10, &a, &b) == 1 && a == 0 && b == 1, "closed");
  expect(static_parse_range((const uint8_t *)"bytes=0-", 8, 10, &a, &b) == 1 && a == 0 && b == 9, "open");
  expect(static_parse_range((const uint8_t *)"bytes=-2", 8, 10, &a, &b) == 1 && a == 8 && b == 9, "suffix");
  expect(static_parse_range((const uint8_t *)"bytes=-20", 9, 10, &a, &b) == 1 && a == 0 && b == 9, "suffix-all");
  expect(static_parse_range((const uint8_t *)"bytes=0-100", 11, 10, &a, &b) == 1 && a == 0 && b == 9, "clamp");
  expect(static_parse_range((const uint8_t *)"bytes=10-", 9, 10, &a, &b) == 2, "past");
  expect(static_parse_range((const uint8_t *)"bytes=5-3", 9, 10, &a, &b) == 0, "inverted");
  expect(static_parse_range((const uint8_t *)"bytes=0-1,5-6", 13, 10, &a, &b) == 0, "multi");
  expect(static_parse_range((const uint8_t *)"items=0-1", 9, 10, &a, &b) == 0, "unit");
  expect(static_parse_range((const uint8_t *)"bytes=", 6, 10, &a, &b) == 0, "empty");
  expect(static_parse_range((const uint8_t *)"bytes=-0", 8, 10, &a, &b) == 2, "suffix-zero");
  expect(static_parse_range(NULL, 0, 10, &a, &b) == 0, "absent");
  expect(static_parse_range((const uint8_t *)"bytes=0-", 8, 0, &a, &b) == 2, "zero-open");
  expect(static_parse_range((const uint8_t *)"bytes=-1", 8, 0, &a, &b) == 2, "zero-suffix");
  expect(static_parse_range((const uint8_t *)"bytes=0-0", 9, 1, &a, &b) == 1 && a == 0 && b == 0, "one");
  expect(static_parse_range((const uint8_t *)"Bytes=0-0", 9, 4, &a, &b) == 1 && a == 0 && b == 0, "unit-case");
}

static void test_date(void) {
  time_t t = 0;
  time_t u = 0;
  char buf[30];
  const char *imf = "Sun, 06 Nov 1994 08:49:37 GMT";
  const char *rfc = "Sunday, 06-Nov-94 08:49:37 GMT";
  const char *asc = "Sun Nov  6 08:49:37 1994";
  expect(static_http_date_parse((const uint8_t *)imf, strlen(imf), &t) == 0, "imf");
  expect(static_http_date_parse((const uint8_t *)rfc, strlen(rfc), &u) == 0 && u == t, "rfc850");
  expect(static_http_date_parse((const uint8_t *)asc, strlen(asc), &u) == 0 && u == t, "asctime");
  expect(static_http_date_format(t, buf) == 0 && strcmp(buf, imf) == 0, "format");
  expect(static_http_date_parse((const uint8_t *)"Sun, 06 Nov 1994 08:49:37 GMT", 28, &t) < 0, "short");
  expect(static_http_date_parse((const uint8_t *)"Mon, 06 Nov 1994 08:49:37 GMT", 29, &t) < 0, "bad-wday");
  expect(static_http_date_parse((const uint8_t *)"not a date", 10, &t) < 0, "junk-date");
  expect(static_http_date_parse((const uint8_t *)"Sun, 31 Nov 1994 08:49:37 GMT", 29, &t) < 0, "bad-day");
}

static void test_etag(void) {
  char a[80], b[80], c[80];
  int star = 0, valid = 0;
  int n;
  const char *list;
  n = static_etag_format(1, 2, 3, 4, ST_CODING_IDENTITY, a, sizeof a);
  expect(n > 2 && a[0] == '"' && a[n - 1] == '"', "shape");
  expect(static_etag_format(1, 2, 3, 4, ST_CODING_BR, b, sizeof b) > 0 && strcmp(a, b) != 0, "br-diff");
  expect(static_etag_format(1, 2, 3, 4, ST_CODING_GZIP, c, sizeof c) > 0 && strcmp(a, c) != 0 && strcmp(b, c) != 0,
         "gz-diff");
  expect(static_etag_format(1, 9, 3, 4, ST_CODING_IDENTITY, b, sizeof b) > 0 && strcmp(a, b) != 0, "ino-diff");
  expect(static_etag_format(9, 2, 3, 4, ST_CODING_IDENTITY, b, sizeof b) > 0 && strcmp(a, b) != 0, "dev-diff");
  expect(static_etag_format(1, 2, 3, 4, ST_CODING_IDENTITY, b, sizeof b) > 0 && strcmp(a, b) == 0, "stable");
  expect(strstr(a, "-br") == NULL && strstr(static_etag_format(1, 2, 3, 4, ST_CODING_BR, b, sizeof b) ? b : "", "-br"),
         "suffix");
  expect(static_etag_match((const uint8_t *)a, strlen(a), a, 0, &star, &valid) == 1 && valid && !star, "match");
  expect(static_etag_match((const uint8_t *)"\"nope\"", 6, a, 0, &star, &valid) == 0 && valid && !star, "miss");
  list = a;
  {
    char many[160];
    snprintf(many, sizeof many, "\"no\", %s, \"zz\"", a);
    expect(static_etag_match((const uint8_t *)many, strlen(many), a, 0, &star, &valid) == 1 && valid, "list");
  }
  expect(static_etag_match((const uint8_t *)"*", 1, a, 0, &star, &valid) == 0 && valid && star, "star");
  {
    char weak[96];
    snprintf(weak, sizeof weak, "W/%s", a);
    expect(static_etag_match((const uint8_t *)weak, strlen(weak), a, 1, &star, &valid) == 1 && valid, "weak-ok");
    expect(static_etag_match((const uint8_t *)weak, strlen(weak), a, 0, &star, &valid) == 0 && valid, "weak-strong");
  }
  expect(static_etag_match((const uint8_t *)"\"unterminated", 13, a, 0, &star, &valid) == 0 && !valid, "bad-tag");
  expect(static_etag_match((const uint8_t *)"*, \"x\"", 6, a, 0, &star, &valid) == 0 && !valid, "star-mix");
  (void)list;
}

static uint32_t xorshift(uint32_t *s) {
  uint32_t x = *s;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  *s = x;
  return x;
}

static void test_fuzz(void) {
  uint32_t seed = 0xC0FFEEu;
  int i;
  char rel[512];
  uint8_t buf[256];
  uint8_t dec[256];
  size_t dn = 0;
  for (i = 0; i < 4000; i++) {
    size_t n = xorshift(&seed) % 80;
    size_t k;
    int rc;
    uint64_t a = 9, b = 9;
    int br, gz, id, star, valid, matched;
    time_t t;
    for (k = 0; k < n; k++) buf[k] = (uint8_t)(xorshift(&seed) & 0xff);
    rc = static_pct_decode(buf, n, dec, sizeof dec, &dn);
    if (rc == 0) {
      expect(dn <= sizeof dec, "fuzz-dec-cap");
      for (k = 0; k < dn; k++) expect(dec[k] != 0, "fuzz-dec-nul");
    }
    rc = static_safe_rel(buf, n, rel, sizeof rel);
    expect(rc == 0 || rc == 400 || rc == 404, "fuzz-path-code");
    if (rc == 0) {
      const char *p = rel;
      expect(rel[0] != 0, "fuzz-nonempty");
      while (*p) {
        const char *sl = strchr(p, '/');
        size_t sn = sl ? (size_t)(sl - p) : strlen(p);
        expect(sn > 0 && p[0] != '.', "fuzz-seg");
        expect(!(sn == 2 && p[0] == '.' && p[1] == '.'), "fuzz-dotdot");
        expect(memchr(p, '\\', sn) == NULL, "fuzz-bslash");
        if (!sl) break;
        p = sl + 1;
      }
      expect(!static_is_precompressed_name(rel), "fuzz-pre");
    }
    static_parse_accept_encoding(buf, n, &br, &gz, &id, &star);
    static_choose_coding(i & 1, br, gz, id, star, i & 2, i & 4);
    static_parse_range(buf, n, (uint64_t)(xorshift(&seed) % 1000), &a, &b);
    static_http_date_parse(buf, n, &t);
    matched = static_etag_match(buf, n, "\"abc\"", i & 1, &star, &valid);
    expect(matched == 0 || matched == 1, "fuzz-etag");
    (void)matched;
  }
}

int main(void) {
  test_path();
  test_ae();
  test_range();
  test_date();
  test_etag();
  test_fuzz();
  if (failures) {
    fprintf(stderr, "test_static: %d failed, %d checks\n", failures, checks);
    return 1;
  }
  printf("test_static: %d checks ok\n", checks);
  return 0;
}
