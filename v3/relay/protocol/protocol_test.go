package protocol

import (
	"bytes"
	"encoding/binary"
	"errors"
	"reflect"
	"testing"
)

func TestFrameGoldenLayout(t *testing.T) {
	deviceID := ID{1, 2, 3, 4, 5, 6, 7, 8}
	groupID := ID{9, 10, 11, 12, 13, 14, 15, 16}
	frame := Frame{
		Version:  Version,
		Type:     TypePressed,
		Seq:      0x01020304,
		Session:  0x0102030405060708,
		DeviceID: deviceID,
		GroupID:  groupID,
		Payload:  []byte{0xAA, 0xBB},
	}

	got, err := Encode(frame)
	if err != nil {
		t.Fatalf("Encode() error = %v", err)
	}
	want := []byte{
		0x01, 0x03, 0x00, 0x00,
		0x01, 0x02, 0x03, 0x04,
		0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
		0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
		0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10,
		0x00, 0x00, 0x00, 0x02,
		0xAA, 0xBB,
	}
	if !bytes.Equal(got, want) {
		t.Fatalf("Encode() bytes mismatch\n got: %x\nwant: %x", got, want)
	}

	decoded, err := ReadFrame(bytes.NewReader(got), MaxPayloadBytes)
	if err != nil {
		t.Fatalf("ReadFrame() error = %v", err)
	}
	if !reflect.DeepEqual(decoded, frame) {
		t.Fatalf("ReadFrame() = %#v, want %#v", decoded, frame)
	}
}

func TestReadFrameRejectsInvalidHeaders(t *testing.T) {
	valid, err := Encode(NewFrame(TypeKeepalive, ID{1}, ID{2}, 0, 7, nil))
	if err != nil {
		t.Fatal(err)
	}

	tests := []struct {
		name    string
		mutate  func([]byte) []byte
		wantErr error
	}{
		{
			name: "bad version",
			mutate: func(b []byte) []byte {
				b[0] = 2
				return b
			},
			wantErr: ErrBadVersion,
		},
		{
			name: "unknown type",
			mutate: func(b []byte) []byte {
				b[1] = 0xFF
				return b
			},
			wantErr: ErrUnknownType,
		},
		{
			name: "unsupported flags",
			mutate: func(b []byte) []byte {
				b[2] = 0x01
				return b
			},
			wantErr: ErrInvalidFlags,
		},
		{
			name: "oversized payload",
			mutate: func(b []byte) []byte {
				binary.BigEndian.PutUint32(b[32:36], MaxPayloadBytes+1)
				return b
			},
			wantErr: ErrPayloadTooLarge,
		},
		{
			name: "truncated header",
			mutate: func(b []byte) []byte {
				return b[:10]
			},
			wantErr: ErrShortFrame,
		},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			raw := append([]byte(nil), valid...)
			raw = tt.mutate(raw)
			_, err := ReadFrame(bytes.NewReader(raw), MaxPayloadBytes)
			if !errors.Is(err, tt.wantErr) {
				t.Fatalf("ReadFrame() error = %v, want %v", err, tt.wantErr)
			}
		})
	}
}

func TestReadFrameRejectsTruncatedPayload(t *testing.T) {
	raw, err := Encode(NewFrame(TypeHello, ID{1}, ID{2}, 0, 0, make([]byte, TokenSize)))
	if err != nil {
		t.Fatal(err)
	}
	_, err = ReadFrame(bytes.NewReader(raw[:HeaderSize+4]), MaxPayloadBytes)
	if !errors.Is(err, ErrShortFrame) {
		t.Fatalf("ReadFrame() error = %v, want %v", err, ErrShortFrame)
	}
}

func TestErrorPayload(t *testing.T) {
	payload := NewErrorPayload(ErrCodeUnauthorized, "bad token")
	code, message, err := ParseErrorPayload(payload)
	if err != nil {
		t.Fatalf("ParseErrorPayload() error = %v", err)
	}
	if code != ErrCodeUnauthorized || message != "bad token" {
		t.Fatalf("ParseErrorPayload() = %v, %q", code, message)
	}
	if _, _, err := ParseErrorPayload(nil); !errors.Is(err, ErrInvalidPayload) {
		t.Fatalf("ParseErrorPayload(nil) error = %v, want %v", err, ErrInvalidPayload)
	}
}

func TestParseIDAndToken(t *testing.T) {
	id, err := ParseID("0102030405060708")
	if err != nil {
		t.Fatalf("ParseID() error = %v", err)
	}
	if id != (ID{1, 2, 3, 4, 5, 6, 7, 8}) {
		t.Fatalf("ParseID() = %x", id)
	}
	if _, err := ParseID("0000000000000000"); err == nil {
		t.Fatal("ParseID() accepted zero ID")
	}
	if _, err := ParseID("0102"); err == nil {
		t.Fatal("ParseID() accepted short ID")
	}

	token, err := ParseToken("0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20")
	if err != nil {
		t.Fatalf("ParseToken() error = %v", err)
	}
	other, err := ParseToken("0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20")
	if err != nil {
		t.Fatal(err)
	}
	if !token.Equal(other) {
		t.Fatal("Token.Equal() = false for identical tokens")
	}
	other[0] ^= 0xFF
	if token.Equal(other) {
		t.Fatal("Token.Equal() = true for different tokens")
	}
}
