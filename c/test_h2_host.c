/* The HTTP/2 host: allocation failures and the concurrent stream
   limit. MURO_H2_TEST_HOOKS is set only on the host object this file
   links. An allocation failure must queue GOAWAY INTERNAL_ERROR and
   leave nothing allocated after free. */

#include "host_h2.h"
#include "host_date.h"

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
  HostH2 *c = host_h2_new(handle, NULL, 1024, 0);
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
  HostH2 *c = host_h2_new(handle, NULL, 1024, 0);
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
  HostH2 *c = host_h2_new(handle, NULL, 1024, 0);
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
  HostH2 *c = host_h2_new(handle, NULL, 8, 0);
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
  HostH2 *c = host_h2_new(handle, NULL, 1024, 0);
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
  HostH2 *c = host_h2_new(handle, NULL, 1024, 0);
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
  HostH2 *c = host_h2_new(handle, NULL, 1024, 0);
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


/* Value of SETTINGS id in the first non-ACK SETTINGS frame, or -1. */
static long settings_value(const uint8_t *p, size_t n, unsigned id) {
  size_t i = 0;
  while (i + 9 <= n) {
    size_t len = ((size_t)p[i] << 16) | ((size_t)p[i + 1] << 8) | (size_t)p[i + 2];
    if (i + 9 + len > n) return -1;
    if (p[i + 3] == 4 && !(p[i + 4] & 1)) {
      size_t o;
      for (o = i + 9; o + 6 <= i + 9 + len; o += 6) {
        if ((unsigned)((p[o] << 8) | p[o + 1]) == id)
          return (long)(((unsigned long)p[o + 2] << 24) | ((unsigned long)p[o + 3] << 16) |
                        ((unsigned long)p[o + 4] << 8) | (unsigned long)p[o + 5]);
      }
      return -1;
    }
    i += 9 + len;
  }
  return -1;
}

/* RST_STREAM code for sid, or -1 when none was sent. */
static long rst_code(const uint8_t *p, size_t n, uint32_t sid) {
  size_t i = 0;
  while (i + 9 <= n) {
    size_t len = ((size_t)p[i] << 16) | ((size_t)p[i + 1] << 8) | (size_t)p[i + 2];
    uint32_t id;
    if (i + 9 + len > n) return -1;
    id = ((uint32_t)p[i + 5] << 24) | ((uint32_t)p[i + 6] << 16) | ((uint32_t)p[i + 7] << 8) |
         (uint32_t)p[i + 8];
    if (p[i + 3] == 3 && len == 4 && id == sid) {
      return (long)(((unsigned long)p[i + 9] << 24) | ((unsigned long)p[i + 10] << 16) |
                    ((unsigned long)p[i + 11] << 8) | (unsigned long)p[i + 12]);
    }
    i += 9 + len;
  }
  return -1;
}

static void test_streams_advertised(void) {
  static const int want[] = {0, 1, 4, 100, 256};
  size_t k;
  for (k = 0; k < sizeof want / sizeof want[0]; k++) {
    HostH2 *c = host_h2_new(handle, NULL, 1024, want[k]);
    const uint8_t *p;
    size_t n = 0;
    long adv;
    CHECK(c != NULL, "alloc %d", want[k]);
    if (!c) continue;
    p = host_h2_pending(c, &n);
    adv = p ? settings_value(p, n, 3) : -1;
    CHECK(adv == (want[k] ? want[k] : HOST_H2_DEFAULT_STREAMS), "advertised %ld for %d", adv,
          want[k]);
    host_h2_free(c);
  }
  CHECK(HOST_H2_DEFAULT_STREAMS == 100, "default is 100");
}

static void test_streams_range(void) {
  HostH2 *c;
  CHECK(host_h2_new(handle, NULL, 1024, -1) == NULL, "negative accepted");
  CHECK(host_h2_new(handle, NULL, 1024, 257) == NULL, "257 accepted");
  CHECK(host_h2_new(handle, NULL, 1024, 1 << 30) == NULL, "huge accepted");
  c = host_h2_new(handle, NULL, 1024, 1);
  CHECK(c != NULL, "1 refused");
  host_h2_free(c);
  c = host_h2_new(handle, NULL, 1024, HOST_H2_MAX_STREAMS);
  CHECK(c != NULL, "max refused");
  host_h2_free(c);
}

