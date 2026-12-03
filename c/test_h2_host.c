/* Allocation failures in the HTTP/2 host. MURO_H2_TEST_HOOKS is set
   only on the host object this file links. A failure must queue
   GOAWAY INTERNAL_ERROR and leave nothing allocated after free. */

#include "host_h2.h"

#include <stdio.h>
#include <string.h>

static unsigned long checks;
static int failures;

#define CHECK(cond, ...)                                                  \
  do {                                                                    \
    checks++;                                                             \
    if (!(cond)) {                                                        \
      failures++;                                                         \
      if (failures <= 40) {                                               \
        fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);              \
        fprintf(stderr, __VA_ARGS__);                                     \
        fputc('\n', stderr);                                              \
      }                                                                   \
    }                                                                     \
  } while (0)

static const uint8_t PREFACE[] = "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n";

static int handle(const MuroHttpRequest *req, MuroHttpResponse *resp, void *user) {
  (void)req;
  (void)user;
  resp->status = 200;
  resp->headers = "content-type: text/plain\r\n";
  resp->headers_len = strlen(resp->headers);
  resp->body = (const uint8_t *)"hello\n";
  resp->body_len = 6;
  return 0;
}

static size_t put_frame(uint8_t *d, size_t cap, uint8_t ty, uint8_t flags, uint32_t sid,
                        const uint8_t *p, size_t n) {
  size_t i;
  if (n > 0xffffffu || 9 + n > cap) return 0;
  d[0] = (uint8_t)(n >> 16);
  d[1] = (uint8_t)(n >> 8);
  d[2] = (uint8_t)n;
  d[3] = ty;
  d[4] = flags;
  d[5] = (uint8_t)(sid >> 24);
  d[6] = (uint8_t)(sid >> 16);
  d[7] = (uint8_t)(sid >> 8);
  d[8] = (uint8_t)sid;
  for (i = 0; i < n; i++) d[9 + i] = p[i];
  return 9 + n;
}

static int goaway_code(const uint8_t *p, size_t n, uint32_t *code) {
  size_t i = 0;
  int saw = 0;
  while (i + 9 <= n) {
    size_t len = ((size_t)p[i] << 16) | ((size_t)p[i + 1] << 8) | (size_t)p[i + 2];
    if (i + 9 + len > n) return saw;
    if (p[i + 3] == 7 && len >= 8) {
      size_t o = i + 9;
      *code = ((uint32_t)p[o + 4] << 24) | ((uint32_t)p[o + 5] << 16) | ((uint32_t)p[o + 6] << 8) |
              (uint32_t)p[o + 7];
      saw = 1;
    }
    i += 9 + len;
  }
  return saw;
}

static int headers_on(const uint8_t *p, size_t n, uint32_t sid) {
  size_t i = 0;
  while (i + 9 <= n) {
    size_t len = ((size_t)p[i] << 16) | ((size_t)p[i + 1] << 8) | (size_t)p[i + 2];
    uint32_t id;
    if (i + 9 + len > n) return 0;
    id = ((uint32_t)p[i + 5] << 24) | ((uint32_t)p[i + 6] << 16) | ((uint32_t)p[i + 7] << 8) |
         (uint32_t)p[i + 8];
    if (p[i + 3] == 1 && (id & 0x7fffffffu) == sid) return 1;
    i += 9 + len;
  }
  return 0;
}

static int contains(const uint8_t *p, size_t n, const char *s) {
  size_t m = strlen(s);
  size_t i;
  if (m > n) return 0;
  for (i = 0; i + m <= n; i++) {
    if (memcmp(p + i, s, m) == 0) return 1;
  }
  return 0;
}

/* Indexed GET, https, without-indexing authority, indexed "/". */
static const uint8_t GET_BLOCK[] = {0x82, 0x87, 0x01, 0x09, '1', '2', '7', '.', '0', '.',
                                    '0', '.', '1', 0x84};

/* Incremental :method GET. One dynamic insert. */
static const uint8_t INC_BLOCK[] = {0x42, 0x03, 'G', 'E', 'T'};

