package server

import (
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"time"

	"keychain/protocol"
)

const (
	DefaultListenAddr       = "127.0.0.1:9443"
	DefaultHandshakeTimeout = 5 * time.Second
	DefaultWriteTimeout     = 2 * time.Second
	DefaultIdleTimeout      = 360 * time.Second
)

type Device struct {
	DeviceID protocol.ID
	GroupID  protocol.ID
	Token    protocol.Token
}

type Config struct {
	ListenAddr       string
	CertFile         string
	KeyFile          string
	HandshakeTimeout time.Duration
	WriteTimeout     time.Duration
	IdleTimeout      time.Duration
	MaxPayloadBytes  int
	Devices          []Device
}

type rawConfig struct {
	Listen             string      `json:"listen"`
	CertFile           string      `json:"cert_file"`
	KeyFile            string      `json:"key_file"`
	HandshakeTimeoutMS int64       `json:"handshake_timeout_ms"`
	WriteTimeoutMS     int64       `json:"write_timeout_ms"`
	IdleTimeoutMS      int64       `json:"idle_timeout_ms"`
	MaxPayloadBytes    int         `json:"max_payload_bytes"`
	Devices            []rawDevice `json:"devices"`
}

type rawDevice struct {
	DeviceID string `json:"device_id"`
	GroupID  string `json:"group_id"`
	Token    string `json:"token"`
}

func LoadConfig(path string) (Config, error) {
	file, err := os.Open(path)
	if err != nil {
		return Config{}, fmt.Errorf("open config: %w", err)
	}
	defer file.Close()

	decoder := json.NewDecoder(file)
	decoder.DisallowUnknownFields()
	var raw rawConfig
	if err := decoder.Decode(&raw); err != nil {
		return Config{}, fmt.Errorf("decode config: %w", err)
	}
	var extra any
	if err := decoder.Decode(&extra); !errors.Is(err, io.EOF) {
		if err == nil {
			return Config{}, errors.New("decode config: unexpected trailing JSON value")
		}
		return Config{}, fmt.Errorf("decode config: %w", err)
	}

	cfg, err := raw.toConfig()
	if err != nil {
		return Config{}, err
	}
	cfg = cfg.withDefaults()
	if err := cfg.Validate(); err != nil {
		return Config{}, err
	}
	return cfg, nil
}

func (raw rawConfig) toConfig() (Config, error) {
	if raw.HandshakeTimeoutMS < 0 || raw.WriteTimeoutMS < 0 || raw.IdleTimeoutMS < 0 {
		return Config{}, errors.New("timeouts must not be negative")
	}

	cfg := Config{
		ListenAddr:       raw.Listen,
		CertFile:         raw.CertFile,
		KeyFile:          raw.KeyFile,
		HandshakeTimeout: time.Duration(raw.HandshakeTimeoutMS) * time.Millisecond,
		WriteTimeout:     time.Duration(raw.WriteTimeoutMS) * time.Millisecond,
		IdleTimeout:      time.Duration(raw.IdleTimeoutMS) * time.Millisecond,
		MaxPayloadBytes:  raw.MaxPayloadBytes,
		Devices:          make([]Device, 0, len(raw.Devices)),
	}
	for index, rawDevice := range raw.Devices {
		deviceID, err := protocol.ParseID(rawDevice.DeviceID)
		if err != nil {
			return Config{}, fmt.Errorf("device %d device_id: %w", index, err)
		}
		groupID, err := protocol.ParseID(rawDevice.GroupID)
		if err != nil {
			return Config{}, fmt.Errorf("device %d group_id: %w", index, err)
		}
		token, err := protocol.ParseToken(rawDevice.Token)
		if err != nil {
			return Config{}, fmt.Errorf("device %d token: %w", index, err)
		}
		cfg.Devices = append(cfg.Devices, Device{
			DeviceID: deviceID,
			GroupID:  groupID,
			Token:    token,
		})
	}
	return cfg, nil
}

func (cfg Config) withDefaults() Config {
	if cfg.ListenAddr == "" {
		cfg.ListenAddr = DefaultListenAddr
	}
	if cfg.HandshakeTimeout == 0 {
		cfg.HandshakeTimeout = DefaultHandshakeTimeout
	}
	if cfg.WriteTimeout == 0 {
		cfg.WriteTimeout = DefaultWriteTimeout
	}
	if cfg.IdleTimeout == 0 {
		cfg.IdleTimeout = DefaultIdleTimeout
	}
	if cfg.MaxPayloadBytes == 0 {
		cfg.MaxPayloadBytes = protocol.MaxPayloadBytes
	}
	return cfg
}

func (cfg Config) Validate() error {
	if cfg.ListenAddr == "" {
		return errors.New("listen address is required")
	}
	if cfg.CertFile == "" || cfg.KeyFile == "" {
		return errors.New("TLS cert_file and key_file are required")
	}
	if cfg.HandshakeTimeout <= 0 || cfg.WriteTimeout <= 0 || cfg.IdleTimeout <= 0 {
		return errors.New("timeouts must be positive")
	}
	if cfg.MaxPayloadBytes <= 0 || cfg.MaxPayloadBytes > protocol.MaxPayloadBytes {
		return fmt.Errorf("max_payload_bytes must be between 1 and %d", protocol.MaxPayloadBytes)
	}
	if len(cfg.Devices) == 0 {
		return errors.New("at least one device is required")
	}

	seen := make(map[protocol.ID]struct{}, len(cfg.Devices))
	for index, device := range cfg.Devices {
		if device.DeviceID.IsZero() {
			return fmt.Errorf("device %d has zero device ID", index)
		}
		if device.GroupID.IsZero() {
			return fmt.Errorf("device %d has zero group ID", index)
		}
		if device.Token.IsZero() {
			return fmt.Errorf("device %d has zero token", index)
		}
		if _, exists := seen[device.DeviceID]; exists {
			return fmt.Errorf("duplicate device ID %s", device.DeviceID)
		}
		seen[device.DeviceID] = struct{}{}
	}
	return nil
}

func (cfg Config) deviceMap() (map[protocol.ID]Device, error) {
	devices := make(map[protocol.ID]Device, len(cfg.Devices))
	for _, device := range cfg.Devices {
		if _, exists := devices[device.DeviceID]; exists {
			return nil, fmt.Errorf("duplicate device ID %s", device.DeviceID)
		}
		devices[device.DeviceID] = device
	}
	return devices, nil
}
