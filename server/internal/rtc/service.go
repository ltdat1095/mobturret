// Package rtc implements the real-time plane's server side (design.md
// §3.3-§3.4): issuing and renewing controller leases and relaying WebRTC
// signaling between the app and the robot.
//
// The signaling transport is provider-specific and hidden behind the
// `SignalingClient` interface (design.md §3.4.2). This implementation is
// the `relay` flavour (contracts/rtc/README.md): the app talks to this
// server over HTTP (POST a message / poll for replies), the server relays
// over MQTT `turret/{id}/signal/{in,out}` — the same topic pair the arena
// edge uses — so the app never speaks MQTT.
//
// Lease holders and the signaling buffers live in process memory: fine for
// the Phase 3 local server (one process). On Lambda they must move to
// DynamoDB before P2-M4 (several instances, cold starts).
package rtc

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"sync"
	"time"

	"github.com/google/uuid"
	"go.uber.org/zap"

	"mobturret/server/internal/lease"
	"mobturret/server/internal/turrets"
)

var (
	// ErrRobotOffline: the robot has no ONLINE status (409 ROBOT_OFFLINE).
	ErrRobotOffline = errors.New("robot offline")
	// ErrLeaseHeld: another controller holds a valid lease, or the caller's
	// session is no longer the current one (409 LEASE_HELD).
	ErrLeaseHeld = errors.New("lease held by another controller")
)

// Publisher sends a signaling message to the robot.
type Publisher interface {
	PublishSignal(ctx context.Context, robotID string, body []byte) error
}

// Signaling is the provider description handed to the app.
type Signaling struct {
	Type string `json:"type"` // "relay" (this server) | "kvs" | "ws"
	URL  string `json:"url"`  // relay: path relative to the API base URL
}

// Session is the answer to POST /turrets/{id}/rtc-session (openapi RtcSession).
type Session struct {
	RobotID    string    `json:"robot_id"`
	SessionID  string    `json:"session_id"`
	Lease      string    `json:"lease"`
	LeaseExpMs int64     `json:"lease_exp_ms"`
	Signaling  Signaling `json:"signaling"`
	ICEServers []any     `json:"ice_servers"`
}

// Grant is the answer to POST /turrets/{id}/lease (openapi Lease).
type Grant struct {
	Lease      string `json:"lease"`
	LeaseExpMs int64  `json:"lease_exp_ms"`
}

// Message is one signaling message, as it travels over the relay.
type Message struct {
	Seq int64           `json:"seq"`
	Msg json.RawMessage `json:"msg"`
}

// Poll is the answer to GET /turrets/{id}/rtc-signal.
type Poll struct {
	Items []Message `json:"items"`
	Next  int64     `json:"next"`
}

// MatchGate tells the rtc service which player controls a robot during an
// arena match (implemented by *game.Service). ok=false outside a match.
type MatchGate interface {
	MatchController(robotID string) (userID string, ok bool)
}

type holder struct {
	userID    string
	sessionID string
	expires   time.Time
}

// Service issues leases and relays signaling messages.
type Service struct {
	turrets *turrets.Service
	leases  *lease.Issuer
	pub     Publisher
	log     *zap.Logger
	now     func() time.Time
	gate    MatchGate // nil = no arena game service

	mu      sync.Mutex
	holders map[string]holder    // robot_id -> current lease holder
	buffers map[string][]Message // robot_id -> messages from the robot
	seq     int64
}

// New returns the service.
func New(ts *turrets.Service, li *lease.Issuer, pub Publisher, log *zap.Logger) *Service {
	return &Service{
		turrets: ts, leases: li, pub: pub, log: log, now: time.Now,
		holders: map[string]holder{},
		buffers: map[string][]Message{},
	}
}

// SetMatchGate installs the arena gate: while a robot is in a COUNTDOWN /
// LIVE match only its player may open or renew a session (ErrLeaseHeld
// otherwise). Call before serving requests.
func (s *Service) SetMatchGate(g MatchGate) { s.gate = g }

// gated reports whether a match reserves robotID for someone else.
func (s *Service) gated(userID, robotID string) bool {
	if s.gate == nil {
		return false
	}
	uid, ok := s.gate.MatchController(robotID)
	return ok && uid != userID
}

// LeaseTTL is the lifetime of the leases this service issues.
func (s *Service) LeaseTTL() time.Duration { return s.leases.TTL() }

// Session checks ownership and that the robot is ONLINE, then gives the
// caller the lease. A valid lease of another user → ErrLeaseHeld. The same
// user opening a new session takes over (the old session can no longer
// renew). The robot's signaling buffer is cleared, so the new session
// never sees a previous session's offer.
// ReconnectHook is optionally implemented by the MatchGate: told after
// every successful Session, so the game can re-arm a player's robot that
// dropped to SAFE when its previous lease expired.
type ReconnectHook interface {
	PlayerReconnected(ctx context.Context, robotID, userID string)
}

