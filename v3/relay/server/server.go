package server

import (
	"context"
	"crypto/tls"
	"errors"
	"fmt"
	"io"
	"log/slog"
	"net"
	"sync"
	"time"

	"keychain/protocol"
)

const sendQueueSize = 64

var errConnectionDropped = errors.New("connection dropped")

type Server struct {
	cfg       Config
	tlsConfig *tls.Config
	logger    *slog.Logger
	devices   map[protocol.ID]Device

	mu       sync.Mutex
	conns    map[*clientConn]struct{}
	byDevice map[protocol.ID]*clientConn
	closing  bool
	wg       sync.WaitGroup
}

func New(cfg Config, logger *slog.Logger) (*Server, error) {
	cfg = cfg.withDefaults()
	if err := cfg.Validate(); err != nil {
		return nil, err
	}
	cert, err := tls.LoadX509KeyPair(cfg.CertFile, cfg.KeyFile)
	if err != nil {
		return nil, fmt.Errorf("load TLS keypair: %w", err)
	}
	devices, err := cfg.deviceMap()
	if err != nil {
		return nil, err
	}
	if logger == nil {
		logger = slog.New(slog.NewTextHandler(io.Discard, nil))
	}

	return &Server{
		cfg: cfg,
		tlsConfig: &tls.Config{
			MinVersion:   tls.VersionTLS13,
			Certificates: []tls.Certificate{cert},
		},
		logger:   logger,
		devices:  devices,
		conns:    make(map[*clientConn]struct{}),
		byDevice: make(map[protocol.ID]*clientConn),
	}, nil
}

func (s *Server) ListenAndServe(ctx context.Context) error {
	listener, err := net.Listen("tcp", s.cfg.ListenAddr)
	if err != nil {
		return err
	}
	return s.Serve(ctx, listener)
}

func (s *Server) Serve(ctx context.Context, listener net.Listener) error {
	tlsListener := tls.NewListener(listener, s.tlsConfig)
	stopShutdown := make(chan struct{})
	go func() {
		select {
		case <-ctx.Done():
			_ = tlsListener.Close()
			s.closeAll()
		case <-stopShutdown:
		}
	}()
	defer close(stopShutdown)

	var serveErr error
	for {
		conn, err := tlsListener.Accept()
		if err != nil {
			if ctx.Err() == nil && !errors.Is(err, net.ErrClosed) {
				serveErr = err
				s.closeAll()
			}
			break
		}
		s.wg.Add(1)
		go func() {
			defer s.wg.Done()
			s.handleConn(conn)
		}()
	}
	s.wg.Wait()
	return serveErr
}

func (s *Server) handleConn(conn net.Conn) {
	c := newClientConn(conn, s.cfg.WriteTimeout)
	if !s.addConn(c) {
		c.close()
		<-c.writerDone
		return
	}
	defer func() {
		s.removeConn(c)
		c.close()
		<-c.writerDone
	}()

	if err := conn.SetReadDeadline(time.Now().Add(s.cfg.HandshakeTimeout)); err != nil {
		return
	}
	hello, err := protocol.ReadFrame(conn, s.cfg.MaxPayloadBytes)
	if err != nil {
		if code, ok := protocolReadErrorCode(err); ok {
			c.sendErrorAndClose(code, err.Error())
		}
		return
	}
	if err := s.authenticate(c, hello); err != nil {
		if errors.Is(err, errConnectionDropped) {
			return
		}
		var peerErr *protocol.PeerError
		if errors.As(err, &peerErr) {
			s.logger.Warn("rejected connection", "remote", conn.RemoteAddr().String(), "code", peerErr.Code.String(), "message", peerErr.Message)
			c.sendErrorAndClose(peerErr.Code, peerErr.Message)
		} else {
			s.logger.Error("authentication internal error", "error", err)
			c.sendErrorAndClose(protocol.ErrCodeInternal, "internal error")
		}
		return
	}

	for {
		if err := conn.SetReadDeadline(time.Now().Add(s.cfg.IdleTimeout)); err != nil {
			return
		}
		frame, err := protocol.ReadFrame(conn, s.cfg.MaxPayloadBytes)
		if err != nil {
			if code, ok := protocolReadErrorCode(err); ok {
				s.logger.Warn("protocol error", "device_id", c.deviceID.String(), "error", err)
				c.sendErrorAndClose(code, err.Error())
			}
			return
		}
		if c.isClosed() {
			return
		}
		if err := s.processFrame(c, frame); err != nil {
			if errors.Is(err, errConnectionDropped) {
				return
			}
			var peerErr *protocol.PeerError
			if errors.As(err, &peerErr) {
				s.logger.Warn("rejected frame", "device_id", c.deviceID.String(), "code", peerErr.Code.String(), "message", peerErr.Message)
				c.sendErrorAndClose(peerErr.Code, peerErr.Message)
			} else {
				s.logger.Error("process frame failed", "device_id", c.deviceID.String(), "error", err)
				c.sendErrorAndClose(protocol.ErrCodeInternal, "internal error")
			}
			return
		}
	}
}

