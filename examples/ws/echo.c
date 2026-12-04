/* RFC 6455 echo server for conformance testing (Autobahn
   fuzzingclient, c/ws_autobahn.sh).

     c/muro-ws-echo --port 9001
     c/muro-ws-echo --port 9443 --tls-cert cert.pem --tls-key key.pem

   Every WebSocket upgrade, on any path, is echoed. A plain HTTP
   request gets "ws echo\n". c/host_ws.c runs the books over the
   bytes; this file owns the sockets, the clock, and poll(2). */

#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "host_tls.h"
#include "host_ws.h"
#include "muro_http.h"

#define NAME "muro-ws-echo"
/* Stop reading while this much output is queued. */
#define OUT_HIGH (4u << 20)
/* After the stream is shut down, drain the peer this long so the
   close sends FIN rather than RST. */
#define LINGER_MS 100
/* How long to wait for the peer's Close after sending ours. */
#define CLOSE_WAIT_MS 2000

typedef struct Client {
  int fd;
  void *xc;   /* transport connection, NULL for plain TCP */
  int ready;  /* transport handshake finished */
  int eof;    /* peer closed its side */
  int linger; /* shut down; draining until EOF or the deadline */
  uint64_t last_progress;
  uint64_t deadline; /* close wait or linger deadline, 0 none */
  WsConn ws;
} Client;

typedef struct Opts {
  const char *bind;
  int port;
  int idle_ms;
  int max_conn;
  long long max_message;
  const char *tls_cert;
  const char *tls_key;
} Opts;

static volatile sig_atomic_t stop_flag;

static void on_stop(int sig) {
  (void)sig;
  stop_flag = 1;
}

static uint64_t now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static int parse_ll(const char *s, long long lo, long long hi, long long *out) {
  char *end = NULL;
  long long v;
  if (!s || !s[0]) return -1;
  errno = 0;
  v = strtoll(s, &end, 10);
  if (errno || !end || *end || v < lo || v > hi) return -1;
  *out = v;
  return 0;
}

static void usage(FILE *out) {
  fprintf(out,
          "usage: " NAME " [--bind HOST] [--port N] [--max-message BYTES] [--idle-ms MS]\n"
          "       [--max-connections N] [--tls-cert PEM --tls-key PEM]\n"
          "Environment: MURO_HTTP_BIND, MURO_HTTP_PORT, MURO_HTTP_IDLE_MS,\n"
          "MURO_HTTP_MAX_CONNECTIONS, MURO_HTTP_TLS_CERT, MURO_HTTP_TLS_KEY,\n"
          "MURO_WS_MAX_MESSAGE. Flags win over the environment.\n"
          "Every WebSocket upgrade is echoed. max-message (default 64 MiB)\n"
          "is also the largest frame. idle-ms (default 60000) closes a\n"
          "connection when there is no protocol progress for that long:\n"
          "consumed input, written output, or a finished TLS handshake.\n"
          "After the upgrade that is Close 1001; a stall before then is\n"
          "a close of the stream. An incomplete request at the cap is 431.\n"
          "TLS is 1.2 or newer; ALPN offers only http/1.1.\n");
}

static int take_env(const char *name, long long lo, long long hi, long long *out) {
  const char *v = getenv(name);
  if (!v) return 0;
  if (parse_ll(v, lo, hi, out) < 0) {
    fprintf(stderr, NAME ": bad %s\n", name);
    return -1;
  }
  return 0;
}

