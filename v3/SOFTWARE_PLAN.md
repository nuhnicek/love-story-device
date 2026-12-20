# Keychain v3 software plan

Status: first software milestones implemented (protocol, Go TLS relay, fake
keychain and integration tests under `v3/relay/`; Part 1 C/Zephyr firmware
sketch under `v3/firmware/`). The firmware target build and hardware bring-up
are still pending.

The plan has two parts. **Part 1 is the minimum working system and the only
thing to build now.** Part 2 is deferred until Part 1 works end to end. A small
team under time pressure should not touch Part 2 early.

## Part 1: Must have (minimum working keychains)

### Definition of done

Part 1 is complete when all of these work with real boards and real SIMs:

- One relay accepts TLS connections from multiple keychains and enforces group
  membership.
- Holding the button on keychain A lights keychain B's heart; releasing turns
  it off. This works in both directions.
- A lost release turns the receiver's heart off within 7.5 s.
- A dropped link, relay restart or reconnect never leaves a heart stuck on. If
  a button is still held when the link returns, the current pressed state is
  restored.
- Keychains in different groups never affect each other.
- The board stays connected through idle keepalives, with the LED load switch
  off while dark, and cuts off safely at low battery.
- After the one-time SWD flash, a new signed firmware image can be uploaded over
  USB-C through MCUboot + mcumgr, with a working recovery path.

Not in Part 1: animations, local LED feedback, RAT mode management, telemetry,
dashboard, motor, management API, OTA, power tuning and extra hardening.

### 1.1 Fixed constraints

- **MCU/modem:** nRF9151 supports **LTE-M, NB-IoT, GNSS and DECT NR+**. It has
  **no Bluetooth LE radio**. If BLE is ever needed, it requires a separate BLE
  MCU/module; it is not needed for the relay architecture.
- **LEDs:** 15 addressable WS2812-protocol RGB LEDs (`D3`..`D17`) in a daisy
  chain. Data goes from `P0.06` through level shifter `U7` and `R18` to `D3`.
  One broken `DOUT -> DIN` link kills all downstream LEDs.
- **LED power:** `P0.19` controls load switch `U6`. Turn `U6` off whenever the
  heart is dark; the LEDs draw about 1 mA each even while off.
- **Other pins:** `P0.30` button, `P0.31` USB-present detect, `P0.05` motor
  (deferred to Part 2). Battery voltage comes from the modem via `AT%XVBAT`.
- **SIMs:** 4 x **iot-sim.tech Lifetime IoT SIM** (melita.io): 1 GB, 100 SMS,
  10 years, 4FF nano-SIM. There are no spare SIMs.
- **Czech networks:** O2 CZ provides LTE-M; T-Mobile CZ and Vodafone CZ provide
  NB-IoT. The multi-IMSI SIM chooses the available network.
- **APN/roaming:** APN is auto-configured; fallback is `iot.melita.io` with no
  username/password. Data roaming must be allowed.
- **Verify during bring-up:** SIM 1.8 V support, exact APN, LTE-M/NB-IoT
  coverage at the real use locations, and whether roaming grants eDRX.
- **Do not design around:** SMS in the live path, OTA over LTE, PSM for the
  interactive path, or an offline press queue. A press from ten minutes ago is
  not a live touch.

### 1.2 Transport and relay

Both keychains are behind carrier NAT and cannot accept inbound connections, so
both connect outbound to one relay.

- **Transport:** raw TCP relay over TLS 1.3 with normal certificate validation.
  No plaintext or unauthenticated TCP.
- **Rejected for v1:** REST polling (burns battery and adds latency) and MQTT
  (broker persistence/offline queues are wrong for live state). Revisit MQTT
  only if raw TCP faces an unexpected network blocker.
- **Implementation:** one small Go service is the default choice because it is
  a static binary with cheap goroutine fan-out and low memory use. This is a
  convenience choice, not an architectural requirement; it can be rewritten.
- **Framing:** binary, length-delimited, small fixed header with `version`,
  `type`, `device_id`, `group_id`, `session` and `seq`. Reject malformed,
  oversized or unknown-version frames. The exact byte layout is defined in
  `v3/PROTOCOL.md` and implemented by the Go relay.
- **Authentication:** each device has a unique `device_id` and secret token.
  The relay config maps `device_id -> {token, group_id}`. The relay validates
  the token and verifies that every supplied `group_id` matches the configured
  membership.