/* max streams opened in one burst are served. The next is refused with
   REFUSED_STREAM, nothing else is reset, and the connection stays up.
   Once the burst has been answered the slots are free again. */
static void test_streams_cap(int max) {
  static uint8_t b[32768];
  HostH2 *c = host_h2_new(handle, NULL, 1024, max);
  const uint8_t *p;
  size_t n = 0, len;
  uint32_t sid;
  uint32_t last = 2 * (uint32_t)max + 1;
  uint32_t i;
  CHECK(c != NULL, "alloc %d", max);
  if (!c) return;
  len = preface_settings(b, sizeof b);
  for (i = 0; i <= (uint32_t)max; i++) {
    sid = 2 * i + 1;
    len += put_frame(b + len, sizeof b - len, 1, 0x05, sid, GET_BLOCK, sizeof GET_BLOCK);
  }
  CHECK(host_h2_input(c, b, len) == 0, "burst of %d closed the connection", max + 1);
  p = host_h2_pending(c, &n);
  CHECK(p != NULL, "no output for %d", max);
  if (p) {
    uint32_t refused = 0, served = 0;
    CHECK(rst_code(p, n, last) == 7, "stream %u rst %ld for cap %d", (unsigned)last,
          rst_code(p, n, last), max);
    for (i = 0; i < (uint32_t)max; i++) {
      sid = 2 * i + 1;
      if (headers_on(p, n, sid)) served++;
      if (rst_code(p, n, sid) >= 0) refused++;
    }
    CHECK(served == (uint32_t)max, "served %u of %d", (unsigned)served, max);
    CHECK(refused == 0, "%u streams under the cap were reset", (unsigned)refused);
    CHECK(!headers_on(p, n, last), "refused stream %u got a response", (unsigned)last);
    CHECK(!host_h2_closing(c), "cap %d queued a goaway", max);
  }
  host_h2_consume(c, n);
  len = put_frame(b, sizeof b, 1, 0x05, last + 2, GET_BLOCK, sizeof GET_BLOCK);
  CHECK(host_h2_input(c, b, len) == 0, "stream after the burst, cap %d", max);
  p = host_h2_pending(c, &n);
  CHECK(p && headers_on(p, n, last + 2) && rst_code(p, n, last + 2) < 0,
        "stream after the burst was not served, cap %d", max);
  host_h2_free(c);
}

/* Header block memos. A repeated block is only taken from the memo
   on the same HPACK table, and a response block only for the same
   status, content-length, date, and header lines. */

static int memo_status = 200;
static const char *memo_body = "hello\n";

/* Answers with the request path as the body, or memo_body when the
   path is "/". */
static int memo_handle(const MuroHttpRequest *req, MuroHttpResponse *resp, void *user) {
  (void)user;
  resp->status = memo_status;
  resp->headers = "content-type: text/plain\r\n";
  resp->headers_len = strlen(resp->headers);
  if (req->path.n == 1) {
    resp->body = (const uint8_t *)memo_body;
    resp->body_len = strlen(memo_body);
  } else {
    resp->body = req->path.p;
    resp->body_len = req->path.n;
  }
  return 0;
}

/* Payload of the first frame of type ty on sid, or NULL. */
static const uint8_t *frame_on(const uint8_t *p, size_t n, uint8_t ty, uint32_t sid, size_t *len_out) {
  size_t i = 0;
  while (i + 9 <= n) {
    size_t len = ((size_t)p[i] << 16) | ((size_t)p[i + 1] << 8) | (size_t)p[i + 2];
    uint32_t id;
    if (i + 9 + len > n) return NULL;
    id = ((uint32_t)p[i + 5] << 24) | ((uint32_t)p[i + 6] << 16) | ((uint32_t)p[i + 7] << 8) |
         (uint32_t)p[i + 8];
    if (p[i + 3] == ty && (id & 0x7fffffffu) == sid) {
      *len_out = len;
      return p + i + 9;
    }
    i += 9 + len;
  }
  return NULL;
}

static int body_is(const uint8_t *p, size_t n, uint32_t sid, const char *want) {
  size_t len = 0;
  const uint8_t *d = frame_on(p, n, 0, sid, &len);
  return d && len == strlen(want) && memcmp(d, want, len) == 0;
}

/* Send one END_STREAM HEADERS block on sid and leave its output in
   out and out_n. The previous output is consumed first. */
