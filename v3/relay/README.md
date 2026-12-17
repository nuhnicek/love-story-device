# Keychain v3 relay and fake keychain

This is the first hardware-free software milestone:

- exact v1 wire protocol (`v3/PROTOCOL.md`),
- Go TLS relay with authentication and group isolation,
- reusable Go client and receiver-side remote-state tracker,
- interactive fake keychain for testing without boards,
- TLS integration tests.

The nRF9151 firmware will implement the same protocol later.

## Layout

| Path | Purpose |
|---|---|
| `protocol/` | Binary frame encode/decode and shared constants. |
| `client/` | TLS session client and `RemoteTracker` state machine. |
| `server/` | Relay config, TLS listener, authentication and fan-out. |
| `cmd/relay/` | Relay executable. |
| `cmd/fake-keychain/` | Interactive fake keychain executable. |
| `cmd/devcert/` | Local development CA/server certificate generator. |

## Quick local run

Run everything from `v3/relay/`:

```sh
go run ./cmd/devcert -out certs
go run ./cmd/relay -config config.example.json
```

In a second terminal, start keychain A:

```sh
go run ./cmd/fake-keychain \
  -ca certs/ca.crt \
  -device-id 0101010101010101 \
  -group-id a001a001a001a001 \
  -token 0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20 \
  -name Alice
```

In a third terminal, start keychain B in the same group:

```sh
go run ./cmd/fake-keychain \
  -ca certs/ca.crt \
  -device-id 0202020202020202 \
  -group-id a001a001a001a001 \
  -token 2122232425262728292a2b2c2d2e2f303132333435363738393a3b3c3d3e3f40 \
  -name Bob
```

Type `press` and `release` in one terminal. The other should print
`REMOTE HEART ON` and `REMOTE HEART OFF`. Type `quit` to exit.

The tokens in `config.example.json` are examples only. Replace them with
independent random 32-byte values for any real deployment
(`openssl rand -hex 32`). The `devcert` certificates are for local development
only.

## Tests

```sh
go test ./...
go test -race ./...
```

The integration tests start a real TLS relay and cover:

- token and group authentication failures,
- same-group fan-out and ACK,
- no self-echo and no cross-group traffic,
- keepalives ACKed but not forwarded,
- no offline queue,
- reconnect while the button is held,
- replacement of an existing device connection,
- wrong group IDs and oversized frames on the wire.

## Fake keychain behavior

The fake client mirrors the planned firmware state machine:

- `PRESSED` immediately on `press`,
- `PRESSED` refresh every 2.5 s while held,
- `RELEASED` immediately on `release`,
- 7.5 s remote fail-safe timeout,
- keepalive every 120 s while idle,
- reconnect with backoff and immediate `PRESSED` resend if still held.

For a real deployment, use a real TLS certificate for the relay, restrict the
config file permissions (`chmod 600 config.json`), and put the relay behind a
normal service manager/firewall. OTA over LTE and the reserved Find/telemetry
frames are not implemented in this milestone.
