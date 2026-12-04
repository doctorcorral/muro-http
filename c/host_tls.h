#ifndef MURO_HTTP_HOST_TLS_H
#define MURO_HTTP_HOST_TLS_H

/* TLS for the host, on OpenSSL (libssl and libcrypto). Only the
   -tls binaries link c/host_tls.o. The other binaries never see
   OpenSSL and keep plain read(2) and write(2). */

#include "muro_http.h"

/* With cfg->tls_cert and cfg->tls_key set, loads both into one
   process-wide server context and sets cfg->transport. TLS 1.2 is
   the floor. ALPN prefers "h2" and also offers "http/1.1". With
   neither set, does nothing.
   0 ok, -1 a load failure, already logged. Call after
   muro_http_config_parse and before muro_http_serve, so the workers
   inherit the loaded context. */
int muro_http_tls_attach(MuroHttpConfig *cfg);

/* Same load and transport as muro_http_tls_attach, but ALPN offers
   only "http/1.1". A client that offers "h2" and "http/1.1" is
   served HTTP/1.1. A client that offers only "h2" gets
   no_application_protocol (RFC 7301). A client that offers no ALPN
   is served as before. For servers that do not speak HTTP/2. */
int muro_http_tls_attach_http11(MuroHttpConfig *cfg);

#endif