static int send_block(HostH2 *c, uint32_t sid, const uint8_t *blk, size_t bn, const uint8_t **out,
                      size_t *out_n) {
  static uint8_t b[4096];
  size_t n = 0;
  int rc;
  (void)host_h2_pending(c, &n);
  host_h2_consume(c, n);
  n = put_frame(b, sizeof b, 1, 0x05, sid, blk, bn);
  rc = host_h2_input(c, b, n);
  *out = host_h2_pending(c, out_n);
  return rc;
}

static HostH2 *memo_conn(void) {
  uint8_t b[256];
  size_t n;
  HostH2 *c = host_h2_new(memo_handle, NULL, 1024, 0);
  if (!c) return NULL;
  n = preface_settings(b, sizeof b);
  if (host_h2_input(c, b, n) < 0) {
    host_h2_free(c);
    return NULL;
  }
  return c;
}

/* GET https authority, then :path with incremental indexing. */
#define REQ_HEAD 0x82, 0x87, 0x01, 0x09, '1', '2', '7', '.', '0', '.', '0', '.', '1'
static const uint8_t INS_A[] = {REQ_HEAD, 0x44, 0x02, '/', 'a'};
static const uint8_t INS_B[] = {REQ_HEAD, 0x44, 0x02, '/', 'b'};
/* :path is dynamic index 62, the newest entry, or 63. */
static const uint8_t DYN_PATH[] = {REQ_HEAD, 0xbe};
static const uint8_t DYN_PATH2[] = {REQ_HEAD, 0xbf};
/* Size update to 0 (empties the table), back to 4096, then GET /. */
static const uint8_t EMPTY_TABLE[] = {0x20, 0x3f, 0xe1, 0x1f, REQ_HEAD, 0x84};
/* An uppercase field name, a stream error (RFC 9113 8.2.1). */
static const uint8_t UPPER[] = {REQ_HEAD, 0x84, 0x00, 0x01, 'X', 0x01, 'y'};

static void test_request_memo_insert(void) {
  const uint8_t *p;
  size_t n;
  HostH2 *c = memo_conn();
  CHECK(c != NULL, "alloc");
  if (!c) return;
  CHECK(send_block(c, 1, INS_A, sizeof INS_A, &p, &n) == 0 && body_is(p, n, 1, "/a"), "insert /a");
  CHECK(send_block(c, 3, DYN_PATH, sizeof DYN_PATH, &p, &n) == 0 && body_is(p, n, 3, "/a"),
        "index 62 is /a");
  CHECK(send_block(c, 5, DYN_PATH, sizeof DYN_PATH, &p, &n) == 0 && body_is(p, n, 5, "/a"),
        "repeat on the same table is /a");
  /* The same octets after an insert name a different entry. */
  CHECK(send_block(c, 7, INS_B, sizeof INS_B, &p, &n) == 0 && body_is(p, n, 7, "/b"), "insert /b");
  CHECK(send_block(c, 9, DYN_PATH, sizeof DYN_PATH, &p, &n) == 0 && body_is(p, n, 9, "/b"),
        "after an insert index 62 is /b, not the memo's /a");
  host_h2_free(c);
  /* A block that inserts is decoded, and inserts, every time. */
  c = memo_conn();
  CHECK(c != NULL, "alloc");
  if (!c) return;
  CHECK(send_block(c, 1, INS_A, sizeof INS_A, &p, &n) == 0, "insert /a");
  CHECK(send_block(c, 3, INS_A, sizeof INS_A, &p, &n) == 0, "insert /a again");
  CHECK(send_block(c, 5, DYN_PATH2, sizeof DYN_PATH2, &p, &n) == 0 && body_is(p, n, 5, "/a"),
        "the repeated insert did not reach the table");
  host_h2_free(c);
}

