/* The host against a mock transport. No OpenSSL: the mock stands in
   for the two ways TLS leaves a socket waiting on the opposite
   readiness, and the server runs in a forked child.

   READ: a read takes the bytes off the socket, keeps them, and
   returns EAGAIN with read_wants_write set; the next read hands
   them back. The bytes are gone from the kernel, so only a writable
   wake can retry the read. A host that waits for readable (the
   streamed body wait, with one connection or with the nested depth
   past eight) stalls until the idle deadline.

   WRITE: until the client sends more bytes, a write returns EAGAIN
   with write_wants_read set. A host that arms writable retries at
   once and spins; the mock aborts after 50 such retries. One that
   arms readable waits, and resumes when the client sends. */

#include "muro_http.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <time.h>
#include <unistd.h>

enum { MODE_READ = 1, MODE_WRITE = 2, STASH = 65536 };

static int mode;

typedef struct Mock {
  int fd;
  uint8_t st[STASH];
  size_t st_len;
  size_t st_off;
  int rwr;
  int wwr;
  int released; /* WRITE: the client has sent its release bytes */
  int spins;
} Mock;

static void *m_open(const MuroHttpTransport *t, int fd) {
  Mock *m = calloc(1, sizeof *m);
  (void)t;
  if (m) m->fd = fd;
  return m;
}

static ssize_t m_read(void *conn, uint8_t *dst, size_t cap) {
  Mock *m = conn;
  ssize_t n;
  if (m->st_off < m->st_len) {
    size_t left = m->st_len - m->st_off;
    if (left > cap) left = cap;
    memcpy(dst, m->st + m->st_off, left);
    m->st_off += left;
    m->rwr = 0;
    return (ssize_t)left;
  }
  if (cap > STASH) cap = STASH;
  if (!(mode & MODE_READ)) return read(m->fd, dst, cap);
  n = read(m->fd, m->st, cap);
  if (n <= 0) {
    int saved = errno;
    m->rwr = 0;
    errno = saved;
    return n;
  }
  m->st_len = (size_t)n;
  m->st_off = 0;
  m->rwr = 1;
  errno = EAGAIN;
  return -1;
}

static ssize_t m_write(void *conn, const uint8_t *src, size_t n) {
  Mock *m = conn;
  if ((mode & MODE_WRITE) && !m->released) {
    struct pollfd p;
    p.fd = m->fd;
    p.events = POLLIN;
    p.revents = 0;
    if (poll(&p, 1, 0) <= 0 || !(p.revents & POLLIN)) {
      if (++m->spins > 50) {
        fprintf(stderr, "FAIL blocked write retried %d times: the host spins\n", m->spins);
        abort();
      }
      m->wwr = 1;
      errno = EAGAIN;
      return -1;
    }
    m->released = 1;
  }
  m->wwr = 0;
  return write(m->fd, src, n);
}

/* Bytes returned in part stay pending, like SSL_pending. The bytes
   behind a read_wants_write EAGAIN are not decrypted yet: not pending. */
static int m_pending(void *conn) {
  Mock *m = conn;
  return m->st_off < m->st_len && !m->rwr;
}

static int m_rwr(void *conn) { return ((Mock *)conn)->rwr; }
static int m_wwr(void *conn) { return ((Mock *)conn)->wwr; }

static void m_close(void *conn) { free(conn); }

static const MuroHttpTransport mock = {m_open, m_read, m_write, m_pending, m_rwr, m_wwr, m_close, NULL,
                                       NULL, NULL};

/* GET answers hello. POST reads the whole body, buffered or
   streamed, and answers its length and a checksum. The reply sits in
   a ring: a nested handler runs while another is parked in a read. */
static char ring[64][64];
static unsigned ring_i;

static int on_req(const MuroHttpRequest *req, MuroHttpResponse *resp, void *user) {
  char *out = ring[ring_i++ % 64];
  uint64_t len = 0;
  uint64_t sum = 0;
  (void)user;
  resp->status = 200;
  resp->reason = "OK";
  resp->reason_len = 2;
  if (req->method.n == 3) {
    resp->body = (const uint8_t *)"hello\n";
    resp->body_len = 6;
    return 0;
  }
  if (req->body.n > 0) {
    size_t i;
    for (i = 0; i < req->body.n; i++) sum = sum * 131 + req->body.p[i];
    len = req->body.n;
  } else if (req->body_in) {
    uint8_t buf[4096];
    for (;;) {
      int r = muro_http_body_read(req->body_in, buf, sizeof buf);
      int i;
      if (r < 0) return -1;
      if (r == 0) break;
      for (i = 0; i < r; i++) sum = sum * 131 + buf[i];
      len += (uint64_t)r;
    }
  }
  snprintf(out, 64, "len=%llu sum=%llu\n", (unsigned long long)len, (unsigned long long)sum);
  resp->body = (const uint8_t *)out;
  resp->body_len = strlen(out);
  return 0;
}

