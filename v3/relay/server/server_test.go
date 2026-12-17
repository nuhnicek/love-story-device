package server_test

import (
	"context"
	"crypto/tls"
	"crypto/x509"
	"encoding/binary"
	"errors"
	"io"
	"log/slog"
	"net"
	"os"
	"testing"
	"time"

	"keychain/client"
	"keychain/internal/devcert"
	"keychain/protocol"
	relayserver "keychain/server"
)

func makeDevice(deviceByte, groupByte byte) relayserver.Device {
	var deviceID protocol.ID
	var groupID protocol.ID
	var token protocol.Token
	deviceID[0] = deviceByte
	groupID[0] = groupByte
	for index := range token {
		token[index] = deviceByte
	}
	return relayserver.Device{DeviceID: deviceID, GroupID: groupID, Token: token}
}

func discardLogger() *slog.Logger {
	return slog.New(slog.NewTextHandler(io.Discard, nil))
}

func startTestServer(t *testing.T, devices []relayserver.Device) (string, *x509.CertPool) {
	t.Helper()
	return startTestServerWithIdle(t, devices, 10*time.Second)
}

func startTestServerWithIdle(t *testing.T, devices []relayserver.Device, idleTimeout time.Duration) (string, *x509.CertPool) {
	t.Helper()
	paths, err := devcert.Generate(t.TempDir())
	if err != nil {
		t.Fatalf("devcert.Generate() error = %v", err)
	}
	caPEM, err := os.ReadFile(paths.CAFile)
	if err != nil {
		t.Fatalf("read CA: %v", err)
	}
	pool := x509.NewCertPool()
	if !pool.AppendCertsFromPEM(caPEM) {
		t.Fatal("failed to parse test CA")
	}

	cfg := relayserver.Config{
		ListenAddr:       "127.0.0.1:0",
		CertFile:         paths.CertFile,
		KeyFile:          paths.KeyFile,
		HandshakeTimeout: 2 * time.Second,
		WriteTimeout:     time.Second,
		IdleTimeout:      idleTimeout,
		MaxPayloadBytes:  protocol.MaxPayloadBytes,
		Devices:          devices,
	}
	srv, err := relayserver.New(cfg, discardLogger())
	if err != nil {
		t.Fatalf("server.New() error = %v", err)
	}
	listener, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatalf("net.Listen() error = %v", err)
	}

	ctx, cancel := context.WithCancel(context.Background())
	serveErr := make(chan error, 1)
	go func() {
		serveErr <- srv.Serve(ctx, listener)
	}()
	t.Cleanup(func() {
		cancel()
		_ = listener.Close()
		select {
		case err := <-serveErr:
			if err != nil {
				t.Errorf("Serve() error = %v", err)
			}
		case <-time.After(3 * time.Second):
			t.Error("timed out waiting for relay shutdown")
		}
	})
	return listener.Addr().String(), pool
}

func connectDevice(t *testing.T, addr string, pool *x509.CertPool, device relayserver.Device) *client.Session {
	t.Helper()
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	session, err := client.Connect(ctx, client.Config{
		Addr:         addr,
		ServerName:   "relay.local",
		RootCAs:      pool,
		DeviceID:     device.DeviceID,
		GroupID:      device.GroupID,
		Token:        device.Token,
		DialTimeout:  2 * time.Second,
		AckTimeout:   500 * time.Millisecond,
		WriteTimeout: time.Second,
	})
	if err != nil {
		t.Fatalf("client.Connect() error = %v", err)
	}
	t.Cleanup(func() { _ = session.Close() })
	return session
}

func dialRawTLS(t *testing.T, addr string, pool *x509.CertPool) *tls.Conn {
	t.Helper()
	conn, err := tls.DialWithDialer(&net.Dialer{Timeout: 2 * time.Second}, "tcp", addr, &tls.Config{
		MinVersion: tls.VersionTLS13,
		ServerName: "relay.local",
		RootCAs:    pool,
	})
	if err != nil {
		t.Fatalf("tls.DialWithDialer() error = %v", err)
	}
	t.Cleanup(func() { _ = conn.Close() })
	return conn
}