static void test_request_memo_evict(void) {
  const uint8_t *p;
  size_t n;
  uint32_t code = 0;
  HostH2 *c = memo_conn();
  CHECK(c != NULL, "alloc");
  if (!c) return;
  CHECK(send_block(c, 1, INS_A, sizeof INS_A, &p, &n) == 0, "insert /a");
  CHECK(send_block(c, 3, DYN_PATH, sizeof DYN_PATH, &p, &n) == 0 && body_is(p, n, 3, "/a"),
        "index 62 is /a");
  /* A size update evicts every entry. Index 62 no longer exists, so
     the repeated block is a COMPRESSION_ERROR, not the memo's /a. */
  CHECK(send_block(c, 5, EMPTY_TABLE, sizeof EMPTY_TABLE, &p, &n) == 0 && body_is(p, n, 5, "hello\n"),
        "size update block served");
  CHECK(send_block(c, 7, DYN_PATH, sizeof DYN_PATH, &p, &n) < 0, "evicted index accepted");
  CHECK(p && goaway_code(p, n, &code) && code == 9, "evicted index goaway %u", (unsigned)code);
  CHECK(!body_is(p, n, 7, "/a"), "evicted index served from the memo");
  host_h2_free(c);
}

static void test_request_memo_invalid(void) {
  const uint8_t *p;
  size_t n;
  uint32_t code = 0;
  HostH2 *c = memo_conn();
  CHECK(c != NULL, "alloc");
  if (!c) return;
  CHECK(send_block(c, 1, UPPER, sizeof UPPER, &p, &n) == 0 && rst_code(p, n, 1) == 1,
        "uppercase name rst %ld", p ? rst_code(p, n, 1) : -2);
  CHECK(send_block(c, 3, UPPER, sizeof UPPER, &p, &n) == 0 && rst_code(p, n, 3) == 1 &&
            !headers_on(p, n, 3),
        "repeated uppercase name rst %ld", p ? rst_code(p, n, 3) : -2);
  /* A valid block between two invalid ones does not make the second
     one valid. */
  CHECK(send_block(c, 5, GET_BLOCK, sizeof GET_BLOCK, &p, &n) == 0 && headers_on(p, n, 5), "valid GET");
  CHECK(send_block(c, 7, UPPER, sizeof UPPER, &p, &n) == 0 && rst_code(p, n, 7) == 1,
        "uppercase name after a valid block rst %ld", p ? rst_code(p, n, 7) : -2);
  host_h2_free(c);
  /* Index 62 on a fresh table is a decode error every time. */
  c = memo_conn();
  CHECK(c != NULL, "alloc");
  if (!c) return;
  CHECK(send_block(c, 1, DYN_PATH, sizeof DYN_PATH, &p, &n) < 0 && p && goaway_code(p, n, &code) &&
            code == 9,
        "index 62 on an empty table goaway %u", (unsigned)code);
  host_h2_free(c);
}

static const uint8_t *resp_block(const uint8_t *p, size_t n, uint32_t sid, size_t *bn) {
  return frame_on(p, n, 1, sid, bn);
}