static pid_t spawn(int m, int *port) {
  int sp[2];
  pid_t pid;
  char line[64];
  size_t n = 0;
  if (pipe(sp) < 0) return -1;
  pid = fork();
  if (pid < 0) return -1;
  if (pid == 0) {
    MuroHttpConfig cfg;
    int rc;
    dup2(sp[1], STDOUT_FILENO);
    close(sp[0]);
    close(sp[1]);
    mode = m;
    muro_http_config_init(&cfg);
    cfg.name = "test-transport";
    cfg.port = 0;
    cfg.idle_ms = 1500;
    cfg.max_conn = 64;
    cfg.drain_ms = 100;
    cfg.transport = &mock;
    rc = muro_http_serve(&cfg, on_req, NULL);
    _exit(rc == 0 ? 0 : 1);
  }
  close(sp[1]);
  while (n + 1 < sizeof line) {
    struct pollfd p;
    p.fd = sp[0];
    p.events = POLLIN;
    if (poll(&p, 1, 3000) <= 0 || read(sp[0], line + n, 1) != 1) break;
    if (line[n++] == '\n') break;
  }
  line[n] = 0;
  close(sp[0]);
  if (sscanf(line, "listening 127.0.0.1 %d", port) != 1) {
    kill(pid, SIGKILL);
    waitpid(pid, NULL, 0);
    return -1;
  }
  return pid;
}

/* 0 when the server exited cleanly on SIGTERM. */
static int stop(pid_t pid) {
  int st = 0;
  kill(pid, SIGTERM);
  if (waitpid(pid, &st, 0) != pid) return -1;
  return WIFEXITED(st) && WEXITSTATUS(st) == 0 ? 0 : -1;
}

static int dial(int port) {
  struct sockaddr_in a;
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  memset(&a, 0, sizeof a);
  a.sin_family = AF_INET;
  a.sin_port = htons((uint16_t)port);
  inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
  if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof a) < 0) return -1;
  return fd;
}

static int send_all(int fd, const void *p, size_t n) {
  const char *c = p;
  while (n > 0) {
    ssize_t w = write(fd, c, n);
    if (w <= 0) return -1;
    c += w;
    n -= (size_t)w;
  }
  return 0;
}