/* POST https authority /echo, no dynamic insert. */
static const uint8_t POST_BLOCK[] = {0x83, 0x87, 0x01, 0x09, '1', '2', '7', '.', '0', '.',
                                     '0', '.', '1', 0x04, 0x05, '/', 'e', 'c', 'h', 'o'};

/* Literal without indexing, Huffman name and value "a" (5-bit code
   00011 plus EOS padding 111). The first allocation in decode is the
   Huffman output buffer, not a static-table copy. */
static const uint8_t HUFF_BLOCK[] = {0x00, 0x81, 0x1f, 0x81, 0x1f};

static size_t preface_settings(uint8_t *b, size_t cap) {
  size_t n = 0;
  if (cap < sizeof PREFACE - 1) return 0;
  memcpy(b, PREFACE, sizeof PREFACE - 1);
  n = sizeof PREFACE - 1;
  return n + put_frame(b + n, cap - n, 4, 0, 0, NULL, 0);
}

static void expect_internal(HostH2 *c, const char *what) {
  const uint8_t *p;
  size_t n = 0;
  uint32_t code = 0;
  p = host_h2_pending(c, &n);
  CHECK(host_h2_closing(c), "%s did not close", what);
  CHECK(!host_h2_want_read(c), "%s still wants read", what);
  CHECK(p && goaway_code(p, n, &code) && code == 2, "%s goaway %u (have frame %d)", what,
        (unsigned)code, p ? 1 : 0);
  CHECK(host_h2_input(c, NULL, 0) < 0, "%s accepted more input", what);
}

static void test_dyn_decode_oom(void) {
  uint8_t b[256];
  size_t n;
  HostH2 *c = host_h2_new(handle, NULL, 1024);
  CHECK(c != NULL, "alloc");
  if (!c) return;
  n = preface_settings(b, sizeof b);
  n += put_frame(b + n, sizeof b - n, 1, 0x05, 1, INC_BLOCK, sizeof INC_BLOCK);
  host_h2_test_fail_dyn(1);
  CHECK(host_h2_input(c, b, n) < 0, "decode oom input");
  expect_internal(c, "decode oom");
  host_h2_free(c);
}

static void test_dyn_encode_oom(void) {
  uint8_t b[256];
  size_t n;
  HostH2 *c = host_h2_new(handle, NULL, 1024);
  CHECK(c != NULL, "alloc");
  if (!c) return;
  n = preface_settings(b, sizeof b);
  n += put_frame(b + n, sizeof b - n, 1, 0x05, 1, GET_BLOCK, sizeof GET_BLOCK);
  host_h2_test_fail_dyn(1);
  CHECK(host_h2_input(c, b, n) < 0, "encode oom input");
  expect_internal(c, "encode oom");
  host_h2_free(c);
}

static void test_body_oom(void) {
  uint8_t b[256];
  size_t n;
  static const uint8_t payload[] = {'h', 'i'};
  HostH2 *c = host_h2_new(handle, NULL, 1024);
  CHECK(c != NULL, "alloc");
  if (!c) return;
  n = preface_settings(b, sizeof b);
  n += put_frame(b + n, sizeof b - n, 1, 0x04, 1, POST_BLOCK, sizeof POST_BLOCK);
  n += put_frame(b + n, sizeof b - n, 0, 0x01, 1, payload, sizeof payload);
  host_h2_test_fail_body(1);
  CHECK(host_h2_input(c, b, n) < 0, "body oom input");
  expect_internal(c, "body oom");
  host_h2_free(c);
}