static void test_response_memo(void) {
  const uint8_t *p, *h;
  size_t n, hn = 0;
  uint8_t first[256];
  size_t first_n;
  char d0[30], d1[30];
  static const uint8_t len8[] = {0x0f, 0x0d, 0x01, '8'};
  HostH2 *c = memo_conn();
  CHECK(c != NULL, "alloc");
  if (!c) return;
  memo_status = 200;
  memo_body = "hello\n";
  /* Start right after a second boundary so the next responses share
     a date. */
  host_date_fill(d0);
  do host_date_fill(d1);
  while (memcmp(d0, d1, 29) == 0);
  CHECK(send_block(c, 1, GET_BLOCK, sizeof GET_BLOCK, &p, &n) == 0, "first");
  h = resp_block(p, n, 1, &hn);
  CHECK(h && contains(h, hn, "text/plain") && contains(h, hn, d1), "first response has literals");
  CHECK(send_block(c, 3, GET_BLOCK, sizeof GET_BLOCK, &p, &n) == 0, "second");
  h = resp_block(p, n, 3, &hn);
  CHECK(h && !contains(h, hn, "text/plain") && !contains(h, hn, d1) && hn < sizeof first,
        "second response indexes content-type and date");
  if (!h || hn >= sizeof first) {
    host_h2_free(c);
    return;
  }
  memcpy(first, h, hn);
  first_n = hn;
  host_h2_test_reset_hits();
  CHECK(send_block(c, 5, GET_BLOCK, sizeof GET_BLOCK, &p, &n) == 0, "third");
  h = resp_block(p, n, 5, &hn);
  host_date_fill(d0);
  CHECK(h && memcmp(d0, d1, 29) == 0, "date rolled during the memo check");
  CHECK(host_h2_test_rs_hits() == 1, "third response was not a memo hit (%u)",
        host_h2_test_rs_hits());
  CHECK(h && hn == first_n && memcmp(h, first, hn) == 0, "same inputs, different block");
  /* Status. */
  memo_status = 404;
  CHECK(send_block(c, 7, GET_BLOCK, sizeof GET_BLOCK, &p, &n) == 0, "404");
  h = resp_block(p, n, 7, &hn);
  CHECK(h && hn && h[0] == 0x8d, "404 block starts 0x%02x", h && hn ? h[0] : 0);
  memo_status = 200;
  CHECK(send_block(c, 9, GET_BLOCK, sizeof GET_BLOCK, &p, &n) == 0, "200 again");
  h = resp_block(p, n, 9, &hn);
  CHECK(h && hn && h[0] == 0x88, "200 block starts 0x%02x", h && hn ? h[0] : 0);
  /* Date: with everything else equal, the next second's date must be
     sent, not the memo's index to the previous one. */
  CHECK(send_block(c, 21, GET_BLOCK, sizeof GET_BLOCK, &p, &n) == 0, "same response again");
  host_date_fill(d0);
  do host_date_fill(d1);
  while (memcmp(d0, d1, 29) == 0);
  CHECK(send_block(c, 23, GET_BLOCK, sizeof GET_BLOCK, &p, &n) == 0, "next second");
  h = resp_block(p, n, 23, &hn);
  CHECK(h && contains(h, hn, d1), "new date not sent");
  /* Content-length: the same response once more, then a longer body. */
  CHECK(send_block(c, 25, GET_BLOCK, sizeof GET_BLOCK, &p, &n) == 0, "same response again");
  memo_body = "hello!!\n";
  CHECK(send_block(c, 27, GET_BLOCK, sizeof GET_BLOCK, &p, &n) == 0, "length 8");
  h = resp_block(p, n, 27, &hn);
  CHECK(h && hn >= sizeof len8, "length 8 block");
  if (h) {
    size_t i;
    int saw = 0;
    for (i = 0; i + sizeof len8 <= hn; i++)
      if (memcmp(h + i, len8, sizeof len8) == 0) saw = 1;
    CHECK(saw, "content-length 8 not encoded");
  }
  CHECK(body_is(p, n, 27, "hello!!\n"), "length 8 body");
  memo_body = "hello\n";
  host_h2_free(c);
}

/* SETTINGS_HEADER_TABLE_SIZE 0 empties the encoder table. The next
   response cannot use the memo's indexes into it. */
static void test_response_memo_table_size(void) {
  static const uint8_t zero[] = {0x00, 0x01, 0x00, 0x00, 0x00, 0x00};
  uint8_t b[64];
  const uint8_t *p, *h;
  size_t n, hn = 0, len;
  HostH2 *c = memo_conn();
  CHECK(c != NULL, "alloc");
  if (!c) return;
  memo_status = 200;
  memo_body = "hello\n";
  CHECK(send_block(c, 1, GET_BLOCK, sizeof GET_BLOCK, &p, &n) == 0, "first");
  CHECK(send_block(c, 3, GET_BLOCK, sizeof GET_BLOCK, &p, &n) == 0, "second");
  h = resp_block(p, n, 3, &hn);
  CHECK(h && !contains(h, hn, "text/plain"), "second indexes content-type");
  host_h2_consume(c, n);
  len = put_frame(b, sizeof b, 4, 0, 0, zero, sizeof zero);
  CHECK(host_h2_input(c, b, len) == 0, "settings");
  CHECK(send_block(c, 5, GET_BLOCK, sizeof GET_BLOCK, &p, &n) == 0, "after settings");
  h = resp_block(p, n, 5, &hn);
  CHECK(h && contains(h, hn, "text/plain"), "content-type indexed into an empty table");
  {
    size_t i;
    int dyn = 0;
    /* A one-octet indexed field 0xbe..0xff names a dynamic entry. */
    for (i = 0; h && i < hn; i++)
      if (h[i] >= 0xbe) dyn = 1;
    CHECK(!dyn, "dynamic index after the table was emptied");
  }
  host_h2_free(c);
}

