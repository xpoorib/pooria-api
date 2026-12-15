# Network module: TCP, UDP, DNS and TLS sockets.
#
# Every socket is an Int handle. Operations take timeouts in milliseconds
# and return explicit timeout results instead of hanging. TLS is Mbed TLS
# 3.6.2 with certificate verification ON by default (CA bundle from
# SSL_CERT_FILE / SSL_CERT_DIR or the system paths); pass verify = false
# only for local development, never in production.
#
# Error kinds: "net" (socket/system), "tls" (handshake/verification),
# "dns" (resolution), "fault" (bad handles/arguments).

native net_tcp_connect(host as Text, port as Int, timeout_ms as Int) as Int.
native net_tcp_listen(host as Text, port as Int, backlog as Int) as Int.
native net_accept(listener as Int, timeout_ms as Int) as Any.
native net_send(handle as Int, data as Text) as Int.
native net_recv(handle as Int, max_bytes as Int, timeout_ms as Int) as Map[Any, Any].
native net_close(handle as Int) as Void.
native net_set_timeout(handle as Int, timeout_ms as Int) as Void.
native net_peer_addr(handle as Int) as Map[Any, Any].
native net_local_addr(handle as Int) as Map[Any, Any].
native net_udp_bind(host as Text, port as Int) as Int.
native net_udp_send(handle as Int, host as Text, port as Int, data as Text) as Int.
native net_udp_recv(handle as Int, max_bytes as Int, timeout_ms as Int) as Map[Any, Any].
native net_resolve(host as Text) as List[Any].
native net_resolve_one(host as Text) as Text.
native net_tls_connect(host as Text, port as Int, timeout_ms as Int, verify as Bool) as Int.
native net_tls_listen(host as Text, port as Int, cert_pem as Text, key_pem as Text, backlog as Int) as Int.
native net_tls_accept(listener as Int, timeout_ms as Int) as Any.
native net_tls_info(handle as Int) as Map[Any, Any].

type Address { host as Text, port as Int }

type RecvResult { kind as Text, data as Text }

type Datagram { kind as Text, data as Text, host as Text, port as Int }

type Resolved { address as Text, family as Text }

type TlsInfo { protocol as Text, cipher as Text, verified as Bool, peer_subject as Text }

# ---- TCP client -------------------------------------------------------------

# Connect to host:port. Raises "net" on failure, "dns" when the name does
# not resolve. `timeout_ms` covers name resolution and connect.
function tcp_connect(host as Text, port as Int) as Int
  return net_tcp_connect(host, port, 10000).
end

function tcp_connect_timeout(host as Text, port as Int, timeout_ms as Int) as Int
  return net_tcp_connect(host, port, timeout_ms).
end

# Send all bytes; raises "net" on failure. Returns bytes written.
function send(handle as Int, data as Text) as Int
  return net_send(handle, data).
end

# Receive up to max_bytes with a timeout. Returns RecvResult whose kind is
# "data", "eof" or "timeout".
function recv(handle as Int, max_bytes as Int, timeout_ms as Int) as RecvResult
  let r be net_recv(handle, max_bytes, timeout_ms).
  return RecvResult { kind: to_text(r["kind"]), data: to_text(r["data"]) }.
end

# Convenience: send a request and read until EOF or `timeout_ms`, then close.
function request_text(host as Text, port as Int, data as Text, timeout_ms as Int) as Text
  let h be net_tcp_connect(host, port, timeout_ms).
  net_send(h, data).
  let out be "".
  let done be false.
  while not done do
    let r be net_recv(h, 65536, timeout_ms).
    if to_text(r["kind"]) == "data" then
      set out to out + to_text(r["data"]).
    else
      set done to true.
    end
  end
  net_close(h).
  return out.
end

function close(handle as Int) as Void
  net_close(handle).
end

function set_timeout(handle as Int, timeout_ms as Int) as Void
  net_set_timeout(handle, timeout_ms).
end

