package protocol

import (
	"crypto/subtle"
	"encoding/binary"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"strings"
)

const (
	Version         uint8 = 1
	HeaderSize            = 36
	MaxPayloadBytes       = 4096
	IDSize                = 8
	TokenSize             = 32
)

var (
	ErrBadVersion      = errors.New("protocol: unsupported version")
	ErrUnknownType     = errors.New("protocol: unknown frame type")
	ErrInvalidFlags    = errors.New("protocol: unsupported flags")
	ErrPayloadTooLarge = errors.New("protocol: payload too large")
	ErrShortFrame      = errors.New("protocol: short frame")
	ErrInvalidPayload  = errors.New("protocol: invalid payload")
)

type ID [IDSize]byte

func (id ID) IsZero() bool {
	for _, b := range id {
		if b != 0 {
			return false
		}
	}
	return true
}

func (id ID) String() string {
	return hex.EncodeToString(id[:])
}

func ParseID(s string) (ID, error) {
	var id ID
	raw, err := hex.DecodeString(strings.TrimSpace(s))
	if err != nil {
		return id, fmt.Errorf("id must be hex: %w", err)
	}
	if len(raw) != IDSize {
		return id, fmt.Errorf("id must be %d bytes", IDSize)
	}
	copy(id[:], raw)
	if id.IsZero() {
		return ID{}, errors.New("id must not be zero")
	}
	return id, nil
}

type Token [TokenSize]byte

func (t Token) IsZero() bool {
	for _, b := range t {
		if b != 0 {
			return false
		}
	}
	return true
}

func (t Token) Equal(other Token) bool {
	return subtle.ConstantTimeCompare(t[:], other[:]) == 1
}

func ParseToken(s string) (Token, error) {
	var token Token
	raw, err := hex.DecodeString(strings.TrimSpace(s))
	if err != nil {
		return token, fmt.Errorf("token must be hex: %w", err)
	}
	if len(raw) != TokenSize {
		return token, fmt.Errorf("token must be %d bytes", TokenSize)
	}
	copy(token[:], raw)
	if token.IsZero() {
		return Token{}, errors.New("token must not be zero")
	}
	return token, nil
}

type FrameType uint8

const (
	TypeHello      FrameType = 0x01
	TypeHelloOK    FrameType = 0x02
	TypePressed    FrameType = 0x03
	TypeReleased   FrameType = 0x04
	TypeKeepalive  FrameType = 0x05
	TypeACK        FrameType = 0x06
	TypeError      FrameType = 0x07
	TypeFind       FrameType = 0x08
	TypeFindResult FrameType = 0x09
	TypeTelemetry  FrameType = 0x0A
)

func (t FrameType) Known() bool {
	return t >= TypeHello && t <= TypeTelemetry
}

func (t FrameType) String() string {
	switch t {
	case TypeHello:
		return "HELLO"
	case TypeHelloOK:
		return "HELLO_OK"
	case TypePressed:
		return "PRESSED"
	case TypeReleased:
		return "RELEASED"
	case TypeKeepalive:
		return "KEEPALIVE"
	case TypeACK:
		return "ACK"
	case TypeError:
		return "ERROR"
	case TypeFind:
		return "FIND"
	case TypeFindResult:
		return "FIND_RESULT"
	case TypeTelemetry:
		return "TELEMETRY"
	default:
		return fmt.Sprintf("UNKNOWN(0x%02x)", uint8(t))
	}
}

type ErrorCode uint8

const (
	ErrCodeBadVersion   ErrorCode = 1
	ErrCodeMalformed    ErrorCode = 2
	ErrCodeUnauthorized ErrorCode = 3
	ErrCodeWrongGroup   ErrorCode = 4
	ErrCodeProtocol     ErrorCode = 5
	ErrCodeQueueFull    ErrorCode = 6
	ErrCodeInternal     ErrorCode = 7
)

func (c ErrorCode) String() string {
	switch c {
	case ErrCodeBadVersion:
		return "bad_version"
	case ErrCodeMalformed:
		return "malformed"
	case ErrCodeUnauthorized:
		return "unauthorized"
	case ErrCodeWrongGroup:
		return "wrong_group"
	case ErrCodeProtocol:
		return "protocol"
	case ErrCodeQueueFull:
		return "queue_full"
	case ErrCodeInternal:
		return "internal"
	default:
		return fmt.Sprintf("error_%d", uint8(c))
	}
}

type PeerError struct {
	Code    ErrorCode
	Message string
}

func (e *PeerError) Error() string {
	if e.Message == "" {
		return fmt.Sprintf("server rejected frame: %s", e.Code)
	}
	return fmt.Sprintf("server rejected frame: %s: %s", e.Code, e.Message)
}

func NewErrorPayload(code ErrorCode, message string) []byte {
	if len(message) > 256 {
		message = message[:256]
	}
	payload := make([]byte, 1+len(message))
	payload[0] = byte(code)
	copy(payload[1:], message)
	return payload
}

