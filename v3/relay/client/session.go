package client

import (
	"context"
	"crypto/tls"
	"crypto/x509"
	"errors"
	"fmt"
	"net"
	"sync"
	"sync/atomic"
	"time"

	"keychain/protocol"
)

var (
	ErrAckTimeout = errors.New("client: ACK timeout")
	ErrClosed     = errors.New("client: connection closed")
)

type Config struct {
	Addr         string
	ServerName   string
	RootCAs      *x509.CertPool
	DeviceID     protocol.ID
	GroupID      protocol.ID
	Token        protocol.Token
	DialTimeout  time.Duration
	AckTimeout   time.Duration
	WriteTimeout time.Duration
}

type ackKey struct {
	session uint64
	seq     uint32
}

type Session struct {
	cfg          Config
	conn         *tls.Conn
	writeMu      sync.Mutex
	pendingMu    sync.Mutex
	pending      map[ackKey]chan struct{}
	incoming     chan protocol.Frame
	done         chan struct{}
	closeOnce    sync.Once
	errMu        sync.Mutex
	err          error
	keepaliveSeq atomic.Uint32
}

func Connect(ctx context.Context, cfg Config) (*Session, error) {
	if err := normalizeConfig(&cfg); err != nil {
		return nil, err
	}

	tlsDialer := &tls.Dialer{
		NetDialer: &net.Dialer{Timeout: cfg.DialTimeout},
		Config: &tls.Config{
			MinVersion: tls.VersionTLS13,
			ServerName: cfg.ServerName,
			RootCAs:    cfg.RootCAs,
		},
	}
	rawConn, err := tlsDialer.DialContext(ctx, "tcp", cfg.Addr)
	if err != nil {
		return nil, fmt.Errorf("dial relay: %w", err)
	}
	conn, ok := rawConn.(*tls.Conn)
	if !ok {
		rawConn.Close()
		return nil, errors.New("dial relay: connection is not TLS")
	}

	deadline := time.Now().Add(cfg.DialTimeout)
	if ctxDeadline, ok := ctx.Deadline(); ok && ctxDeadline.Before(deadline) {
		deadline = ctxDeadline
	}
	if err := conn.SetDeadline(deadline); err != nil {
		conn.Close()
		return nil, fmt.Errorf("set handshake deadline: %w", err)
	}

	hello := protocol.NewFrame(protocol.TypeHello, cfg.DeviceID, cfg.GroupID, 0, 0, cfg.Token[:])
	if err := protocol.WriteFrame(conn, hello); err != nil {
		conn.Close()
		return nil, fmt.Errorf("send HELLO: %w", err)
	}
	reply, err := protocol.ReadFrame(conn, protocol.MaxPayloadBytes)
	if err != nil {
		conn.Close()
		return nil, fmt.Errorf("read HELLO reply: %w", err)
	}
	switch reply.Type {
	case protocol.TypeHelloOK:
		if reply.DeviceID != cfg.DeviceID || reply.GroupID != cfg.GroupID || reply.Session != 0 || reply.Seq != 0 || len(reply.Payload) != 0 {
			conn.Close()
			return nil, errors.New("invalid HELLO_OK frame")
		}
	case protocol.TypeError:
		code, message, parseErr := protocol.ParseErrorPayload(reply.Payload)
		conn.Close()
		if parseErr != nil {
			return nil, fmt.Errorf("server rejected HELLO with invalid error payload: %w", parseErr)
		}
		return nil, &protocol.PeerError{Code: code, Message: message}
	default:
		conn.Close()
		return nil, fmt.Errorf("unexpected HELLO reply type %s", reply.Type)
	}
	if err := conn.SetDeadline(time.Time{}); err != nil {
		conn.Close()
		return nil, fmt.Errorf("clear handshake deadline: %w", err)
	}

	session := &Session{
		cfg:      cfg,
		conn:     conn,
		pending:  make(map[ackKey]chan struct{}),
		incoming: make(chan protocol.Frame, 64),
		done:     make(chan struct{}),
	}
	go session.readLoop()
	return session, nil
}

func normalizeConfig(cfg *Config) error {
	if cfg.Addr == "" {
		return errors.New("relay address is required")
	}
	if cfg.DeviceID.IsZero() {
		return errors.New("device ID is required")
	}
	if cfg.GroupID.IsZero() {
		return errors.New("group ID is required")
	}
	if cfg.Token.IsZero() {
		return errors.New("token is required")
	}
	if cfg.ServerName == "" {
		host, _, err := net.SplitHostPort(cfg.Addr)
		if err != nil {
			return fmt.Errorf("parse relay address: %w", err)
		}
		cfg.ServerName = host
	}
	if cfg.ServerName == "" {
		return errors.New("TLS server name is required")
	}
	if cfg.DialTimeout <= 0 {
		cfg.DialTimeout = 5 * time.Second
	}
	if cfg.AckTimeout <= 0 {
		cfg.AckTimeout = time.Second
	}
	if cfg.WriteTimeout <= 0 {
		cfg.WriteTimeout = 2 * time.Second
	}
	return nil
}

