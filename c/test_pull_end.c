/* pull_end runs once when the host drops a response pull.
   Linked twice: the book step (c/test_pull_end) and the reference
   step (c/test_pull_end_ref). */
#include "step.h"
#include "host_stream.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { IN_CAP = 4096, OUT_CAP = 8192 };

enum {
  MODE_LEN = 0,
  MODE_HEAD = 1,
  MODE_FAIL = 2,
  MODE_REFUSE = 3,
  MODE_OPEN = 4,
  MODE_PLAIN = 5,
  MODE_BODY_END = 6
};

static const char DATE[] = "Sun, 06 Nov 1994 08:49:37 GMT";
static const char GET[] = "GET / HTTP/1.1\r\nHost: h\r\n\r\n";
static const char HEAD[] = "HEAD / HTTP/1.1\r\nHost: h\r\n\r\n";

typedef struct Pull {
  int mode;
  int with_end;
  int fail;
  int pulls;
  int ends;
  size_t len;
  size_t off;
} Pull;

static int checks;

static int pull_take(uint8_t *dst, size_t cap, void *user) {
  Pull *p = user;
  size_t n;
  p->pulls++;
  if (p->fail) return -1;
  if (p->off >= p->len || cap == 0) return 0;
  n = p->len - p->off;
  if (n > cap) n = cap;
  memset(dst, 'x', n);
  p->off += n;
  return (int)n;
}

static void on_end(void *user) {
  Pull *p = user;
  p->ends++;
}

static int on_req(const MuroHttpRequest *req, MuroHttpResponse *resp, void *user) {
  Pull *p = user;
  (void)req;
  resp->status = 200;
  resp->reason = "OK";
  resp->reason_len = 2;
  if (p->mode == MODE_REFUSE) {
    resp->pull = pull_take;
    resp->pull_user = p;
    resp->pull_end = on_end;
    resp->has_length = 1;
    resp->content_length = p->len;
    return -1;
  }
  if (p->mode == MODE_PLAIN) {
    resp->body = (const uint8_t *)"ok";
    resp->body_len = 2;
    return 0;
  }
  if (p->mode == MODE_BODY_END) {
    resp->body = (const uint8_t *)"ok";
    resp->body_len = 2;
    resp->pull_user = p;
    resp->pull_end = on_end;
    return 0;
  }
  resp->pull = pull_take;
  resp->pull_user = p;
  if (p->with_end) resp->pull_end = on_end;
  if (p->mode != MODE_OPEN) {
    resp->has_length = 1;
    resp->content_length = p->len;
  }
  return 0;
}

static int fail(const char *what) {
  fprintf(stderr, "pull_end: %s\n", what);
  return -1;
}

static int expect_eq(int got, int want, const char *what) {
  if (got == want) {
    checks++;
    return 0;
  }
  fprintf(stderr, "pull_end: %s got %d want %d\n", what, got, want);
  return -1;
}

static void set_in(StepIn *in, int kind, int empty_before) {
  memset(in, 0, sizeof *in);
  in->kind = kind;
  in->now_ms = 1000;
  in->date = (const uint8_t *)DATE;
  in->date_n = 29;
  in->empty_before = empty_before;
}

static void reset_pull(Pull *p, int mode, size_t len, int with_end) {
  memset(p, 0, sizeof *p);
  p->mode = mode;
  p->len = len;
  p->with_end = with_end;
  p->fail = mode == MODE_FAIL;
}

static int open_step(HttpStep *st, struct HostIn *hin, uint8_t **inb, uint8_t **outb, int *rd, int *wr,
                     Pull *p) {
  *rd = 0;
  *wr = 0;
  *inb = calloc(1, IN_CAP);
  *outb = calloc(1, OUT_CAP);
  if (!*inb || !*outb) return fail("alloc");
  host_in_init(hin, -1, 10);
  muro_http_step_bind(st, *inb, IN_CAP, *outb, OUT_CAP, hin, rd, wr, on_req, p, 1000000, 60000);
  return 0;
}

static void close_step(HttpStep *st, struct HostIn *hin, uint8_t *inb, uint8_t *outb) {
  muro_http_step_shutdown(st);
  host_in_close(hin);
  free(inb);
  free(outb);
}

static int accept_step(HttpStep *st, StepIn *in, StepOut *out) {
  set_in(in, MURO_STEP_ACCEPTED, 0);
  memset(out, 0, sizeof *out);
  if (muro_http_step(st, in, out) < 0 || out->close_conn) return fail("accept");
  checks++;
  return 0;
}

static int send_req(HttpStep *st, uint8_t *inb, StepIn *in, StepOut *out, const char *req) {
  size_t n = strlen(req);
  if (n > IN_CAP) return fail("req");
  memcpy(inb, req, n);
  muro_http_step_set_in_len(st, n);
  set_in(in, MURO_STEP_BYTES, 1);
  memset(out, 0, sizeof *out);
  if (muro_http_step(st, in, out) < 0) return fail("bytes");
  checks++;
  return 0;
}

/* Write parked spans. stop_after 1 returns after the first write,
   which is where a known-length body is first pulled. */
static int write_spans(HttpStep *st, StepIn *in, StepOut *out, int stop_after) {
  int i;
  for (i = 0; i < 32; i++) {
    size_t n;
    if (!out->write_more || out->len == 0) return 0;
    n = out->len;
    set_in(in, MURO_STEP_WROTE, 0);
    memset(out, 0, sizeof *out);
    in->n = n;
    if (muro_http_step(st, in, out) < 0) return fail("wrote");
    checks++;
    if (stop_after) return 0;
    if (out->close_conn && out->len == 0) return 0;
  }
  return fail("fuse");
}

