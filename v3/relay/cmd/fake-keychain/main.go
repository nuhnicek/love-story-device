package main

import (
	"bufio"
	"context"
	"crypto/x509"
	"errors"
	"flag"
	"fmt"
	"log"
	"os"
	"os/signal"
	"strings"
	"syscall"
	"time"

	"keychain/client"
	"keychain/protocol"
)

var errQuit = errors.New("quit requested")

type runtimeOptions struct {
	name          string
	refresh       time.Duration
	remoteTimeout time.Duration
	keepalive     time.Duration
}

func main() {
	addr := flag.String("addr", "127.0.0.1:9443", "relay address")
	caFile := flag.String("ca", "", "CA certificate PEM file (empty uses system roots)")
	serverName := flag.String("servername", "", "TLS server name (empty derives from -addr)")
	deviceIDText := flag.String("device-id", "", "16 hex character device ID")
	groupIDText := flag.String("group-id", "", "16 hex character group ID")
	tokenText := flag.String("token", "", "64 hex character device token")
	name := flag.String("name", "", "display name for logs")
	refresh := flag.Duration("refresh", 2500*time.Millisecond, "PRESSED refresh interval while held")
	remoteTimeout := flag.Duration("remote-timeout", 7500*time.Millisecond, "remote fail-safe timeout")
	keepalive := flag.Duration("keepalive", 120*time.Second, "idle keepalive interval")
	ackTimeout := flag.Duration("ack-timeout", time.Second, "relay ACK timeout")
	sessionStart := flag.Uint64("session", 0, "starting session number (0 uses current Unix time)")
	flag.Parse()

	deviceID, err := protocol.ParseID(*deviceIDText)
	if err != nil {
		log.Fatalf("invalid -device-id: %v", err)
	}
	groupID, err := protocol.ParseID(*groupIDText)
	if err != nil {
		log.Fatalf("invalid -group-id: %v", err)
	}
	token, err := protocol.ParseToken(*tokenText)
	if err != nil {
		log.Fatalf("invalid -token: %v", err)
	}
	if *refresh <= 0 || *remoteTimeout <= 0 || *keepalive <= 0 || *ackTimeout <= 0 {
		log.Fatal("all timeouts and intervals must be positive")
	}
	displayName := *name
	if displayName == "" {
		displayName = deviceID.String()
	}

	var rootCAs *x509.CertPool
	if *caFile != "" {
		caPEM, err := os.ReadFile(*caFile)
		if err != nil {
			log.Fatalf("read CA file: %v", err)
		}
		rootCAs = x509.NewCertPool()
		if !rootCAs.AppendCertsFromPEM(caPEM) {
			log.Fatalf("parse CA file %s", *caFile)
		}
	}

	cfg := client.Config{
		Addr:         *addr,
		ServerName:   *serverName,
		RootCAs:      rootCAs,
		DeviceID:     deviceID,
		GroupID:      groupID,
		Token:        token,
		DialTimeout:  5 * time.Second,
		AckTimeout:   *ackTimeout,
		WriteTimeout: 2 * time.Second,
	}
	opts := runtimeOptions{
		name:          displayName,
		refresh:       *refresh,
		remoteTimeout: *remoteTimeout,
		keepalive:     *keepalive,
	}

	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()
	commands := readCommands(ctx)

	currentSession := *sessionStart
	if currentSession == 0 {
		currentSession = uint64(time.Now().UnixNano())
	}
	var seq uint32
	localPressed := false

	backoff := time.Second
	for ctx.Err() == nil {
		log.Printf("[%s] connecting to %s", displayName, cfg.Addr)
		connectCtx, cancel := context.WithTimeout(ctx, 5*time.Second)
		session, err := client.Connect(connectCtx, cfg)
		cancel()
		if err != nil {
			if ctx.Err() != nil {
				break
			}
			log.Printf("[%s] connect failed: %v (retrying in %s)", displayName, err, backoff)
			if !sleepContext(ctx, backoff) {
				break
			}
			backoff = nextBackoff(backoff)
			continue
		}
		backoff = time.Second
		log.Printf("[%s] connected; commands: press, release, quit", displayName)

		err = runSession(ctx, session, &localPressed, &currentSession, &seq, commands, opts)
		_ = session.Close()
		if errors.Is(err, errQuit) || ctx.Err() != nil {
			break
		}
		if err != nil {
			log.Printf("[%s] disconnected: %v", displayName, err)
		} else {
			log.Printf("[%s] disconnected", displayName)
		}
		if !sleepContext(ctx, time.Second) {
			break
		}
	}
}

