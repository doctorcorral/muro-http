# WebSocket books

Three books under `priv/muro/ws/` state RFC 6455 for octets and header
values a host already holds. None of them reads a socket, unmasks a
payload, computes `Sec-WebSocket-Accept`, or keeps a clock. They are
emitted to Elixir (`MuroHttp.WsUtf8`, `MuroHttp.WsFrame`,
`MuroHttp.WsUpgrade`) and to Rust (`muro-http-rs`). There is no C
target and no C host for WebSockets yet.

| Book | Decides | Host entry points |
| --- | --- | --- |
| `ws/utf8.muro` | Strict UTF-8 (RFC 3629) of text messages and close reasons, one octet at a time, across fragments | `utf8Step`, `utf8Feed` |
| `ws/frame.muro` | Frame header (§5.2), masking (§5.1), control frames (§5.5), fragmentation (§5.4), Close payload and status code (§5.5.1, §7.4) | `parseHead`, `fragFault`, `fragNext`, `fragTextual`, `closeKind`, `closeReply`, `validCode` |
| `ws/upgrade.muro` | The server side of the opening handshake (§4.2.1) | `upgradeCheck`, `upgradeStatus`, `isUpgrade` |

## utf8.muro

A nine-state automaton over thirteen octet classes (the rows of RFC
3629 §4). Overlong forms, surrogates, code points past U+10FFFF, and
stray continuation octets are refused at the first octet that makes the
input invalid, so a host that carries the state across fragments and
partly received frames fails a bad text message as early as RFC 6455
§8.1 allows. A message is text only if the state is `uAccept` after its
last octet. Checked properties over every state and class:
`reject-absorbs`, `ascii-keeps-accept` (a host may skip ASCII runs from
`uAccept`), `c0-c1-never`, `f5-ff-never`, `no-stray-continuation`,
`pending-needs-continuation` (fail fast), and `continuation-progress`.

## frame.muro

`parseHead s role maxLen` returns a `Head`: kind 0 ok, 1 more, 2 fail
with close code 1002 or 1009, then FIN, the opcode, the payload length,
the header length (2 to 14, masking key included), and the MASK bit.
No extension is negotiated, so RSV1-3 must be 0. 16- and 64-bit lengths
must be minimal and the 64-bit length's top bit 0. Checked properties:
`rsv-refused`, `reserved-opcode-refused`, `server-needs-mask`,
`client-refuses-mask`, `control-needs-fin`, `control-max-125`, and
`data-any-length` over every header field. For the message state:
`refused-keeps-message`, `no-interleave`, `fin-ends-message`,
`open-needs-data`, `textual-is-text`, `unstarted-continuation`, and
`close-keeps-message`, `ping-keeps-message` and `pong-keeps-message`
(control frames may arrive between fragments). For Close: an empty
payload has no status and a one-octet payload is always refused,
whatever the code word and reason. `validCode` accepts 1000-1003,
1007-1011, and 3000-4999.

## upgrade.muro

`upgradeCheck` takes the method, the version, and the values of
`Upgrade`, `Connection`, `Host`, `Sec-WebSocket-Version` (and how many
lines), and `Sec-WebSocket-Key` (and how many lines). A field on several
lines is passed joined with `,`. It names the first rule that fails, in
that order: GET, HTTP/1.1, `websocket` in `Upgrade`, `Upgrade` in
`Connection` (tokens are ASCII case-insensitive, whitespace around them
is ignored), a non-empty `Host`, exactly one version `13`, exactly one
key that is the base64 of 16 octets. `upgradeStatus` is 101, 426 for the
version, and 400 otherwise. The evidence shows each rule decides
whatever the fields it does not read.

## Tests

`mix muro.gen` writes `test/ws_utf8_test.exs`, `test/ws_frame_test.exs`,
and `test/ws_upgrade_test.exs` from the closed equations.
`test/ws_book_test.exs` compares the emitted modules with independent
statements written in the test: every one- and two-octet string and
Unicode scalar values against Erlang's UTF-8 decoder, every first and
second header octet for both roles, length boundaries, all 65536 close
codes, and seeded random headers, fragment sequences, keys, and token
lists.