func (s *Server) authenticate(c *clientConn, frame protocol.Frame) error {
	if frame.Type != protocol.TypeHello {
		return &protocol.PeerError{Code: protocol.ErrCodeProtocol, Message: "HELLO must be the first frame"}
	}
	if frame.Session != 0 || frame.Seq != 0 || len(frame.Payload) != protocol.TokenSize {
		return &protocol.PeerError{Code: protocol.ErrCodeMalformed, Message: "invalid HELLO frame"}
	}

	device, ok := s.devices[frame.DeviceID]
	if !ok {
		return &protocol.PeerError{Code: protocol.ErrCodeUnauthorized, Message: "authentication failed"}
	}
	var suppliedToken protocol.Token
	copy(suppliedToken[:], frame.Payload)
	if !device.Token.Equal(suppliedToken) {
		return &protocol.PeerError{Code: protocol.ErrCodeUnauthorized, Message: "authentication failed"}
	}
	if frame.GroupID != device.GroupID {
		return &protocol.PeerError{Code: protocol.ErrCodeWrongGroup, Message: "group does not match device"}
	}

	old, ok := s.register(c, device)
	if !ok {
		return errConnectionDropped
	}
	if old != nil {
		old.close()
		s.logger.Info("replaced existing device connection", "device_id", device.DeviceID.String())
	}

	helloOK, err := protocol.Encode(protocol.NewFrame(protocol.TypeHelloOK, device.DeviceID, device.GroupID, 0, 0, nil))
	if err != nil {
		return err
	}
	if !c.enqueue(helloOK) {
		return errConnectionDropped
	}
	s.logger.Info("device connected", "device_id", device.DeviceID.String(), "group_id", device.GroupID.String(), "remote", c.conn.RemoteAddr().String())
	return nil
}

func (s *Server) processFrame(c *clientConn, frame protocol.Frame) error {
	if frame.DeviceID != c.deviceID || frame.GroupID != c.groupID {
		return &protocol.PeerError{Code: protocol.ErrCodeWrongGroup, Message: "frame identity does not match authenticated device"}
	}

	switch frame.Type {
	case protocol.TypePressed, protocol.TypeReleased:
		if len(frame.Payload) != 0 || frame.Session == 0 {
			return &protocol.PeerError{Code: protocol.ErrCodeMalformed, Message: "invalid button state frame"}
		}
		if err := s.sendAck(c, frame); err != nil {
			return err
		}
		forwarded, err := protocol.Encode(frame)
		if err != nil {
			return err
		}
		for _, peer := range s.groupPeers(c.deviceID, c.groupID) {
			if !peer.enqueue(forwarded) {
				s.logger.Warn("closing slow peer", "device_id", peer.deviceID.String())
				peer.close()
			}
		}
		return nil
	case protocol.TypeKeepalive:
		if len(frame.Payload) != 0 || frame.Session != 0 {
			return &protocol.PeerError{Code: protocol.ErrCodeMalformed, Message: "invalid KEEPALIVE frame"}
		}
		return s.sendAck(c, frame)
	default:
		return &protocol.PeerError{Code: protocol.ErrCodeProtocol, Message: fmt.Sprintf("frame type %s is not allowed from a device", frame.Type)}
	}
}

func (s *Server) sendAck(c *clientConn, frame protocol.Frame) error {
	ack, err := protocol.Encode(protocol.NewFrame(protocol.TypeACK, frame.DeviceID, frame.GroupID, frame.Session, frame.Seq, nil))
	if err != nil {
		return err
	}
	if !c.enqueue(ack) {
		c.close()
		return errConnectionDropped
	}
	return nil
}

func (s *Server) groupPeers(except protocol.ID, groupID protocol.ID) []*clientConn {
	s.mu.Lock()
	defer s.mu.Unlock()
	peers := make([]*clientConn, 0, len(s.byDevice))
	for deviceID, peer := range s.byDevice {
		if deviceID == except || peer.groupID != groupID {
			continue
		}
		peers = append(peers, peer)
	}
	return peers
}