func (s *Session) Incoming() <-chan protocol.Frame {
	return s.incoming
}

func (s *Session) Done() <-chan struct{} {
	return s.done
}

func (s *Session) Err() error {
	s.errMu.Lock()
	defer s.errMu.Unlock()
	return s.err
}

func (s *Session) Close() error {
	s.closeWithErr(ErrClosed)
	return nil
}

func (s *Session) SendState(ctx context.Context, frameType protocol.FrameType, session uint64, seq uint32) error {
	if frameType != protocol.TypePressed && frameType != protocol.TypeReleased {
		return fmt.Errorf("invalid button frame type %s", frameType)
	}
	if session == 0 {
		return errors.New("button frame session must be non-zero")
	}
	frame := protocol.NewFrame(frameType, s.cfg.DeviceID, s.cfg.GroupID, session, seq, nil)
	return s.sendAndWaitAck(ctx, frame)
}

func (s *Session) Keepalive(ctx context.Context) error {
	seq := s.keepaliveSeq.Add(1)
	frame := protocol.NewFrame(protocol.TypeKeepalive, s.cfg.DeviceID, s.cfg.GroupID, 0, seq, nil)
	return s.sendAndWaitAck(ctx, frame)
}

func (s *Session) sendAndWaitAck(ctx context.Context, frame protocol.Frame) error {
	key := ackKey{session: frame.Session, seq: frame.Seq}
	ackCh := make(chan struct{})

	s.pendingMu.Lock()
	select {
	case <-s.done:
		s.pendingMu.Unlock()
		return s.terminalError()
	default:
	}
	if _, exists := s.pending[key]; exists {
		s.pendingMu.Unlock()
		return fmt.Errorf("frame session=%d seq=%d already pending", frame.Session, frame.Seq)
	}
	s.pending[key] = ackCh
	s.pendingMu.Unlock()

	if err := s.writeFrame(frame); err != nil {
		s.removePending(key, ackCh)
		return err
	}

	timer := time.NewTimer(s.cfg.AckTimeout)
	defer timer.Stop()

	select {
	case <-ackCh:
		return nil
	case <-s.done:
		s.removePending(key, ackCh)
		return s.terminalError()
	case <-ctx.Done():
		s.removePending(key, ackCh)
		return ctx.Err()
	case <-timer.C:
		s.removePending(key, ackCh)
		s.closeWithErr(ErrAckTimeout)
		return ErrAckTimeout
	}
}

func (s *Session) removePending(key ackKey, ch chan struct{}) {
	s.pendingMu.Lock()
	if current, ok := s.pending[key]; ok && current == ch {
		delete(s.pending, key)
	}
	s.pendingMu.Unlock()
}

func (s *Session) writeFrame(frame protocol.Frame) error {
	s.writeMu.Lock()
	defer s.writeMu.Unlock()

	select {
	case <-s.done:
		return s.terminalError()
	default:
	}
	if err := s.conn.SetWriteDeadline(time.Now().Add(s.cfg.WriteTimeout)); err != nil {
		s.closeWithErr(err)
		return err
	}
	if err := protocol.WriteFrame(s.conn, frame); err != nil {
		s.closeWithErr(err)
		return err
	}
	return nil
}

func (s *Session) readLoop() {
	defer close(s.incoming)
	for {
		frame, err := protocol.ReadFrame(s.conn, protocol.MaxPayloadBytes)
		if err != nil {
			s.closeWithErr(err)
			return
		}
		switch frame.Type {
		case protocol.TypeACK:
			if frame.DeviceID != s.cfg.DeviceID || frame.GroupID != s.cfg.GroupID {
				continue
			}
			key := ackKey{session: frame.Session, seq: frame.Seq}
			s.pendingMu.Lock()
			ackCh := s.pending[key]
			if ackCh != nil {
				delete(s.pending, key)
			}
			s.pendingMu.Unlock()
			if ackCh != nil {
				close(ackCh)
			}
		case protocol.TypeError:
			code, message, parseErr := protocol.ParseErrorPayload(frame.Payload)
			if parseErr != nil {
				s.closeWithErr(parseErr)
			} else {
				s.closeWithErr(&protocol.PeerError{Code: code, Message: message})
			}
			return
		case protocol.TypePressed, protocol.TypeReleased:
			if frame.GroupID != s.cfg.GroupID || frame.DeviceID == s.cfg.DeviceID {
				continue
			}
			select {
			case s.incoming <- frame:
			case <-s.done:
				return
			}
		}
	}
}

func (s *Session) closeWithErr(err error) {
	s.errMu.Lock()
	if s.err == nil && err != nil {
		s.err = err
	}
	s.errMu.Unlock()
	s.closeOnce.Do(func() {
		close(s.done)
		_ = s.conn.Close()
	})
}

func (s *Session) terminalError() error {
	if err := s.Err(); err != nil {
		return err
	}
	return ErrClosed
}
