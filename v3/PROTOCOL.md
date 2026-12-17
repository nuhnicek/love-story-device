# Keychain v3 relay protocol (v1)

Status: implemented by the Go relay, client library and fake keychain under
`v3/relay/`. The nRF9151 firmware is not implemented yet and must follow this
same wire format.

## 1. Transport and framing

- The device always connects outbound to the relay over TCP with TLS 1.3.
- The device validates the relay's certificate normally; plaintext TCP is not
  allowed.
- Every frame has a fixed 36-byte header followed by `payload_len` bytes.
- All multi-byte integers are big-endian.
- The maximum payload is 4096 bytes in v1.

Header layout:

| Offset | Size | Field | Notes |
|---:|---:|---|---|
| 0 | 1 | `version` | Must be `0x01` in v1. |
| 1 | 1 | `type` | Frame type from section 3. |
| 2 | 2 | `flags` | Reserved; must be `0` in v1. |
| 4 | 4 | `seq` | Sequence number within a session/control stream. |
| 8 | 8 | `session` | Button session ID, or `0` for control frames. |
| 16 | 8 | `device_id` | Opaque 8-byte device ID. |
| 24 | 8 | `group_id` | Opaque 8-byte group ID. |
| 32 | 4 | `payload_len` | Payload length in bytes, 0-4096. |

Rules:

- Unknown versions, unknown frame types, non-zero flags, oversized payloads,
  truncated frames and unexpected frame types are protocol errors.
- The relay answers a protocol error with `ERROR` where possible and closes the
  connection.
- IDs and tokens are hex-encoded in config files and CLI flags, but are raw
  bytes on the wire.

## 2. Identifiers and authentication

- `device_id`: 8 bytes, non-zero, unique per keychain.
- `group_id`: 8 bytes, non-zero. The relay is the authority for which devices
  belong to a group.
- `token`: 32 random bytes per device. Never log it or treat a group ID as a
  secret.

Handshake:

1. After the TLS connection is established, the device sends `HELLO` as the
   very first frame. `session` and `seq` are `0`; the payload is exactly the
   32-byte token. `device_id` and `group_id` are in the header.
2. The relay looks up `device_id`, compares the token in constant time and
   verifies that `group_id` matches the configured group for that device.
3. On success, the relay replies with `HELLO_OK`.
4. On failure, the relay replies with `ERROR` and closes the connection. Bad
   token and unknown device both return `unauthorized`; a valid token with the
   wrong group returns `wrong_group`.
5. Every later frame from the device must repeat the authenticated
   `device_id` and `group_id`. A mismatch is rejected.

Only one connection per `device_id` is kept active. A new authenticated
connection for the same device replaces and closes the old one.

## 3. Frame types

| Value | Type | Direction | Payload | Rules |
|---:|---|---|---|---|
| `0x01` | `HELLO` | device -> relay | 32-byte token | First frame; session=0, seq=0. |
| `0x02` | `HELLO_OK` | relay -> device | empty | Echoes device/group; session=0, seq=0. |
| `0x03` | `PRESSED` | device -> relay | empty | session must be non-zero. |
| `0x04` | `RELEASED` | device -> relay | empty | session must be non-zero. |
| `0x05` | `KEEPALIVE` | device -> relay | empty | session=0; seq is a per-connection counter. |
| `0x06` | `ACK` | relay -> device | empty | Echoes the acknowledged session and seq. |
| `0x07` | `ERROR` | relay -> device | error payload | 1-byte code + UTF-8 message; session=0, seq=0. |
| `0x08` | `FIND` | reserved | - | Not implemented in v1. |
| `0x09` | `FIND_RESULT` | reserved | - | Not implemented in v1. |
| `0x0A` | `TELEMETRY` | reserved | - | Not implemented in v1. |

Error payload layout:

- Byte 0: error code.
- Remaining bytes: short UTF-8 human-readable message (at most 256 bytes).

Error codes:

| Code | Name | Meaning |
|---:|---|---|
| 1 | `bad_version` | Unsupported protocol version. |
| 2 | `malformed` | Bad frame, flags, payload or size. |
| 3 | `unauthorized` | Unknown device or wrong token. |
| 4 | `wrong_group` | Group does not match the authenticated device. |
| 5 | `protocol` | Frame type or order is invalid at this point. |
| 6 | `queue_full` | Sender/peer queue overflow. |
| 7 | `internal` | Relay internal error. |

## 4. Relay behavior

- `PRESSED` and `RELEASED`:
  1. Validate the header identity, payload and non-zero session.
  2. Send `ACK` to the sender with the same `session` and `seq`.
  3. Fan out the original frame to every other connected device in the same
     group.
  4. Never echo to the sender or deliver across groups.
- `KEEPALIVE`: validate, send `ACK`, do not forward to peers.
- The relay stores no button history and has no offline queue. If the peer is
  offline, the frame is dropped.
- The default idle read timeout is 360 s (three 120 s keepalive intervals).
- Each connection has a bounded send queue (64 frames). A slow peer whose queue
  fills is disconnected rather than blocking other devices.
- Relay restarts drop connections. Devices reconnect and resend the current
  button state if still held.

## 5. Device button and receiver semantics

### Session and sequence numbers

- `session` is a non-zero, monotonically increasing 64-bit ID generated for
  each new physical press.
- It must remain monotonic across device reboots, or the receiver will treat
  post-reboot frames as stale. A simple firmware layout is a persisted 32-bit
  boot counter in the upper 32 bits plus a 32-bit press counter in the lower
  32 bits.
- Within one session, `seq` starts at 1 and increments on every `PRESSED`
  refresh and on the final `RELEASED`.
- `KEEPALIVE` uses `session=0` and a separate incrementing `seq`.

### Sender

1. On button-down: create a new session, set `seq=1`, send `PRESSED`.
2. While held: send `PRESSED` with `seq++` every 2.5 s.
3. On button-up: send `RELEASED` with the next `seq`.
4. Debounce the physical button for 20-50 ms.
5. Wait up to about 1 s for the relay `ACK`. A missing ACK means the link is
   treated as dead: reconnect with backoff and resend the current state.
6. If reconnecting while the button is still held, send `PRESSED` immediately
   with the same session and the next `seq`.

### Receiver

The receiver keeps one remote state per sender:

- Accept a frame if `session` is greater than the current session, or if
  `session` matches and `seq` is greater than the last accepted sequence.
- Ignore frames from an older session, duplicate frames and older sequences.
- On accepted `PRESSED`: mark that sender pressed and reset its 7.5 s fail-safe
  timer.
- On accepted `RELEASED`: clear that sender's pressed state and cancel its
  timer immediately.
- On timeout: clear that sender's pressed state.
- The heart is on while at least one remote sender is pressed; otherwise off.

The Go `client.RemoteTracker` implements these receiver rules and mirrors what
the firmware must do.

## 6. Minimum timing values

| Setting | Value |
|---|---|
| Relay idle timeout | 360 s (3 x 120 s) |
| Device idle keepalive | 120 s (initial conservative value) |
| Active `PRESSED` refresh | 2500 ms |
| Receiver fail-safe | 7500 ms |
| Relay ACK timeout | ~1000 ms |
| Reconnect backoff | 2 s doubling to 300 s, with jitter in firmware |
| Button debounce | 20-50 ms |
| Max frame payload | 4096 bytes |

`FIND`, `FIND_RESULT` and `TELEMETRY` are reserved for later versions and are
not accepted by the v1 relay.