static double now(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/* Bytes read past one response belong to the next. */
typedef struct Carry {
  char buf[4096];
  size_t n;
} Carry;

/* Reads one Content-Length response into body. -1 on timeout or error. */
static int read_resp(int fd, Carry *c, char *body, size_t cap, double limit_s) {
  double end = now() + limit_s;
  char *hdr_end;
  size_t need;
  const char *cl;
  while (!(hdr_end = memmem(c->buf, c->n, "\r\n\r\n", 4))) {
    struct pollfd p;
    ssize_t r;
    double left = end - now();
    p.fd = fd;
    p.events = POLLIN;
    if (left <= 0 || poll(&p, 1, (int)(left * 1000)) <= 0) return -1;
    r = read(fd, c->buf + c->n, sizeof c->buf - c->n);
    if (r <= 0) return -1;
    c->n += (size_t)r;
    if (c->n == sizeof c->buf) return -1;
  }
  if (memcmp(c->buf, "HTTP/1.1 200", 12) != 0) return -1;
  cl = memmem(c->buf, (size_t)(hdr_end - c->buf), "Content-Length: ", 16);
  if (!cl) return -1;
  need = (size_t)atoi(cl + 16);
  hdr_end += 4;
  c->n -= (size_t)(hdr_end - c->buf);
  memmove(c->buf, hdr_end, c->n);
  while (c->n < need) {
    struct pollfd p;
    ssize_t r;
    double left = end - now();
    p.fd = fd;
    p.events = POLLIN;
    if (left <= 0 || poll(&p, 1, (int)(left * 1000)) <= 0) return -1;
    r = read(fd, c->buf + c->n, sizeof c->buf - c->n);
    if (r <= 0) return -1;
    c->n += (size_t)r;
  }
  if (need >= cap) return -1;
  memcpy(body, c->buf, need);
  body[need] = 0;
  c->n -= need;
  memmove(c->buf, c->buf + need, c->n);
  return 0;
}

static void expected(const uint8_t *b, size_t n, char *out) {
  uint64_t sum = 0;
  size_t i;
  for (i = 0; i < n; i++) sum = sum * 131 + b[i];
  snprintf(out, 64, "len=%zu sum=%llu\n", n, (unsigned long long)sum);
}

static int fail(const char *what) {
  fprintf(stderr, "FAIL %s\n", what);
  return 1;
}

#define BODY 200000

static uint8_t *make_body(unsigned seed) {
  uint8_t *b = malloc(BODY);
  size_t i;
  for (i = 0; i < BODY; i++) b[i] = (uint8_t)((i * 7 + seed * 13 + (i >> 8)) & 0xff);
  return b;
}

/* One streamed body past 16384 bytes, Content-Length or chunked. */
static int streamed(int chunked) {
  int port;
  pid_t pid = spawn(MODE_READ, &port);
  uint8_t *b = make_body(chunked);
  char want[64];
  char got[128];
  char head[160];
  Carry cr = {{0}, 0};
  int fd;
  double t0;
  int rc = 0;
  if (pid < 0) return fail("spawn");
  fd = dial(port);
  expected(b, BODY, want);
  if (chunked) {
    size_t off;
    snprintf(head, sizeof head, "POST /x HTTP/1.1\r\nHost: t\r\nTransfer-Encoding: chunked\r\n\r\n");
    send_all(fd, head, strlen(head));
    for (off = 0; off < BODY; off += 5000) {
      char h[16];
      size_t k = BODY - off < 5000 ? BODY - off : 5000;
      snprintf(h, sizeof h, "%zx\r\n", k);
      send_all(fd, h, strlen(h));
      send_all(fd, b + off, k);
      send_all(fd, "\r\n", 2);
    }
    send_all(fd, "0\r\n\r\n", 5);
  } else {
    snprintf(head, sizeof head, "POST /x HTTP/1.1\r\nHost: t\r\nContent-Length: %d\r\n\r\n", BODY);
    send_all(fd, head, strlen(head));
    send_all(fd, b, BODY);
  }
  t0 = now();
  if (read_resp(fd, &cr, got, sizeof got, 1.0) < 0) rc = fail(chunked ? "chunked body read stalled" : "body read stalled");
  else if (strcmp(got, want) != 0) rc = fail("body checksum");
  else if (now() - t0 > 0.9) rc = fail("body read waited on the idle deadline");
  close(fd);
  free(b);
  if (stop(pid) < 0) rc = fail("server exit");
  return rc;
}

/* Twelve streamed bodies at once: the body waits nest past depth 8. */
static int nested(void) {
  enum { N = 12 };
  int port;
  pid_t pid = spawn(MODE_READ, &port);
  int fd[N];
  uint8_t *b[N];
  size_t sent[N];
  int i;
  int rc = 0;
  int progress = 1;
  if (pid < 0) return fail("spawn");
  for (i = 0; i < N; i++) {
    char head[160];
    fd[i] = dial(port);
    b[i] = make_body((unsigned)i + 3);
    sent[i] = 0;
    snprintf(head, sizeof head, "POST /x HTTP/1.1\r\nHost: t\r\nContent-Length: %d\r\n\r\n", BODY);
    send_all(fd[i], head, strlen(head));
    fcntl(fd[i], F_SETFL, fcntl(fd[i], F_GETFL, 0) | O_NONBLOCK);
  }
  /* Interleave 3000-byte slices so every handler is parked mid-body. */
  while (progress) {
    progress = 0;
    for (i = 0; i < N; i++) {
      if (sent[i] < BODY) {
        size_t k = BODY - sent[i] < 3000 ? BODY - sent[i] : 3000;
        ssize_t w = write(fd[i], b[i] + sent[i], k);
        if (w > 0) sent[i] += (size_t)w;
        progress = 1;
      }
    }
    usleep(1000);
  }
  for (i = 0; i < N; i++) {
    char want[64];
    char got[128];
    Carry cr = {{0}, 0};
    fcntl(fd[i], F_SETFL, fcntl(fd[i], F_GETFL, 0) & ~O_NONBLOCK);
    expected(b[i], BODY, want);
    if (read_resp(fd[i], &cr, got, sizeof got, 3.0) < 0) rc = fail("nested body read stalled");
    else if (strcmp(got, want) != 0) rc = fail("nested body checksum");
    close(fd[i]);
    free(b[i]);
  }
  if (stop(pid) < 0) rc = fail("server exit");
  return rc;
}

/* A response write parked for readable resumes when the client
   sends, without a spin. */
static int write_waits_for_read(void) {
  int port;
  pid_t pid = spawn(MODE_WRITE, &port);
  const char *get = "GET / HTTP/1.1\r\nHost: t\r\n\r\n";
  char got[128];
  Carry cr = {{0}, 0};
  int fd;
  double t0;
  int rc = 0;
  if (pid < 0) return fail("spawn");
  fd = dial(port);
  send_all(fd, get, strlen(get));
  if (read_resp(fd, &cr, got, sizeof got, 0.3) == 0) rc = fail("response sent before the write could proceed");
  usleep(100000);
  t0 = now();
  send_all(fd, get, strlen(get));
  if (read_resp(fd, &cr, got, sizeof got, 1.0) < 0 || strcmp(got, "hello\n") != 0) rc = fail("first response after release");
  else if (read_resp(fd, &cr, got, sizeof got, 1.0) < 0 || strcmp(got, "hello\n") != 0)
    rc = fail("second response after release");
  else if (now() - t0 > 0.5) rc = fail("resume waited on the idle deadline");
  close(fd);
  if (stop(pid) < 0) rc = fail("server exit (abort means a spin)");
  return rc;
}

int main(void) {
  signal(SIGPIPE, SIG_IGN);
  if (streamed(0) || streamed(1) || nested() || write_waits_for_read()) return 1;
  printf("OK\n");
  return 0;
}