- **Routing:** fan out an accepted frame to every other currently connected
  device in the same group. Never echo it back to the sender and never route
  across groups.
- **State/offline behavior:** the relay does not store button history or queue
  frames. If a group member is offline, the frame is dropped. A device that is
  still held resends its current `PRESSED` state after reconnecting.
- **ACK/reconnect:** the relay ACKs accepted frames. If the sender gets no ACK
  within about 1 s, it treats the link as dead, reconnects with backoff and
  resends the current state. Relay restarts may drop all sockets; clients
  reconnect automatically.

### 1.3 Button state protocol

Use idempotent **state** frames, not fire-and-forget events:

- `PRESSED(session, seq)` immediately on button-down.
- Repeat `PRESSED(session, seq++)` every **2.5 s** while the button is held.
- `RELEASED(session, seq)` immediately on button-up.
- `session` increments on each new press and must remain monotonic across
  reboots, or the receiver will ignore post-reboot frames as stale. A receiver
  ignores a stale session or old sequence, so a late or reordered `RELEASED`
  cannot turn off a newer press.
- Debounce the physical button for 20-50 ms.
- Keep `local_pressed` and the per-sender `remote_pressed` states separate.
- On a valid remote `PRESSED`, turn the heart on and reset that sender's timer.
  On a matching `RELEASED`, clear that sender's state. If the timer reaches
  **7.5 s** without another `PRESSED`, clear the state and turn the heart off.
- With more than two devices in a group, keep a timer per remote sender and
  keep the heart on while at least one remote member is pressed.
- If the sender reconnects while the button is still down, send `PRESSED`
  immediately instead of waiting for the next refresh.
- A short tap may later get a minimum visible pulse, but that is a Part 2 UX
  detail and must not change the wire protocol.

### 1.4 Minimum power and network behavior

- Attach with LTE-M and NB-IoT enabled, preferring LTE-M when available and
  using NB-IoT as the coverage fallback. Do not build the full manual RAT
  manager yet.
- Enable eDRX with the shortest cycle the network grants. Keep PSM disabled so
  the device remains reachable for live presses.
- Send a device-originated idle keepalive every **120 s** to keep the carrier
  NAT mapping and socket alive. The estimated carrier NAT timeout is 3-15
  minutes; 120 s is deliberately conservative until measured.
- While a local press or remote press is active, keep the modem connected so
  the 2.5 s refresh and release stay responsive. Return to the idle state after
  release or the 7.5 s fail-safe.
- Reconnect with exponential backoff from 2 s up to 300 s, with jitter. Never
  reconnect in a tight loop.
- Low-battery cutoff around **3.4 V**: stop LTE, turn the LEDs off and do not
  restart until the battery recovers or USB power is present.

Minimum settings:

| Setting | Value |
|---|---|
| RAT | LTE-M preferred, NB-IoT fallback; no manual mode manager yet |
| eDRX | shortest granted cycle; PSM off |
| Idle keepalive | 120 s, device to relay |
| Active button refresh | 2500 ms while held |
| Receiver fail-safe | 7500 ms; immediate off on `RELEASED` |
| Relay ACK timeout | ~1000 ms |
| Reconnect backoff | 2 s -> 300 s with jitter |
| Button debounce | 20-50 ms |
| Low-battery cutoff | ~3.4 V |
| Group selection | server config, validated on every frame |
| LED output | all 15 LEDs solid when any remote member is pressed; off otherwise |
| Idle LED supply | `U6` off |

### 1.5 Minimum firmware shape

- C on Zephyr RTOS via nRF Connect SDK (`west` + CMake).
- Keep it small and event-driven, with no blocking sleeps in the main path:
  - modem/transport: LTE attach, eDRX, TLS/TCP, framing, ACK and reconnect;
  - protocol/state: group/session/sequence validation, button state and 7.5 s
    receiver timeout;
  - input: button debounce;
  - output: LED load switch and all 15 LEDs on/off (solid fixed colour);
  - config/power: device ID, group ID, relay host/port, token and tunables in
    NVS/config; battery cutoff.
- Enable the watchdog and force safe outputs on fault or reset: heart off, load
  switch off.
- Build with `sysbuild` as **MCUboot + signed app**. The running app must serve
  mcumgr/SMP on the CP2102N USB-C serial port at 115200 baud so later updates
  work without a probe. This is mandatory, not deferred.