func runSession(
	ctx context.Context,
	session *client.Session,
	localPressed *bool,
	currentSession *uint64,
	seq *uint32,
	commands <-chan string,
	opts runtimeOptions,
) error {
	heartChanges := make(chan bool, 8)
	tracker := client.NewRemoteTracker(opts.remoteTimeout, func(on bool) {
		select {
		case heartChanges <- on:
		default:
		}
	})
	defer tracker.Close()

	refreshTicker := time.NewTicker(opts.refresh)
	defer refreshTicker.Stop()
	keepaliveTicker := time.NewTicker(opts.keepalive)
	defer keepaliveTicker.Stop()

	if *localPressed {
		*seq = *seq + 1
		if err := sendState(ctx, session, protocol.TypePressed, *currentSession, *seq); err != nil {
			return err
		}
		log.Printf("[%s] re-sent PRESSED after reconnect session=%d seq=%d", opts.name, *currentSession, *seq)
	}

	for {
		select {
		case <-ctx.Done():
			return nil
		case command, ok := <-commands:
			if !ok {
				commands = nil
				continue
			}
			switch command {
			case "press":
				if *localPressed {
					log.Printf("[%s] already pressed", opts.name)
					continue
				}
				*currentSession = *currentSession + 1
				*seq = 1
				*localPressed = true
				if err := sendState(ctx, session, protocol.TypePressed, *currentSession, *seq); err != nil {
					return err
				}
				log.Printf("[%s] sent PRESSED session=%d seq=%d", opts.name, *currentSession, *seq)
			case "release":
				if !*localPressed {
					log.Printf("[%s] not pressed", opts.name)
					continue
				}
				*seq = *seq + 1
				*localPressed = false
				if err := sendState(ctx, session, protocol.TypeReleased, *currentSession, *seq); err != nil {
					return err
				}
				log.Printf("[%s] sent RELEASED session=%d seq=%d", opts.name, *currentSession, *seq)
			case "quit", "exit":
				return errQuit
			default:
				log.Printf("[%s] unknown command %q; use press, release, quit", opts.name, command)
			}
		case <-refreshTicker.C:
			if !*localPressed {
				continue
			}
			*seq = *seq + 1
			if err := sendState(ctx, session, protocol.TypePressed, *currentSession, *seq); err != nil {
				return err
			}
			log.Printf("[%s] sent PRESSED refresh session=%d seq=%d", opts.name, *currentSession, *seq)
		case <-keepaliveTicker.C:
			if *localPressed || tracker.On() {
				continue
			}
			if err := sendKeepalive(ctx, session); err != nil {
				return err
			}
			log.Printf("[%s] sent KEEPALIVE", opts.name)
		case frame, ok := <-session.Incoming():
			if !ok {
				return sessionEndError(session)
			}
			tracker.HandleFrame(frame)
			log.Printf("[%s] received %s from %s session=%d seq=%d", opts.name, frame.Type, frame.DeviceID, frame.Session, frame.Seq)
		case on := <-heartChanges:
			if on {
				log.Printf("[%s] REMOTE HEART ON", opts.name)
			} else {
				log.Printf("[%s] REMOTE HEART OFF", opts.name)
			}
		case <-session.Done():
			return sessionEndError(session)
		}
	}
}

func sendState(ctx context.Context, session *client.Session, frameType protocol.FrameType, sessionID uint64, seq uint32) error {
	sendCtx, cancel := context.WithTimeout(ctx, 2*time.Second)
	defer cancel()
	return session.SendState(sendCtx, frameType, sessionID, seq)
}

func sendKeepalive(ctx context.Context, session *client.Session) error {
	sendCtx, cancel := context.WithTimeout(ctx, 2*time.Second)
	defer cancel()
	return session.Keepalive(sendCtx)
}

func sessionEndError(session *client.Session) error {
	if err := session.Err(); err != nil {
		return err
	}
	return errors.New("connection closed")
}

func readCommands(ctx context.Context) <-chan string {
	commands := make(chan string, 8)
	go func() {
		defer close(commands)
		scanner := bufio.NewScanner(os.Stdin)
		for scanner.Scan() {
			command := strings.ToLower(strings.TrimSpace(scanner.Text()))
			if command == "" {
				continue
			}
			select {
			case commands <- command:
			case <-ctx.Done():
				return
			}
		}
		if err := scanner.Err(); err != nil {
			fmt.Fprintf(os.Stderr, "read commands: %v\n", err)
		}
	}()
	return commands
}

func sleepContext(ctx context.Context, duration time.Duration) bool {
	timer := time.NewTimer(duration)
	defer timer.Stop()
	select {
	case <-ctx.Done():
		return false
	case <-timer.C:
		return true
	}
}

func nextBackoff(current time.Duration) time.Duration {
	next := current * 2
	if next > 30*time.Second {
		return 30 * time.Second
	}
	return next
}