/* 0 ok, 1 help, -1 error. */
static int parse_opts(Opts *o, int argc, char **argv) {
  long long v;
  int i;
  o->bind = "127.0.0.1";
  o->port = 9001;
  o->idle_ms = 60000;
  o->max_conn = 1024;
  o->max_message = 64LL << 20;
  o->tls_cert = o->tls_key = NULL;
  if (getenv("MURO_HTTP_BIND")) o->bind = getenv("MURO_HTTP_BIND");
  v = o->port;
  if (take_env("MURO_HTTP_PORT", 0, 65535, &v) < 0) return -1;
  o->port = (int)v;
  v = o->idle_ms;
  if (take_env("MURO_HTTP_IDLE_MS", 1, 86400000, &v) < 0) return -1;
  o->idle_ms = (int)v;
  v = o->max_conn;
  if (take_env("MURO_HTTP_MAX_CONNECTIONS", 1, 1024, &v) < 0) return -1;
  o->max_conn = (int)v;
  if (take_env("MURO_WS_MAX_MESSAGE", 0, 1LL << 40, &o->max_message) < 0) return -1;
  if (getenv("MURO_HTTP_TLS_CERT")) o->tls_cert = getenv("MURO_HTTP_TLS_CERT");
  if (getenv("MURO_HTTP_TLS_KEY")) o->tls_key = getenv("MURO_HTTP_TLS_KEY");
  for (i = 1; i < argc; i++) {
    const char *a = argv[i];
    const char *val;
    if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) return 1;
    if (i + 1 >= argc) {
      fprintf(stderr, NAME ": unknown option or missing value: %s\n", a);
      return -1;
    }
    val = argv[++i];
    if (strcmp(a, "--bind") == 0) {
      if (!val[0]) goto bad;
      o->bind = val;
    } else if (strcmp(a, "--port") == 0) {
      if (parse_ll(val, 0, 65535, &v) < 0) goto bad;
      o->port = (int)v;
    } else if (strcmp(a, "--idle-ms") == 0) {
      if (parse_ll(val, 1, 86400000, &v) < 0) goto bad;
      o->idle_ms = (int)v;
    } else if (strcmp(a, "--max-connections") == 0) {
      if (parse_ll(val, 1, 1024, &v) < 0) goto bad;
      o->max_conn = (int)v;
    } else if (strcmp(a, "--max-message") == 0) {
      if (parse_ll(val, 0, 1LL << 40, &v) < 0) goto bad;
      o->max_message = v;
    } else if (strcmp(a, "--tls-cert") == 0) {
      if (!val[0]) goto bad;
      o->tls_cert = val;
    } else if (strcmp(a, "--tls-key") == 0) {
      if (!val[0]) goto bad;
      o->tls_key = val;
    } else {
      fprintf(stderr, NAME ": unknown option: %s\n", a);
      return -1;
    }
    continue;
  bad:
    fprintf(stderr, NAME ": bad %s\n", a);
    return -1;
  }
  if ((o->tls_cert == NULL) != (o->tls_key == NULL)) {
    fprintf(stderr, NAME ": --tls-cert and --tls-key must be passed together\n");
    return -1;
  }
  return 0;
}

static int set_nb(int fd) {
  int fl = fcntl(fd, F_GETFL, 0);
  if (fl < 0 || fcntl(fd, F_SETFL, fl | O_NONBLOCK) < 0) return -1;
  fl = fcntl(fd, F_GETFD, 0);
  if (fl < 0 || fcntl(fd, F_SETFD, fl | FD_CLOEXEC) < 0) return -1;
  return 0;
}

static int listen_on(const Opts *o, int *port_out) {
  struct sockaddr_in sa;
  socklen_t len = sizeof sa;
  int one = 1;
  int fd;
  memset(&sa, 0, sizeof sa);
  sa.sin_family = AF_INET;
  sa.sin_port = htons((uint16_t)o->port);
  if (inet_pton(AF_INET, o->bind, &sa.sin_addr) != 1) {
    fprintf(stderr, NAME ": bind host must be an IPv4 address: %s\n", o->bind);
    return -2;
  }
  fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return -1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  if (bind(fd, (struct sockaddr *)&sa, sizeof sa) < 0 || listen(fd, SOMAXCONN) < 0 ||
      set_nb(fd) < 0 || getsockname(fd, (struct sockaddr *)&sa, &len) < 0) {
    perror(NAME ": listen");
    close(fd);
    return -1;
  }
  *port_out = ntohs(sa.sin_port);
  return fd;
}

static const MuroHttpTransport *xt;

static ssize_t c_read(Client *c, uint8_t *p, size_t n) {
  if (c->xc) return xt->read(c->xc, p, n);
  return read(c->fd, p, n);
}

static ssize_t c_write(Client *c, const uint8_t *p, size_t n) {
  if (c->xc) return xt->write(c->xc, p, n);
  return write(c->fd, p, n);
}

static void client_free(Client *c) {
  if (c->xc) xt->close(c->xc);
  c->xc = NULL;
  if (c->fd >= 0) close(c->fd);
  c->fd = -1;
  ws_conn_free(&c->ws);
}