- Flash MCUboot and the first app over SWD using the Raspberry Pi Pico
  procedure in `v3/PROGRAMMING.md`; keep UART logs at 115200 baud for bring-up.
- Because there is no USB auto-reset wire, an uploaded image reboots the app
  into MCUboot for the swap. Provide forced recovery by holding the side button
  while connecting the battery or briefly shorting the `RST` pad to `GND`.
- Shell commands and OTA over LTE remain out of scope for Part 1.
- In Part 1, a local press produces no local LED pattern. The receiver's heart
  turning on is the proof that the round trip works.

### 1.6 Minimum bring-up and acceptance order

Use one board and one SIM before touching the other three:

1. **Board bring-up:** SWD flash of MCUboot + app, UART log, button input, `U6`
   load switch and the full `D3`..`D17` chain.
2. **USB-C update path:** upload a second signed image with `mcumgr` over the
   CP2102N serial port, reset, and confirm the board runs it. Test forced
   recovery through the side button/RST pad without a probe.
3. **SIM/network bring-up:** verify 1.8 V SIM operation, APN/roaming, attach
   and log operator/RAT. Confirm the idle keepalive keeps the relay connection
   alive for at least 10 minutes.
4. **Relay loopback:** two test clients in one group, then in separate groups;
   verify authentication, group isolation, no self-echo and no offline queue.
5. **Protocol faults:** duplicate and reordered frames, stale session IDs, lost
   refresh, lost release (timeout), relay restart, and reconnect while held.
6. **Two real boards, two SIMs:** press, hold, release, simultaneous presses,
   disconnect during hold, reconnect during hold, both directions.
7. **Group isolation with 3+ clients:** two independent groups on one relay,
   with no cross-group traffic.
8. **Low-battery cutoff:** verify LTE and LEDs shut down cleanly.

Do not start Part 2 until this sequence passes.

## Part 2: Nice to have (everything after it works)

Everything below is intentionally deferred. Pick items by value and time; none
of them is required for a working pair.

### 2.1 LED animations and the two-halves feedback

- **Settled UX intent:** each side contributes half the heart. A local press
  lights one alternating half as optimistic "I pressed and tried to send"
  feedback, not delivery confirmation. A remote press lights the complementary
  half. When both sides are pressed, the whole heart is lit.
- **Exact look is still a visual choice:** alternating every-second LEDs versus
  a pulsing/breathing effect can be decided once the boards are in hand.
- **Sweeps:** light the relevant half bottom-to-top over ~0.4 s on activation;
  sweep it off top-to-bottom over ~0.4 s on release or timeout. If an
  interruption happens mid-sweep, reverse from the current position instead of
  jumping.
- **Independent layers:** local and remote layers are separately animated, so
  releasing one side clears only its half.
- **Spatial mapping:** build a fixed mapping from `D3`..`D17` chain order to PCB
  coordinates. Do not assume the daisy-chain order matches bottom-to-top.
- **Short taps:** add a minimum visible pulse so a very quick tap is still seen.
- **Colour/brightness:** choose the heart colour, brightness and fade curve;
  keep current bounded for the small LiPo.
- The `U6` load switch remains off whenever all layers are dark.

### 2.2 Radio and battery optimisation

- **NAT lifetime measurement:** probe at 1, 3, 5, 10, 15 and 30 minutes of
  silence and record the real carrier timeout. Raise the idle keepalive from
  120 s only with measured margin.
- **eDRX/paging tuning:** measure first-press latency and idle current, then
  choose the eDRX cycle and battery capacity from real numbers.
- **Active-session tuning:** measure active current and NB-IoT latency; tune the
  active window, receiver timeout and retry timers if needed.
- **Release Assistance (RAI):** use it for single packets where the network
  grants it.
- **Full RAT mode manager:**
  - modes `auto` (default), `ltem` and `nbiot`;
  - persist and restore the last known-good RAT/PLMN;
  - try LTE-M first, fall back to NB-IoT after a ~60 s attach timeout or
    sustained poor signal;
  - hysteresis and a ~10 minute cooldown so the modem never ping-pongs;
  - never switch RAT during an active button/heart session;
  - shell overrides for testing and logs of RAT/operator/RSRP/RSRQ/SINR.
- **Low-battery UX:** short warning animation or indication before cutoff.
- **Motor:** PWM/haptic feedback through `P0.05` if wanted.
- **Hardware choices:** final LiPo capacity and FPC antenna placement/tuning.