static void test_body_cap_stays_up(void) {
  uint8_t b[256];
  size_t n;
  static const uint8_t payload[16] = {'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h',
                                      'i', 'j', 'k', 'l', 'm', 'n', 'o', 'p'};
  const uint8_t *p;
  size_t pn = 0;
  uint32_t code = 99;
  HostH2 *c = host_h2_new(handle, NULL, 8);
  CHECK(c != NULL, "alloc");
  if (!c) return;
  n = preface_settings(b, sizeof b);
  n += put_frame(b + n, sizeof b - n, 1, 0x04, 1, POST_BLOCK, sizeof POST_BLOCK);
  n += put_frame(b + n, sizeof b - n, 0, 0x01, 1, payload, sizeof payload);
  CHECK(host_h2_input(c, b, n) == 0, "over max closed the connection");
  CHECK(!host_h2_closing(c), "over max set closing");
  p = host_h2_pending(c, &pn);
  CHECK(p && contains(p, pn, "413"), "missing 413");
  CHECK(!(p && goaway_code(p, pn, &code)), "over max sent goaway %u", (unsigned)code);
  n = put_frame(b, sizeof b, 1, 0x05, 3, GET_BLOCK, sizeof GET_BLOCK);
  CHECK(host_h2_input(c, b, n) == 0, "next stream failed");
  p = host_h2_pending(c, &pn);
  CHECK(p && headers_on(p, pn, 3), "no response on stream 3");
  CHECK(!host_h2_closing(c), "next stream closed the connection");
  host_h2_free(c);
}

static void feed_get_oom(void (*fail)(int), int n, const char *what) {
  uint8_t b[256];
  size_t len;
  HostH2 *c = host_h2_new(handle, NULL, 1024);
  CHECK(c != NULL, "alloc");
  if (!c) return;
  len = preface_settings(b, sizeof b);
  len += put_frame(b + len, sizeof b - len, 1, 0x05, 1, GET_BLOCK, sizeof GET_BLOCK);
  fail(n);
  CHECK(host_h2_input(c, b, len) < 0, "%s input", what);
  expect_internal(c, what);
  fail(0);
  host_h2_free(c);
}

static void test_copy_oom(void) {
  /* Indexed :method GET is the first field; take_index copies it. */
  feed_get_oom(host_h2_test_fail_copy, 1, "copy oom");
}

static void test_huff_oom(void) {
  uint8_t b[256];
  size_t n;
  HostH2 *c = host_h2_new(handle, NULL, 1024);
  CHECK(c != NULL, "alloc");
  if (!c) return;
  n = preface_settings(b, sizeof b);
  n += put_frame(b + n, sizeof b - n, 1, 0x05, 1, HUFF_BLOCK, sizeof HUFF_BLOCK);
  host_h2_test_fail_copy(1);
  CHECK(host_h2_input(c, b, n) < 0, "huff oom input");
  expect_internal(c, "huff oom");
  host_h2_test_fail_copy(0);
  host_h2_free(c);
}

static void test_h1_oom(void) {
  feed_get_oom(host_h2_test_fail_h1, 1, "h1 oom");
}

static void test_resp_header_oom(void) {
  feed_get_oom(host_h2_test_fail_resp, 1, "resp header oom");
}

static void test_resp_body_oom(void) {
  /* The handler copies headers first, then the body. n=2 must skip
     the header malloc and fail the body dup, which also frees the
     copied headers. A "fail the next n" hook would stop on the
     header malloc and leave the counter at 1. */
  uint8_t b[256];
  size_t len;
  HostH2 *c = host_h2_new(handle, NULL, 1024);
  CHECK(c != NULL, "alloc");
  if (!c) return;
  len = preface_settings(b, sizeof b);
  len += put_frame(b + len, sizeof b - len, 1, 0x05, 1, GET_BLOCK, sizeof GET_BLOCK);
  host_h2_test_fail_resp(2);
  CHECK(host_h2_input(c, b, len) < 0, "resp body oom input");
  expect_internal(c, "resp body oom");
  CHECK(host_h2_test_fail_resp_left() == 0, "resp body oom stopped on the header copy");
  host_h2_test_fail_resp(0);
  host_h2_free(c);
}

int main(void) {
  test_dyn_decode_oom();
  test_dyn_encode_oom();
  test_body_oom();
  test_body_cap_stays_up();
  test_copy_oom();
  test_huff_oom();
  test_h1_oom();
  test_resp_header_oom();
  test_resp_body_oom();
  if (failures) {
    fprintf(stderr, "%d failed, %lu checks\n", failures, checks);
    return 1;
  }
  printf("ok %lu checks\n", checks);
  return 0;
}