func ParseErrorPayload(payload []byte) (ErrorCode, string, error) {
	if len(payload) < 1 {
		return 0, "", ErrInvalidPayload
	}
	code := ErrorCode(payload[0])
	if code == 0 {
		return 0, "", ErrInvalidPayload
	}
	return code, string(payload[1:]), nil
}

type Frame struct {
	Version  uint8
	Type     FrameType
	Flags    uint16
	Seq      uint32
	Session  uint64
	DeviceID ID
	GroupID  ID
	Payload  []byte
}

func NewFrame(frameType FrameType, deviceID, groupID ID, session uint64, seq uint32, payload []byte) Frame {
	return Frame{
		Version:  Version,
		Type:     frameType,
		Seq:      seq,
		Session:  session,
		DeviceID: deviceID,
		GroupID:  groupID,
		Payload:  append([]byte(nil), payload...),
	}
}

func (f Frame) Validate(maxPayload int) error {
	if f.Version != Version {
		return fmt.Errorf("%w: %d", ErrBadVersion, f.Version)
	}
	if !f.Type.Known() {
		return fmt.Errorf("%w: 0x%02x", ErrUnknownType, uint8(f.Type))
	}
	if f.Flags != 0 {
		return fmt.Errorf("%w: 0x%04x", ErrInvalidFlags, f.Flags)
	}
	if maxPayload <= 0 || maxPayload > MaxPayloadBytes {
		maxPayload = MaxPayloadBytes
	}
	if len(f.Payload) > maxPayload {
		return fmt.Errorf("%w: %d > %d", ErrPayloadTooLarge, len(f.Payload), maxPayload)
	}
	return nil
}

func Encode(f Frame) ([]byte, error) {
	if err := f.Validate(MaxPayloadBytes); err != nil {
		return nil, err
	}

	buf := make([]byte, HeaderSize+len(f.Payload))
	buf[0] = f.Version
	buf[1] = byte(f.Type)
	binary.BigEndian.PutUint16(buf[2:4], f.Flags)
	binary.BigEndian.PutUint32(buf[4:8], f.Seq)
	binary.BigEndian.PutUint64(buf[8:16], f.Session)
	copy(buf[16:24], f.DeviceID[:])
	copy(buf[24:32], f.GroupID[:])
	binary.BigEndian.PutUint32(buf[32:36], uint32(len(f.Payload)))
	copy(buf[36:], f.Payload)
	return buf, nil
}

func ReadFrame(r io.Reader, maxPayload int) (Frame, error) {
	if maxPayload <= 0 || maxPayload > MaxPayloadBytes {
		maxPayload = MaxPayloadBytes
	}

	var header [HeaderSize]byte
	if _, err := io.ReadFull(r, header[:]); err != nil {
		if errors.Is(err, io.EOF) {
			return Frame{}, io.EOF
		}
		if errors.Is(err, io.ErrUnexpectedEOF) {
			return Frame{}, fmt.Errorf("%w: truncated header", ErrShortFrame)
		}
		return Frame{}, err
	}

	f := Frame{
		Version: header[0],
		Type:    FrameType(header[1]),
		Flags:   binary.BigEndian.Uint16(header[2:4]),
		Seq:     binary.BigEndian.Uint32(header[4:8]),
		Session: binary.BigEndian.Uint64(header[8:16]),
	}
	copy(f.DeviceID[:], header[16:24])
	copy(f.GroupID[:], header[24:32])
	payloadLen := binary.BigEndian.Uint32(header[32:36])

	if f.Version != Version {
		return Frame{}, fmt.Errorf("%w: %d", ErrBadVersion, f.Version)
	}
	if !f.Type.Known() {
		return Frame{}, fmt.Errorf("%w: 0x%02x", ErrUnknownType, uint8(f.Type))
	}
	if f.Flags != 0 {
		return Frame{}, fmt.Errorf("%w: 0x%04x", ErrInvalidFlags, f.Flags)
	}
	if payloadLen > uint32(maxPayload) {
		return Frame{}, fmt.Errorf("%w: %d > %d", ErrPayloadTooLarge, payloadLen, maxPayload)
	}

	if payloadLen > 0 {
		f.Payload = make([]byte, int(payloadLen))
		if _, err := io.ReadFull(r, f.Payload); err != nil {
			if errors.Is(err, io.EOF) || errors.Is(err, io.ErrUnexpectedEOF) {
				return Frame{}, fmt.Errorf("%w: truncated payload", ErrShortFrame)
			}
			return Frame{}, err
		}
	}
	return f, nil
}

func WriteFrame(w io.Writer, f Frame) error {
	buf, err := Encode(f)
	if err != nil {
		return err
	}
	for len(buf) > 0 {
		n, err := w.Write(buf)
		if err != nil {
			return err
		}
		if n == 0 {
			return io.ErrShortWrite
		}
		buf = buf[n:]
	}
	return nil
}