### 2.3 Relay and group improvements

- Management API or small portal for creating groups, registering devices,
  rotating credentials and revoking a device.
- Stress tests for many groups, larger groups and simultaneous presses.
- Prometheus/JSON metrics and structured logs for connected/offline devices,
  groups, reconnect count and dropped stale frames. Never log tokens or message
  contents.
- TLS certificate-pinning plan with rotation, if the operational risk justifies
  it.
- Rate-limit and abuse controls beyond basic frame-size validation.

### 2.4 Telemetry and dashboard

- Piggyback telemetry on the idle keepalive or a separate 1-hour/on-change
  status heartbeat. Never add it to the 2.5 s active refresh.
- Useful fields: battery mV, charging/USB state, RAT, operator/PLMN,
  RSRP/RSRQ/SINR, uptime, reset reason, firmware version, reconnect count and
  active state.
- Use an optional, versioned extension so older firmware and relay versions
  keep working.
- The relay can retain recent metrics in memory/SQLite or expose JSON/Prometheus
  for a dashboard.
- Telemetry is best effort and must never block button handling or keep the
  radio awake longer than the normal heartbeat.

### 2.5 Find mode (cell-based rough location)

An on-demand "where is this keychain?" feature, not continuous tracking. It is
triggered by an authenticated server/owner request and returns a rough last-seen
area, never a claim about who is holding the device.

- **Frames:** server sends `FIND(request_id, flags)` to one device; the device
  replies with `FIND_RESULT(request_id, status, timestamp, serving_cell,
  cells[])`. Find requests are not triggered by another keychain's button and
  location is not included in normal keepalives.
- **Serving cell:** report PLMN/MCC/MNC, TAC, ECI/cell ID, PCI, EARFCN,
  RSRP/RSRQ and timing advance where valid.
- **Neighbours:** use `lte_lc_neighbor_cell_measurement()` with a neighbour/GCI
  search to collect surrounding cell identities and signal measurements (the
  Nordic API supports up to 15 surrounding cells). Confirm support in the
  installed nRF9151 modem firmware. LTE-M is the realistic path; NB-IoT
  neighbour reporting is much more limited and must be tested on the real SIM.
- **Optional GNSS:** the nRF9151 has GNSS, so a later `try_gnss` flag can attempt
  a precise fix first and fall back to cell data if it fails. GNSS is much more
  power-hungry and often unavailable indoors; cell lookup remains the default.
- **Server lookup:** map PLMN/TAC/ECI to a cell/eNodeB sector and known tower
  position using a permitted cell database or a locally calibrated table. ECI
  identifies a cell/sector, not necessarily a physical tower; one tower can host
  several sectors.
- **Position estimate:** combine serving-cell coverage, timing advance,
  neighbour measurements and any known tower coordinates into an estimated
  point plus an uncertainty radius. The map should show the serving cell, known
  neighbours, estimated point, last-update time and confidence, rather than
  pretending tower coordinates are exact.
- **Operational limits:** one scan at a time, rate-limited, with an explicit
  timeout (for example 60 s). Do not run a scan during an active button/heart
  session. A scan wakes the modem for several seconds and costs battery, and no
  result is stored for an offline device.
- **Privacy/security:** find mode is owner/server-initiated only, requires
  authorization, logs each request and keeps location history opt-in and short
  lived. A cell estimate is only a recovery aid and cannot identify a person.

### 2.6 Build, update and extra testing

- Update-flow polish: helper scripts, rollback safeguards and signing-key
  management around the mandatory MCUboot + mcumgr USB-C path.
- OTA over LTE remains a non-goal unless circumstances change.
- BLE provisioning or a BLE companion MCU only if a real need appears; the
  nRF9151 itself has no BLE radio.
- Extended fault-injection tests: malformed/oversized frames, button bounce,
  simultaneous multi-device presses, long idle soak, field coverage tests in
  different locations and relay restart under load.
- Optional indication for a press missed while offline; default remains no
  indication.
- Refactoring and richer diagnostics after the minimum behaviour is proven.

### 2.7 Deferred decisions

- Alternating half-heart versus pulsing/breathing visual treatment.
- Final group management UX (the minimum uses a static server config file).
- Whether missed presses while offline need any non-realtime indication.
- Cell database source/licensing for Find mode and whether to enable an optional
  GNSS attempt or retain a short location history.
- Final LiPo capacity and antenna choice.