func rawHello(t *testing.T, conn *tls.Conn, device relayserver.Device) {
	t.Helper()
	if err := conn.SetDeadline(time.Now().Add(2 * time.Second)); err != nil {
		t.Fatal(err)
	}
	hello := protocol.NewFrame(protocol.TypeHello, device.DeviceID, device.GroupID, 0, 0, device.Token[:])
	if err := protocol.WriteFrame(conn, hello); err != nil {
		t.Fatalf("write HELLO: %v", err)
	}
	reply, err := protocol.ReadFrame(conn, protocol.MaxPayloadBytes)
	if err != nil {
		t.Fatalf("read HELLO_OK: %v", err)
	}
	if reply.Type != protocol.TypeHelloOK {
		t.Fatalf("HELLO reply type = %s, want HELLO_OK", reply.Type)
	}
}

func sendState(t *testing.T, session *client.Session, frameType protocol.FrameType, sessionID uint64, seq uint32) {
	t.Helper()
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	if err := session.SendState(ctx, frameType, sessionID, seq); err != nil {
		t.Fatalf("SendState(%s, %d, %d) error = %v", frameType, sessionID, seq, err)
	}
}

func mustReceiveFrame(t *testing.T, session *client.Session, timeout time.Duration) protocol.Frame {
	t.Helper()
	select {
	case frame, ok := <-session.Incoming():
		if !ok {
			t.Fatalf("session closed before expected frame: %v", session.Err())
		}
		return frame
	case <-time.After(timeout):
		t.Fatal("timed out waiting for frame")
		return protocol.Frame{}
	}
}

func assertNoFrame(t *testing.T, session *client.Session, wait time.Duration) {
	t.Helper()
	select {
	case frame, ok := <-session.Incoming():
		if !ok {
			t.Fatalf("session closed while waiting for silence: %v", session.Err())
		}
		t.Fatalf("unexpected frame %s from %s session=%d seq=%d", frame.Type, frame.DeviceID, frame.Session, frame.Seq)
	case <-time.After(wait):
	}
}

func assertPeeredError(t *testing.T, err error, want protocol.ErrorCode) {
	t.Helper()
	var peerErr *protocol.PeerError
	if !errors.As(err, &peerErr) {
		t.Fatalf("error = %v, want *protocol.PeerError", err)
	}
	if peerErr.Code != want {
		t.Fatalf("error code = %s, want %s (%v)", peerErr.Code, want, err)
	}
}

func TestAuthenticationSuccessAndFailure(t *testing.T) {
	deviceA := makeDevice(1, 10)
	deviceC := makeDevice(3, 20)
	addr, pool := startTestServer(t, []relayserver.Device{deviceA, deviceC})

	connectDevice(t, addr, pool, deviceA)

	badToken := deviceA
	badToken.Token[0] ^= 0xFF
	_, err := client.Connect(context.Background(), client.Config{
		Addr:       addr,
		ServerName: "relay.local",
		RootCAs:    pool,
		DeviceID:   badToken.DeviceID,
		GroupID:    badToken.GroupID,
		Token:      badToken.Token,
	})
	assertPeeredError(t, err, protocol.ErrCodeUnauthorized)

	wrongGroup := deviceA
	wrongGroup.GroupID = deviceC.GroupID
	_, err = client.Connect(context.Background(), client.Config{
		Addr:       addr,
		ServerName: "relay.local",
		RootCAs:    pool,
		DeviceID:   wrongGroup.DeviceID,
		GroupID:    wrongGroup.GroupID,
		Token:      wrongGroup.Token,
	})
	assertPeeredError(t, err, protocol.ErrCodeWrongGroup)
}

