package client

import (
	"testing"
	"time"

	"keychain/protocol"
)

func buttonFrame(frameType protocol.FrameType, device protocol.ID, session uint64, seq uint32) protocol.Frame {
	return protocol.NewFrame(frameType, device, protocol.ID{99}, session, seq, nil)
}

func waitForState(t *testing.T, states <-chan bool, want bool) {
	t.Helper()
	select {
	case got := <-states:
		if got != want {
			t.Fatalf("heart state = %v, want %v", got, want)
		}
	case <-time.After(time.Second):
		t.Fatalf("timed out waiting for heart state %v", want)
	}
}

func assertNoState(t *testing.T, states <-chan bool, wait time.Duration) {
	t.Helper()
	select {
	case got := <-states:
		t.Fatalf("unexpected heart state %v", got)
	case <-time.After(wait):
	}
}

func TestRemoteTrackerPressReleaseAndStaleFrames(t *testing.T) {
	states := make(chan bool, 8)
	tracker := NewRemoteTracker(200*time.Millisecond, func(on bool) { states <- on })
	defer tracker.Close()

	device := protocol.ID{1}
	tracker.HandleFrame(buttonFrame(protocol.TypePressed, device, 5, 10))
	waitForState(t, states, true)

	tracker.HandleFrame(buttonFrame(protocol.TypePressed, device, 5, 10))
	tracker.HandleFrame(buttonFrame(protocol.TypePressed, device, 4, 100))
	tracker.HandleFrame(buttonFrame(protocol.TypeReleased, device, 5, 9))
	assertNoState(t, states, 40*time.Millisecond)

	tracker.HandleFrame(buttonFrame(protocol.TypeReleased, device, 5, 11))
	waitForState(t, states, false)

	tracker.HandleFrame(buttonFrame(protocol.TypePressed, device, 4, 101))
	tracker.HandleFrame(buttonFrame(protocol.TypePressed, device, 5, 11))
	assertNoState(t, states, 40*time.Millisecond)

	tracker.HandleFrame(buttonFrame(protocol.TypePressed, device, 6, 1))
	waitForState(t, states, true)
	tracker.HandleFrame(buttonFrame(protocol.TypeReleased, device, 5, 12))
	assertNoState(t, states, 40*time.Millisecond)
	tracker.HandleFrame(buttonFrame(protocol.TypeReleased, device, 6, 2))
	waitForState(t, states, false)
}

func TestRemoteTrackerTimeoutAndRefresh(t *testing.T) {
	states := make(chan bool, 8)
	tracker := NewRemoteTracker(200*time.Millisecond, func(on bool) { states <- on })
	defer tracker.Close()

	device := protocol.ID{1}
	tracker.HandleFrame(buttonFrame(protocol.TypePressed, device, 1, 1))
	waitForState(t, states, true)

	time.Sleep(80 * time.Millisecond)
	tracker.HandleFrame(buttonFrame(protocol.TypePressed, device, 1, 2))
	time.Sleep(50 * time.Millisecond)
	assertNoState(t, states, 20*time.Millisecond)

	waitForState(t, states, false)
}

func TestRemoteTrackerAnyRemoteKeepsHeartOn(t *testing.T) {
	states := make(chan bool, 8)
	tracker := NewRemoteTracker(500*time.Millisecond, func(on bool) { states <- on })
	defer tracker.Close()

	first := protocol.ID{1}
	second := protocol.ID{2}
	tracker.HandleFrame(buttonFrame(protocol.TypePressed, first, 1, 1))
	waitForState(t, states, true)
	tracker.HandleFrame(buttonFrame(protocol.TypePressed, second, 1, 1))
	tracker.HandleFrame(buttonFrame(protocol.TypeReleased, first, 1, 2))
	assertNoState(t, states, 30*time.Millisecond)
	if !tracker.On() {
		t.Fatal("tracker turned off while second sender is still pressed")
	}
	tracker.HandleFrame(buttonFrame(protocol.TypeReleased, second, 1, 2))
	waitForState(t, states, false)
}