/* The stream is done: send what a clean end needs, then drain. */
static void client_shut(Client *c, uint64_t now) {
  if (c->linger) return;
  if (c->xc) {
    xt->close(c->xc);
    c->xc = NULL;
  }
  shutdown(c->fd, SHUT_WR);
  c->linger = 1;
  c->deadline = now + LINGER_MS;
}

/* Echo every message the books hand out. */
static void client_run(Client *c) {
  WsMessage m;
  while (ws_conn_next(&c->ws, &m) == 1) {
    if (ws_conn_send(&c->ws, m.op, m.p, m.n) < 0) break;
  }
}

/* -1 the client is finished. */
static int client_flush(Client *c, uint64_t now) {
  for (;;) {
    size_t n;
    const uint8_t *p = ws_conn_out(&c->ws, &n);
    ssize_t w;
    if (!p) return 0;
    w = c_write(c, p, n);
    if (w > 0) {
      c->last_progress = now;
      ws_conn_wrote(&c->ws, (size_t)w);
      continue;
    }
    if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return 0;
    return -1;
  }
}

static int client_read(Client *c, uint64_t now) {
  static uint8_t buf[64 * 1024];
  for (;;) {
    ssize_t r;
    size_t out_n;
    if (c->ws.state == WS_CLOSED) return 0;
    ws_conn_out(&c->ws, &out_n);
    if (out_n >= OUT_HIGH) return 0;
    r = c_read(c, buf, sizeof buf);
    if (r > 0) {
      int took = ws_conn_input(&c->ws, buf, (size_t)r);
      if (took < 0) return -1;
      /* Only accepted octets count as progress, not discarded ones. */
      if (took > 0) c->last_progress = now;
      client_run(c);
      continue;
    }
    if (r == 0) {
      c->eof = 1;
      ws_conn_eof(&c->ws);
      return 0;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return 0;
    return -1;
  }
}

/* -1 when the client should be freed now. */
static int client_step(Client *c, short revents, uint64_t now, int idle_ms) {
  if (c->linger) {
    uint8_t junk[4096];
    ssize_t r;
    if (revents & (POLLIN | POLLHUP | POLLERR)) {
      while ((r = read(c->fd, junk, sizeof junk)) > 0) {
      }
      if (r == 0 || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR))
        return -1;
    }
    return now >= c->deadline ? -1 : 0;
  }
  if (xt && !c->ready) {
    int h = xt->handshake ? xt->handshake(c->xc) : 1;
    if (h < 0) return -1;
    if (h == 0) {
      /* Readiness or a partial TLS record is not progress. The
         deadline runs from accept until the handshake finishes. */
      return now - c->last_progress >= (uint64_t)idle_ms ? -1 : 0;
    }
    c->last_progress = now;
    c->ready = 1;
  }
  if ((revents & (POLLIN | POLLHUP | POLLERR)) || (c->xc && xt->pending && xt->pending(c->xc))) {
    if (client_read(c, now) < 0) return -1;
  }
  if (client_flush(c, now) < 0) return -1;
  if (c->ws.state == WS_CLOSE_SENT) {
    if (c->deadline == 0) c->deadline = now + CLOSE_WAIT_MS;
    else if (now >= c->deadline) ws_conn_eof(&c->ws);
  } else if (c->ws.state != WS_CLOSED && now - c->last_progress >= (uint64_t)idle_ms) {
    if (c->ws.state == WS_OPEN) {
      static const char why[] = "idle timeout";
      ws_conn_close(&c->ws, WS_CLOSE_GOING_AWAY, why, sizeof why - 1);
      c->deadline = now + CLOSE_WAIT_MS;
      if (client_flush(c, now) < 0) return -1;
    } else {
      ws_conn_eof(&c->ws);
    }
  }
  if (ws_conn_done(&c->ws)) {
    if (c->eof) return -1;
    client_shut(c, now);
  }
  return 0;
}