static int scenario(int mode, size_t len, int with_end, const char *req, int writes, int stop_after,
                    int want_pulls, int want_ends, int want_close, const char *what) {
  HttpStep st;
  struct HostIn hin;
  uint8_t *inb = NULL;
  uint8_t *outb = NULL;
  StepIn in;
  StepOut out;
  Pull p;
  int rd, wr;
  int ends_before_shut;
  reset_pull(&p, mode, len, with_end);
  if (open_step(&st, &hin, &inb, &outb, &rd, &wr, &p) < 0) return -1;
  if (accept_step(&st, &in, &out) < 0) {
    close_step(&st, &hin, inb, outb);
    return fail(what);
  }
  if (send_req(&st, inb, &in, &out, req) < 0) {
    close_step(&st, &hin, inb, outb);
    return fail(what);
  }
  if (writes) {
    if (write_spans(&st, &in, &out, stop_after) < 0) {
      close_step(&st, &hin, inb, outb);
      return fail(what);
    }
  }
  if (expect_eq(p.pulls, want_pulls, what) < 0 || expect_eq(p.ends, want_ends, what) < 0) {
    close_step(&st, &hin, inb, outb);
    return -1;
  }
  if (want_close) {
    if (!out.close_conn) {
      close_step(&st, &hin, inb, outb);
      return fail(what);
    }
    checks++;
  }
  ends_before_shut = p.ends;
  muro_http_step_shutdown(&st);
  if (expect_eq(p.ends, ends_before_shut, what) < 0) {
    host_in_close(&hin);
    free(inb);
    free(outb);
    return -1;
  }
  /* A second shutdown must not call the hook again. */
  muro_http_step_shutdown(&st);
  if (expect_eq(p.ends, ends_before_shut, what) < 0) {
    host_in_close(&hin);
    free(inb);
    free(outb);
    return -1;
  }
  host_in_close(&hin);
  free(inb);
  free(outb);
  return 0;
}

int main(void) {
  /* Known length, fully written. The finishing fill releases. */
  if (scenario(MODE_LEN, 10, 1, GET, 1, 0, 1, 1, 0, "len") < 0) return 1;
  /* Empty known length never calls pull. The next fill releases. */
  if (scenario(MODE_LEN, 0, 1, GET, 1, 0, 0, 1, 0, "empty") < 0) return 1;
  /* Headers written, one body window pulled, then shutdown releases. */
  {
    HttpStep st;
    struct HostIn hin;
    uint8_t *inb = NULL;
    uint8_t *outb = NULL;
    StepIn in;
    StepOut out;
    Pull p;
    int rd, wr;
    reset_pull(&p, MODE_LEN, 20000, 1);
    if (open_step(&st, &hin, &inb, &outb, &rd, &wr, &p) < 0) return 1;
    if (accept_step(&st, &in, &out) < 0 || send_req(&st, inb, &in, &out, GET) < 0 ||
        write_spans(&st, &in, &out, 1) < 0) {
      close_step(&st, &hin, inb, outb);
      return fail("shut");
    }
    if (expect_eq(p.pulls, 1, "shut-pulls") < 0 || expect_eq(p.ends, 0, "shut-before") < 0) {
      close_step(&st, &hin, inb, outb);
      return 1;
    }
    muro_http_step_shutdown(&st);
    if (expect_eq(p.ends, 1, "shut-after") < 0 || expect_eq(p.pulls, 1, "shut-pulls-after") < 0) {
      host_in_close(&hin);
      free(inb);
      free(outb);
      return 1;
    }
    muro_http_step_shutdown(&st);
    if (expect_eq(p.ends, 1, "shut-twice") < 0) {
      host_in_close(&hin);
      free(inb);
      free(outb);
      return 1;
    }
    host_in_close(&hin);
    free(inb);
    free(outb);
  }
  /* pull returns -1. The host releases and closes. */
  if (scenario(MODE_FAIL, 100, 1, GET, 1, 0, 1, 1, 1, "fail") < 0) return 1;
  /* HEAD does not call pull. The hook still runs. */
  if (scenario(MODE_HEAD, 10, 1, HEAD, 1, 0, 0, 1, 0, "head") < 0) return 1;
  /* A refused handler still releases. */
  if (scenario(MODE_REFUSE, 10, 1, GET, 0, 0, 0, 1, 1, "refuse") < 0) return 1;
  /* Chunked pull: the 0 return releases. */
  if (scenario(MODE_OPEN, 5, 1, GET, 1, 0, 2, 1, 0, "chunked") < 0) return 1;
  /* No hook. A plain body still completes. */
  if (scenario(MODE_PLAIN, 0, 0, GET, 1, 0, 0, 0, 0, "plain") < 0) return 1;
  /* A buffered body with a hook releases even though pull is unused. */
  if (scenario(MODE_BODY_END, 0, 1, GET, 0, 0, 0, 1, 0, "body-end") < 0) return 1;
  /* NULL hook on a real pull does not crash, and shutdown is quiet. */
  if (scenario(MODE_LEN, 4, 0, GET, 1, 0, 1, 0, 0, "no-hook") < 0) return 1;
  printf("pull_end: %d checks ok\n", checks);
  return 0;
}