/* SETTINGS_HEADER_TABLE_SIZE payload, sent as a non-ACK SETTINGS frame. */
static int send_table_size(HostH2 *c, uint32_t cap) {
  uint8_t b[32], pl[6];
  size_t n = 0, len;
  pl[0] = 0;
  pl[1] = 1;
  pl[2] = (uint8_t)(cap >> 24);
  pl[3] = (uint8_t)(cap >> 16);
  pl[4] = (uint8_t)(cap >> 8);
  pl[5] = (uint8_t)cap;
  (void)host_h2_pending(c, &n);
  host_h2_consume(c, n);
  len = put_frame(b, sizeof b, 4, 0, 0, pl, sizeof pl);
  return host_h2_input(c, b, len);
}

/* RFC 7541 §6.3: a Dynamic Table Size Update is 001 plus a 5-bit prefix
   integer. 0 if one was read into *val, -1 if the next octet is not an
   update or the integer is truncated. */
static int take_size_update(const uint8_t *h, size_t hn, size_t *i, uint64_t *val) {
  uint64_t v, m;
  if (*i >= hn || (h[*i] & 0xe0) != 0x20) return -1;
  v = (uint64_t)(h[*i] & 0x1f);
  (*i)++;
  if (v < 31) {
    *val = v;
    return 0;
  }
  m = 1;
  while (*i < hn) {
    uint8_t b = h[(*i)++];
    if (m > (UINT64_MAX - (uint64_t)(b & 0x7f)) / 1) return -1;
    v += (uint64_t)(b & 0x7f) * m;
    if (!(b & 0x80)) {
      *val = v;
      return 0;
    }
    if (m > UINT64_MAX / 128) return -1;
    m *= 128;
  }
  return -1;
}

/* The peer lowered, then raised, SETTINGS_HEADER_TABLE_SIZE. The next
   header block must start with a size update for the minimum, then one
   for the final cap (RFC 7541 §4.2). An unchanged setting, or a later
   block after the update was sent, must not start with one. A change
   also invalidates the response memo, so a warmed block is not reused
   without the update. */
static void test_encoder_table_size_update(void) {
  const uint8_t *p, *h;
  size_t n, hn = 0, i;
  uint8_t warm[256];
  size_t warm_n;
  uint64_t v = 0, v2 = 0;
  HostH2 *c = memo_conn();
  CHECK(c != NULL, "alloc");
  if (!c) return;
  memo_status = 200;
  memo_body = "hello\n";
  CHECK(send_block(c, 1, GET_BLOCK, sizeof GET_BLOCK, &p, &n) == 0, "first");
  CHECK(send_block(c, 3, GET_BLOCK, sizeof GET_BLOCK, &p, &n) == 0, "warm");
  h = resp_block(p, n, 3, &hn);
  CHECK(h && hn && (h[0] & 0xe0) != 0x20 && hn < sizeof warm, "warm starts with a size update");
  if (!h || hn >= sizeof warm) {
    host_h2_free(c);
    return;
  }
  memcpy(warm, h, hn);
  warm_n = hn;

  /* The same advertised size is not a change. */
  CHECK(send_table_size(c, 4096) == 0, "settings 4096");
  CHECK(send_block(c, 5, GET_BLOCK, sizeof GET_BLOCK, &p, &n) == 0, "after unchanged");
  h = resp_block(p, n, 5, &hn);
  CHECK(h && hn == warm_n && memcmp(h, warm, hn) == 0, "unchanged settings rewrote the block");

  /* A lower cap: one size update, then the same field octets (256
     still holds the date and content-type entries). The memo must
     not send the warmed block as-is. */
  CHECK(send_table_size(c, 256) == 0, "settings 256");
  CHECK(send_block(c, 7, GET_BLOCK, sizeof GET_BLOCK, &p, &n) == 0, "after lower");
  h = resp_block(p, n, 7, &hn);
  i = 0;
  CHECK(h && take_size_update(h, hn, &i, &v) == 0 && v == 256, "lower update is %llu",
        (unsigned long long)v);
  CHECK(h && take_size_update(h, hn, &i, &v2) < 0, "lower emitted a second update %llu",
        (unsigned long long)v2);
  CHECK(h && i < hn && hn - i == warm_n && memcmp(h + i, warm, warm_n) == 0,
        "lower did not keep the field encoding");
  CHECK(h && (hn != warm_n || memcmp(h, warm, hn) != 0), "lower reused the memo block");

  /* Once the update has been sent, the next block is the memo again. */
  CHECK(send_block(c, 9, GET_BLOCK, sizeof GET_BLOCK, &p, &n) == 0, "after lower ack");
  h = resp_block(p, n, 9, &hn);
  CHECK(h && hn == warm_n && memcmp(h, warm, hn) == 0, "block after the lower update was prefixed");

  /* Lower then raise between two blocks: emit 64, then 4096. */
  CHECK(send_table_size(c, 64) == 0, "settings 64");
  CHECK(send_table_size(c, 4096) == 0, "settings 4096 after 64");
  CHECK(send_block(c, 11, GET_BLOCK, sizeof GET_BLOCK, &p, &n) == 0, "after lower-then-raise");
  h = resp_block(p, n, 11, &hn);
  i = 0;
  v = v2 = 0;
  CHECK(h && take_size_update(h, hn, &i, &v) == 0 && v == 64, "min update is %llu",
        (unsigned long long)v);
  CHECK(h && take_size_update(h, hn, &i, &v2) == 0 && v2 == 4096, "final update is %llu",
        (unsigned long long)v2);
  CHECK(h && i < hn && (h[i] & 0xe0) != 0x20, "a third size update after min-then-final");
  CHECK(h && (hn < i || hn - i != warm_n || memcmp(h, warm, warm_n) != 0),
        "lower-then-raise reused the memo block");

  /* SETTINGS 0 empties the table: a size update of 0, and content-type
     is a literal again. */
  CHECK(send_table_size(c, 0) == 0, "settings 0");
  CHECK(send_block(c, 13, GET_BLOCK, sizeof GET_BLOCK, &p, &n) == 0, "after zero");
  h = resp_block(p, n, 13, &hn);
  i = 0;
  v = 0;
  CHECK(h && take_size_update(h, hn, &i, &v) == 0 && v == 0, "zero update is %llu",
        (unsigned long long)v);
  CHECK(h && contains(h + i, hn - i, "text/plain"), "content-type still indexed after a zero cap");
  host_h2_free(c);
}