func TestGroupFanoutAckNoSelfEchoAndKeepalive(t *testing.T) {
	deviceA := makeDevice(1, 10)
	deviceB := makeDevice(2, 10)
	deviceC := makeDevice(3, 20)
	addr, pool := startTestServer(t, []relayserver.Device{deviceA, deviceB, deviceC})

	sessionA := connectDevice(t, addr, pool, deviceA)
	sessionB := connectDevice(t, addr, pool, deviceB)
	sessionC := connectDevice(t, addr, pool, deviceC)

	sendState(t, sessionA, protocol.TypePressed, 1, 1)
	frame := mustReceiveFrame(t, sessionB, time.Second)
	if frame.Type != protocol.TypePressed || frame.DeviceID != deviceA.DeviceID || frame.GroupID != deviceA.GroupID || frame.Session != 1 || frame.Seq != 1 || len(frame.Payload) != 0 {
		t.Fatalf("unexpected fanout frame: %#v", frame)
	}
	assertNoFrame(t, sessionA, 150*time.Millisecond)
	assertNoFrame(t, sessionC, 150*time.Millisecond)

	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	if err := sessionA.Keepalive(ctx); err != nil {
		cancel()
		t.Fatalf("Keepalive() error = %v", err)
	}
	cancel()
	assertNoFrame(t, sessionB, 150*time.Millisecond)

	sendState(t, sessionB, protocol.TypeReleased, 1, 2)
	released := mustReceiveFrame(t, sessionA, time.Second)
	if released.Type != protocol.TypeReleased || released.DeviceID != deviceB.DeviceID || released.Session != 1 || released.Seq != 2 {
		t.Fatalf("unexpected release frame: %#v", released)
	}
	assertNoFrame(t, sessionB, 150*time.Millisecond)
	assertNoFrame(t, sessionC, 150*time.Millisecond)

	sendState(t, sessionC, protocol.TypePressed, 1, 1)
	assertNoFrame(t, sessionA, 150*time.Millisecond)
	assertNoFrame(t, sessionB, 150*time.Millisecond)
}

func TestNoOfflineQueueAndReconnectWhileHeld(t *testing.T) {
	deviceA := makeDevice(1, 10)
	deviceB := makeDevice(2, 10)
	addr, pool := startTestServer(t, []relayserver.Device{deviceA, deviceB})

	sessionA := connectDevice(t, addr, pool, deviceA)
	sendState(t, sessionA, protocol.TypePressed, 1, 1)

	sessionB := connectDevice(t, addr, pool, deviceB)
	assertNoFrame(t, sessionB, 150*time.Millisecond)

	sendState(t, sessionA, protocol.TypePressed, 1, 2)
	frame := mustReceiveFrame(t, sessionB, time.Second)
	if frame.Type != protocol.TypePressed || frame.Session != 1 || frame.Seq != 2 {
		t.Fatalf("unexpected frame after B connected: %#v", frame)
	}

	_ = sessionA.Close()
	reconnectedA := connectDevice(t, addr, pool, deviceA)
	sendState(t, reconnectedA, protocol.TypePressed, 1, 3)
	frame = mustReceiveFrame(t, sessionB, time.Second)
	if frame.Type != protocol.TypePressed || frame.DeviceID != deviceA.DeviceID || frame.Session != 1 || frame.Seq != 3 {
		t.Fatalf("unexpected frame after reconnect: %#v", frame)
	}
}