static short client_events(const Client *c) {
  size_t out_n;
  short ev = 0;
  if (c->linger) return POLLIN;
  if (c->xc && !c->ready) {
    ev = POLLIN;
    if (xt->read_wants_write && xt->read_wants_write(c->xc)) ev |= POLLOUT;
    return ev;
  }
  ws_conn_out(&c->ws, &out_n);
  if (c->ws.state != WS_CLOSED && out_n < OUT_HIGH && !c->eof) ev |= POLLIN;
  if (out_n) {
    ev |= POLLOUT;
    if (c->xc && xt->write_wants_read && xt->write_wants_read(c->xc)) ev |= POLLIN;
  }
  if (c->xc && xt->read_wants_write && xt->read_wants_write(c->xc)) ev |= POLLOUT;
  return ev;
}

int main(int argc, char **argv) {
  Opts o;
  WsConfig wcfg;
  MuroHttpConfig hcfg;
  Client *cl;
  struct pollfd *pfd;
  int lfd;
  int port = 0;
  int n = 0;
  int rc;
  int i;
  struct sigaction sa;

  rc = parse_opts(&o, argc, argv);
  if (rc > 0) {
    usage(stdout);
    return 0;
  }
  if (rc < 0) {
    usage(stderr);
    return 2;
  }
  memset(&hcfg, 0, sizeof hcfg);
  hcfg.name = NAME;
  hcfg.tls_cert = o.tls_cert;
  hcfg.tls_key = o.tls_key;
  if (muro_http_tls_attach_http11(&hcfg) < 0) return 2;
  xt = hcfg.transport;

  ws_config_init(&wcfg);
  wcfg.max_message = (size_t)o.max_message;
  wcfg.max_frame = (uint64_t)o.max_message;
  wcfg.http_body = "ws echo\n";

  memset(&sa, 0, sizeof sa);
  sa.sa_handler = SIG_IGN;
  sigaction(SIGPIPE, &sa, NULL);
  sa.sa_handler = on_stop;
  sigaction(SIGINT, &sa, NULL);
  sigaction(SIGTERM, &sa, NULL);

  lfd = listen_on(&o, &port);
  if (lfd == -2) return 2;
  if (lfd < 0) return 1;
  printf("listening %s %d\n", o.bind, port);
  fflush(stdout);

  cl = calloc((size_t)o.max_conn, sizeof *cl);
  pfd = calloc((size_t)o.max_conn + 1, sizeof *pfd);
  if (!cl || !pfd) {
    fprintf(stderr, NAME ": out of memory\n");
    return 1;
  }
  while (!stop_flag) {
    uint64_t now;
    int timeout = 50;
    pfd[0].fd = lfd;
    pfd[0].events = n < o.max_conn ? POLLIN : 0;
    pfd[0].revents = 0;
    for (i = 0; i < n; i++) {
      pfd[i + 1].fd = cl[i].fd;
      pfd[i + 1].events = client_events(&cl[i]);
      pfd[i + 1].revents = 0;
      if (cl[i].xc && xt->pending && xt->pending(cl[i].xc)) timeout = 0;
    }
    rc = poll(pfd, (nfds_t)n + 1, timeout);
    if (rc < 0 && errno != EINTR) {
      perror(NAME ": poll");
      break;
    }
    now = now_ms();
    for (i = n - 1; i >= 0; i--) {
      if (client_step(&cl[i], rc > 0 ? pfd[i + 1].revents : 0, now, o.idle_ms) < 0) {
        client_free(&cl[i]);
        cl[i] = cl[n - 1];
        n--;
      }
    }
    if (rc > 0 && (pfd[0].revents & POLLIN)) {
      while (n < o.max_conn) {
        int fd = accept(lfd, NULL, NULL);
        int one = 1;
        Client *c;
        if (fd < 0) break;
        if (set_nb(fd) < 0) {
          close(fd);
          continue;
        }
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        c = &cl[n];
        memset(c, 0, sizeof *c);
        c->fd = fd;
        c->last_progress = now;
        ws_conn_init(&c->ws, &wcfg);
        if (xt) {
          c->xc = xt->open(xt, fd);
          if (!c->xc) {
            ws_conn_free(&c->ws);
            close(fd);
            continue;
          }
        } else {
          c->ready = 1;
        }
        n++;
      }
    }
  }
  for (i = 0; i < n; i++) client_free(&cl[i]);
  free(cl);
  free(pfd);
  close(lfd);
  return 0;
}