func (s *Server) addConn(c *clientConn) bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closing {
		return false
	}
	s.conns[c] = struct{}{}
	return true
}

func (s *Server) register(c *clientConn, device Device) (*clientConn, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closing {
		return nil, false
	}
	c.deviceID = device.DeviceID
	c.groupID = device.GroupID
	old := s.byDevice[device.DeviceID]
	s.byDevice[device.DeviceID] = c
	return old, true
}

func (s *Server) removeConn(c *clientConn) {
	s.mu.Lock()
	delete(s.conns, c)
	wasCurrent := !c.deviceID.IsZero() && s.byDevice[c.deviceID] == c
	if wasCurrent {
		delete(s.byDevice, c.deviceID)
	}
	deviceID := c.deviceID
	s.mu.Unlock()
	if wasCurrent {
		s.logger.Info("device disconnected", "device_id", deviceID.String())
	}
}

func (s *Server) closeAll() {
	s.mu.Lock()
	s.closing = true
	conns := make([]*clientConn, 0, len(s.conns))
	for c := range s.conns {
		conns = append(conns, c)
	}
	s.mu.Unlock()
	for _, c := range conns {
		c.close()
	}
}

func protocolReadErrorCode(err error) (protocol.ErrorCode, bool) {
	switch {
	case errors.Is(err, protocol.ErrBadVersion):
		return protocol.ErrCodeBadVersion, true
	case errors.Is(err, protocol.ErrUnknownType),
		errors.Is(err, protocol.ErrInvalidFlags),
		errors.Is(err, protocol.ErrPayloadTooLarge),
		errors.Is(err, protocol.ErrShortFrame):
		return protocol.ErrCodeMalformed, true
	default:
		return 0, false
	}
}

type outbound struct {
	data       []byte
	closeAfter bool
}

type clientConn struct {
	conn         net.Conn
	deviceID     protocol.ID
	groupID      protocol.ID
	writeTimeout time.Duration
	send         chan outbound
	done         chan struct{}
	writerDone   chan struct{}
	closeOnce    sync.Once
}

func newClientConn(conn net.Conn, writeTimeout time.Duration) *clientConn {
	c := &clientConn{
		conn:         conn,
		writeTimeout: writeTimeout,
		send:         make(chan outbound, sendQueueSize),
		done:         make(chan struct{}),
		writerDone:   make(chan struct{}),
	}
	go c.writeLoop()
	return c
}

func (c *clientConn) enqueue(data []byte) bool {
	select {
	case <-c.done:
		return false
	default:
	}
	select {
	case c.send <- outbound{data: data}:
		return true
	case <-c.done:
		return false
	default:
		return false
	}
}

func (c *clientConn) sendErrorAndClose(code protocol.ErrorCode, message string) {
	frame := protocol.NewFrame(protocol.TypeError, c.deviceID, c.groupID, 0, 0, protocol.NewErrorPayload(code, message))
	data, err := protocol.Encode(frame)
	if err != nil {
		c.close()
		<-c.writerDone
		return
	}
	select {
	case <-c.done:
		c.close()
	default:
		select {
		case c.send <- outbound{data: data, closeAfter: true}:
		case <-c.done:
			c.close()
		default:
			c.close()
		}
	}
	<-c.writerDone
	c.close()
}

func (c *clientConn) isClosed() bool {
	select {
	case <-c.done:
		return true
	default:
		return false
	}
}

func (c *clientConn) close() {
	c.closeOnce.Do(func() {
		close(c.done)
		_ = c.conn.Close()
	})
}

func (c *clientConn) writeLoop() {
	defer close(c.writerDone)
	defer c.close()
	for {
		select {
		case msg := <-c.send:
			if c.writeTimeout > 0 {
				_ = c.conn.SetWriteDeadline(time.Now().Add(c.writeTimeout))
			}
			if err := writeAll(c.conn, msg.data); err != nil {
				return
			}
			if msg.closeAfter {
				return
			}
		case <-c.done:
			return
		}
	}
}

func writeAll(w io.Writer, data []byte) error {
	for len(data) > 0 {
		n, err := w.Write(data)
		if err != nil {
			return err
		}
		if n == 0 {
			return io.ErrShortWrite
		}
		data = data[n:]
	}
	return nil
}