function peer_addr(handle as Int) as Address
  let r be net_peer_addr(handle).
  return Address { host: to_text(r["host"]), port: to_int(to_text(r["port"])) }.
end

function local_addr(handle as Int) as Address
  let r be net_local_addr(handle).
  return Address { host: to_text(r["host"]), port: to_int(to_text(r["port"])) }.
end

# ---- TCP server -------------------------------------------------------------

# Listen on host:port (port 0 picks an ephemeral port; read it back with
# local_addr). backlog defaults to 128.
function tcp_listen(host as Text, port as Int) as Int
  return net_tcp_listen(host, port, 128).
end

function tcp_listen_backlog(host as Text, port as Int, backlog as Int) as Int
  return net_tcp_listen(host, port, backlog).
end

# Accept one connection, waiting up to timeout_ms. Returns the connection
# handle or nil on timeout.
function accept(listener as Int, timeout_ms as Int) as Any
  return net_accept(listener, timeout_ms).
end

# ---- UDP --------------------------------------------------------------------

# Bind a UDP socket on host:port (port 0 for ephemeral).
function udp_bind(host as Text, port as Int) as Int
  return net_udp_bind(host, port).
end

# Send a datagram. Returns the number of bytes sent.
function udp_send(handle as Int, host as Text, port as Int, data as Text) as Int
  return net_udp_send(handle, host, port, data).
end

# Receive a datagram. kind is "data" or "timeout".
function udp_recv(handle as Int, max_bytes as Int, timeout_ms as Int) as Datagram
  let r be net_udp_recv(handle, max_bytes, timeout_ms).
  let k be to_text(r["kind"]).
  if k != "data" then
    return Datagram { kind: k, data: "", host: "", port: 0 }.
  end
  return Datagram { kind: k, data: to_text(r["data"]), host: to_text(r["host"]), port: to_int(to_text(r["port"])) }.
end

# ---- DNS --------------------------------------------------------------------

# All addresses for a host as List[Resolved] (family "ipv4"/"ipv6").
function resolve(host as Text) as List[Any]
  let rows be net_resolve(host).
  let out be [].
  for row in rows do
    let r as Map[Any, Any] be row.
    set out to append_resolved(out, Resolved { address: to_text(r["address"]), family: to_text(r["family"]) }).
  end
  return out.
end

native list_push(xs as List[Any], v as Any) as List[Any].

function append_resolved(xs as List[Any], v as Any) as List[Any]
  list_push(xs, v).
  return xs.
end

# First IPv4 address for a host (raises "dns" when none).
function resolve_one(host as Text) as Text
  return net_resolve_one(host).
end

# ---- TLS --------------------------------------------------------------------

# Open a TLS client connection with certificate verification (default).
function tls_connect(host as Text, port as Int) as Int
  return net_tls_connect(host, port, 15000, true).
end

# Open a TLS client connection without certificate verification.
# INSECURE: for local development with self-signed certificates only.
function tls_connect_insecure(host as Text, port as Int) as Int
  return net_tls_connect(host, port, 15000, false).
end

function tls_connect_opt(host as Text, port as Int, timeout_ms as Int, verify as Bool) as Int
  return net_tls_connect(host, port, timeout_ms, verify).
end

# TLS listener from PEM certificate and private key Texts.
function tls_listen(host as Text, port as Int, cert_pem as Text, key_pem as Text) as Int
  return net_tls_listen(host, port, cert_pem, key_pem, 128).
end

# Accept and complete the TLS handshake; returns handle or nil on timeout.
function tls_accept(listener as Int, timeout_ms as Int) as Any
  return net_tls_accept(listener, timeout_ms).
end

# Negotiated protocol/cipher/verification details of a TLS connection.
function tls_info(handle as Int) as TlsInfo
  let r be net_tls_info(handle).
  return TlsInfo {
    protocol: to_text(r["protocol"]),
    cipher: to_text(r["cipher"]),
    verified: to_text(r["verified"]) == "true",
    peer_subject: to_text(r["peer_subject"])
  }.
end