func TestNewConnectionReplacesOldDeviceConnection(t *testing.T) {
	deviceA := makeDevice(1, 10)
	deviceB := makeDevice(2, 10)
	addr, pool := startTestServer(t, []relayserver.Device{deviceA, deviceB})

	oldA := connectDevice(t, addr, pool, deviceA)
	sessionB := connectDevice(t, addr, pool, deviceB)
	newA := connectDevice(t, addr, pool, deviceA)

	select {
	case <-oldA.Done():
	case <-time.After(2 * time.Second):
		t.Fatal("old connection was not closed after replacement")
	}

	sendState(t, newA, protocol.TypePressed, 1, 1)
	frame := mustReceiveFrame(t, sessionB, time.Second)
	if frame.DeviceID != deviceA.DeviceID || frame.Session != 1 || frame.Seq != 1 {
		t.Fatalf("unexpected frame after replacement: %#v", frame)
	}
	assertNoFrame(t, sessionB, 150*time.Millisecond)
}

func TestWrongGroupOnWireIsRejected(t *testing.T) {
	deviceA := makeDevice(1, 10)
	deviceB := makeDevice(2, 10)
	deviceC := makeDevice(3, 20)
	addr, pool := startTestServer(t, []relayserver.Device{deviceA, deviceB, deviceC})
	sessionB := connectDevice(t, addr, pool, deviceB)

	conn := dialRawTLS(t, addr, pool)
	rawHello(t, conn, deviceA)
	bad := protocol.NewFrame(protocol.TypePressed, deviceA.DeviceID, deviceC.GroupID, 1, 1, nil)
	if err := protocol.WriteFrame(conn, bad); err != nil {
		t.Fatalf("write bad frame: %v", err)
	}
	reply, err := protocol.ReadFrame(conn, protocol.MaxPayloadBytes)
	if err != nil {
		t.Fatalf("read error reply: %v", err)
	}
	if reply.Type != protocol.TypeError {
		t.Fatalf("reply type = %s, want ERROR", reply.Type)
	}
	code, _, err := protocol.ParseErrorPayload(reply.Payload)
	if err != nil {
		t.Fatalf("parse ERROR payload: %v", err)
	}
	if code != protocol.ErrCodeWrongGroup {
		t.Fatalf("error code = %s, want %s", code, protocol.ErrCodeWrongGroup)
	}
	assertNoFrame(t, sessionB, 150*time.Millisecond)
}

func TestOversizedFrameIsRejected(t *testing.T) {
	deviceA := makeDevice(1, 10)
	addr, pool := startTestServer(t, []relayserver.Device{deviceA})
	conn := dialRawTLS(t, addr, pool)
	rawHello(t, conn, deviceA)

	var header [protocol.HeaderSize]byte
	header[0] = protocol.Version
	header[1] = byte(protocol.TypePressed)
	binary.BigEndian.PutUint64(header[8:16], 1)
	binary.BigEndian.PutUint32(header[4:8], 1)
	copy(header[16:24], deviceA.DeviceID[:])
	copy(header[24:32], deviceA.GroupID[:])
	binary.BigEndian.PutUint32(header[32:36], protocol.MaxPayloadBytes+1)
	if _, err := conn.Write(header[:]); err != nil {
		t.Fatalf("write oversized header: %v", err)
	}

	reply, err := protocol.ReadFrame(conn, protocol.MaxPayloadBytes)
	if err != nil {
		t.Fatalf("read error reply: %v", err)
	}
	if reply.Type != protocol.TypeError {
		t.Fatalf("reply type = %s, want ERROR", reply.Type)
	}
	code, _, err := protocol.ParseErrorPayload(reply.Payload)
	if err != nil {
		t.Fatalf("parse ERROR payload: %v", err)
	}
	if code != protocol.ErrCodeMalformed {
		t.Fatalf("error code = %s, want %s", code, protocol.ErrCodeMalformed)
	}
}

func TestRelayDropsIdleConnection(t *testing.T) {
	deviceA := makeDevice(1, 10)
	addr, pool := startTestServerWithIdle(t, []relayserver.Device{deviceA}, 100*time.Millisecond)
	session := connectDevice(t, addr, pool, deviceA)

	select {
	case <-session.Done():
	case <-time.After(2 * time.Second):
		t.Fatal("relay did not close idle connection")
	}
}