// Session checks ownership and that the robot is ONLINE, then gives the
// caller the lease (see session).
func (s *Service) Session(ctx context.Context, userID, robotID string) (Session, error) {
	sess, err := s.session(ctx, userID, robotID)
	if err == nil {
		if h, ok := s.gate.(ReconnectHook); ok {
			h.PlayerReconnected(ctx, robotID, userID)
		}
	}
	return sess, err
}

func (s *Service) session(ctx context.Context, userID, robotID string) (Session, error) {
	t, err := s.turrets.Get(ctx, userID, robotID)
	if err != nil {
		return Session{}, err
	}
	if t.Status != "ONLINE" {
		return Session{}, ErrRobotOffline
	}
	if s.gated(userID, robotID) {
		return Session{}, ErrLeaseHeld
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if h, ok := s.holders[robotID]; ok && h.userID != userID && s.now().Before(h.expires) {
		return Session{}, ErrLeaseHeld
	}
	g, exp, err := s.issueLocked(robotID, userID)
	if err != nil {
		return Session{}, err
	}
	sid := uuid.NewString()
	s.holders[robotID] = holder{userID: userID, sessionID: sid, expires: exp}
	delete(s.buffers, robotID)
	return Session{
		RobotID:    robotID,
		SessionID:  sid,
		Lease:      g.Lease,
		LeaseExpMs: g.LeaseExpMs,
		Signaling:  Signaling{Type: "relay", URL: "/turrets/" + robotID + "/rtc-signal"},
		ICEServers: []any{},
	}, nil
}

// Renew issues a fresh lease (higher seq) to the holder of sessionID.
func (s *Service) Renew(ctx context.Context, userID, robotID, sessionID string) (Grant, error) {
	if _, err := s.turrets.Get(ctx, userID, robotID); err != nil {
		return Grant{}, err
	}
	if s.gated(userID, robotID) {
		return Grant{}, ErrLeaseHeld
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	h, ok := s.holders[robotID]
	if !ok || h.userID != userID || h.sessionID != sessionID {
		return Grant{}, ErrLeaseHeld
	}
	g, exp, err := s.issueLocked(robotID, userID)
	if err != nil {
		return Grant{}, err
	}
	h.expires = exp
	s.holders[robotID] = h
	return g, nil
}

// Release ends sessionID's hold (idempotent). The lease itself stays valid
// on the robot until it expires; the robot then drops to SAFE.
func (s *Service) Release(ctx context.Context, userID, robotID, sessionID string) error {
	if _, err := s.turrets.Get(ctx, userID, robotID); err != nil {
		return err
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if h, ok := s.holders[robotID]; ok && h.userID == userID && h.sessionID == sessionID {
		delete(s.holders, robotID)
	}
	return nil
}

func (s *Service) issueLocked(robotID, userID string) (Grant, time.Time, error) {
	token, claims, err := s.leases.Issue(robotID, "user:"+userID)
	if err != nil {
		return Grant{}, time.Time{}, err
	}
	s.log.Info("lease issued",
		zap.String("robot_id", robotID),
		zap.String("controller", claims.Controller),
		zap.Int64("seq", claims.Seq))
	exp := time.Unix(claims.ExpiresAt, 0)
	return Grant{Lease: token, LeaseExpMs: exp.UnixMilli()}, exp, nil
}

// holds reports whether userID currently holds robotID's lease. Only the
// holder may use the signaling relay.
func (s *Service) holds(userID, robotID string) bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	h, ok := s.holders[robotID]
	return ok && h.userID == userID && s.now().Before(h.expires)
}

// SignalIn relays a message from the app to the robot.
func (s *Service) SignalIn(ctx context.Context, userID, robotID string, msg []byte) error {
	if _, err := s.turrets.Get(ctx, userID, robotID); err != nil {
		return err
	}
	if !s.holds(userID, robotID) {
		return ErrLeaseHeld
	}
	if err := s.pub.PublishSignal(ctx, robotID, msg); err != nil {
		return fmt.Errorf("publish signal: %w", err)
	}
	return nil
}

// FromRobot stores a message published by the robot (MQTT
// turret/{id}/signal/out). Called from the MQTT ingest path.
func (s *Service) FromRobot(robotID string, body []byte) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.seq++
	m := Message{Seq: s.seq, Msg: append(json.RawMessage(nil), body...)}
	buf := append(s.buffers[robotID], m)
	// Keep the tail small: signaling is a short handshake.
	if len(buf) > 64 {
		buf = buf[len(buf)-64:]
	}
	s.buffers[robotID] = buf
}

// Poll returns the messages the robot published after `since`.
func (s *Service) Poll(ctx context.Context, userID, robotID string, since int64) (Poll, error) {
	if _, err := s.turrets.Get(ctx, userID, robotID); err != nil {
		return Poll{}, err
	}
	if !s.holds(userID, robotID) {
		return Poll{}, ErrLeaseHeld
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	out := Poll{Items: []Message{}, Next: since}
	for _, m := range s.buffers[robotID] {
		if m.Seq > since {
			out.Items = append(out.Items, m)
			out.Next = m.Seq
		}
	}
	return out, nil
}

// ErrNoRobot is returned when a robot id in a topic is not a known robot.
var ErrNoRobot = errors.New("unknown robot")
