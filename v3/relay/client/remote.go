package client

import (
	"sync"
	"time"

	"keychain/protocol"
)

const DefaultRemoteTimeout = 7500 * time.Millisecond

type remoteState struct {
	hasSession bool
	session    uint64
	lastSeq    uint32
	pressed    bool
	timer      *time.Timer
	timerGen   uint64
}

type RemoteTracker struct {
	timeout  time.Duration
	onChange func(bool)
	mu       sync.Mutex
	senders  map[protocol.ID]*remoteState
	on       bool
	closed   bool
}

func NewRemoteTracker(timeout time.Duration, onChange func(bool)) *RemoteTracker {
	if timeout <= 0 {
		timeout = DefaultRemoteTimeout
	}
	return &RemoteTracker{
		timeout:  timeout,
		onChange: onChange,
		senders:  make(map[protocol.ID]*remoteState),
	}
}

func (t *RemoteTracker) HandleFrame(frame protocol.Frame) {
	if frame.Type != protocol.TypePressed && frame.Type != protocol.TypeReleased {
		return
	}
	if frame.Session == 0 {
		return
	}

	t.mu.Lock()
	if t.closed {
		t.mu.Unlock()
		return
	}
	state := t.senders[frame.DeviceID]
	if state == nil {
		state = &remoteState{}
		t.senders[frame.DeviceID] = state
	}

	accepted := false
	switch {
	case !state.hasSession || frame.Session > state.session:
		state.hasSession = true
		state.session = frame.Session
		state.lastSeq = frame.Seq
		accepted = true
	case frame.Session == state.session && frame.Seq > state.lastSeq:
		state.lastSeq = frame.Seq
		accepted = true
	}
	if !accepted {
		t.mu.Unlock()
		return
	}

	state.timerGen++
	if state.timer != nil {
		state.timer.Stop()
		state.timer = nil
	}

	if frame.Type == protocol.TypePressed {
		state.pressed = true
		gen := state.timerGen
		session := state.session
		deviceID := frame.DeviceID
		state.timer = time.AfterFunc(t.timeout, func() {
			t.expire(deviceID, session, gen)
		})
	} else {
		state.pressed = false
	}

	changed, newState := t.recalculateLocked()
	onChange := t.onChange
	t.mu.Unlock()

	if changed && onChange != nil {
		onChange(newState)
	}
}

func (t *RemoteTracker) expire(deviceID protocol.ID, session uint64, generation uint64) {
	t.mu.Lock()
	if t.closed {
		t.mu.Unlock()
		return
	}
	state := t.senders[deviceID]
	if state == nil || !state.pressed || state.session != session || state.timerGen != generation {
		t.mu.Unlock()
		return
	}
	state.pressed = false
	state.timer = nil
	changed, newState := t.recalculateLocked()
	onChange := t.onChange
	t.mu.Unlock()

	if changed && onChange != nil {
		onChange(newState)
	}
}

func (t *RemoteTracker) recalculateLocked() (bool, bool) {
	next := false
	for _, state := range t.senders {
		if state.pressed {
			next = true
			break
		}
	}
	if next == t.on {
		return false, next
	}
	t.on = next
	return true, next
}

func (t *RemoteTracker) On() bool {
	t.mu.Lock()
	defer t.mu.Unlock()
	return t.on
}

func (t *RemoteTracker) Close() {
	t.mu.Lock()
	defer t.mu.Unlock()
	if t.closed {
		return
	}
	t.closed = true
	for _, state := range t.senders {
		if state.timer != nil {
			state.timer.Stop()
		}
	}
	t.senders = nil
}