/* One stream stays open while thousands of later ids pass through the
   id index, including ids whose home position collides with it. */
static void test_stream_index(void) {
  static uint8_t b[65536];
  static const uint8_t post_hdr[] = {0x83, 0x87, 0x01, 0x09, '1', '2', '7', '.', '0', '.',
                                     '0', '.', '1', 0x84};
  const uint8_t *p;
  size_t n = 0, len;
  uint32_t sid, i;
  int served = 0;
  HostH2 *c = memo_conn();
  CHECK(c != NULL, "alloc");
  if (!c) return;
  memo_body = "hello\n";
  len = put_frame(b, sizeof b, 1, 0x04, 1, post_hdr, sizeof post_hdr);
  CHECK(host_h2_input(c, b, len) == 0, "open stream 1");
  for (sid = 3; sid < 3 + 2 * 9000; sid += 2 * 50) {
    (void)host_h2_pending(c, &n);
    host_h2_consume(c, n);
    len = 0;
    for (i = 0; i < 50; i++)
      len += put_frame(b + len, sizeof b - len, 1, 0x05, sid + 2 * i, GET_BLOCK, sizeof GET_BLOCK);
    CHECK(host_h2_input(c, b, len) == 0, "batch at %u", (unsigned)sid);
    p = host_h2_pending(c, &n);
    for (i = 0; p && i < 50; i++) served += headers_on(p, n, sid + 2 * i);
  }
  CHECK(served == 9000, "served %d of 9000", served);
  (void)host_h2_pending(c, &n);
  host_h2_consume(c, n);
  len = put_frame(b, sizeof b, 0, 0x01, 1, (const uint8_t *)"x", 1);
  CHECK(host_h2_input(c, b, len) == 0, "end stream 1");
  p = host_h2_pending(c, &n);
  CHECK(p && headers_on(p, n, 1) && rst_code(p, n, 1) < 0, "stream 1 not found after 9000 ids");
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
  test_streams_advertised();
  test_streams_range();
  test_streams_cap(1);
  test_streams_cap(4);
  test_streams_cap(32);
  test_streams_cap(100);
  test_streams_cap(256);
  test_request_memo_insert();
  test_request_memo_evict();
  test_request_memo_invalid();
  test_response_memo();
  test_response_memo_table_size();
  test_encoder_table_size_update();
  test_stream_index();
  if (failures) {
    fprintf(stderr, "%d failed, %lu checks\n", failures, checks);
    return 1;
  }
  printf("ok %lu checks\n", checks);
  return 0;
}
