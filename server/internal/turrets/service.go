// Package turrets is the robot authority logic: provisioning, claim,
// desired-state changes (versioned, published retained) and ingest of what
// robots report. There is deliberately no fire/target path (design.md §3.1).
package turrets

import (
	"context"
	"crypto/rand"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/hex"
	"errors"
	"fmt"
	mrand "math/rand/v2"
	"sync"
	"time"

	"github.com/google/uuid"
	"go.uber.org/zap"

	"mobturret/server/internal/db"
	"mobturret/server/internal/payload"
)

var (
	// ErrInvalidClaim: unknown robot or wrong claim code (indistinguishable
	// on purpose, so robot ids cannot be enumerated).
	ErrInvalidClaim = errors.New("invalid claim")
	// ErrNotFound: unknown robot or not owned by the caller.
	ErrNotFound = errors.New("turret not found")
)

// Publisher sends a full desired document on turret/{id}/state/desired.
type Publisher interface {
	PublishDesired(ctx context.Context, robotID string, d payload.Desired) error
}

// DesiredPatch is the body of PATCH /turrets/{id}/desired (nil = unchanged).
type DesiredPatch struct {
	Mode   *string
	Armed  *bool
	Config *payload.Config
}

type Service struct {
	repo  db.Turrets
	pub   Publisher
	log   *zap.Logger
	now   func() time.Time
	locks sync.Map // robot_id -> *sync.Mutex
}

func NewService(repo db.Turrets, pub Publisher, log *zap.Logger) *Service {
	return &Service{repo: repo, pub: pub, log: log, now: time.Now}
}

// lock serializes version bump + publish per robot inside this process, so
// retained desired documents are published in version order. The DynamoDB
// conditional write keeps versions monotonic across processes as well.
func (s *Service) lock(robotID string) func() {
	m, _ := s.locks.LoadOrStore(robotID, &sync.Mutex{})
	mu := m.(*sync.Mutex)
	mu.Lock()
	return mu.Unlock
}

// HashClaimCode returns the stored form of a claim code. Codes are random
// with >= 100 bits of entropy, so a plain SHA-256 is sufficient.
func HashClaimCode(code string) string {
	h := sha256.Sum256([]byte(code))
	return hex.EncodeToString(h[:])
}

// Provisioned is what the operator gets back from Provision.
type Provisioned struct {
	RobotID   string
	ClaimCode string
	Desired   payload.Desired
}

// Provision creates a robot with desired {version 1, SAFE, disarmed},
// stores only the claim code hash and publishes the desired document.
func (s *Service) Provision(ctx context.Context, hwSerial string) (Provisioned, error) {
	p := Provisioned{
		RobotID:   uuid.NewString(),
		ClaimCode: rand.Text(), // 26 chars base32, 128 bits
		Desired: payload.Desired{
			V: payload.SchemaV, Version: 1, IssuedAtMs: s.now().UnixMilli(),
			Mode: payload.ModeSafe, Armed: false,
		},
	}
	err := s.repo.CreateTurret(ctx, db.Turret{
		RobotID:       p.RobotID,
		ClaimCodeHash: HashClaimCode(p.ClaimCode),
		HWSerial:      hwSerial,
		Status:        payload.StatusOffline,
		Desired:       p.Desired,
	})
	if err != nil {
		return Provisioned{}, err
	}
	if err := s.pub.PublishDesired(ctx, p.RobotID, p.Desired); err != nil {
		return Provisioned{}, err
	}
	return p, nil
}

// Claim binds robotID to userID. Re-claiming an owned robot is idempotent.
func (s *Service) Claim(ctx context.Context, userID, robotID, code string) (db.Turret, error) {
	t, err := s.repo.GetTurret(ctx, robotID)
	if errors.Is(err, db.ErrNotFound) {
		return db.Turret{}, ErrInvalidClaim
	}
	if err != nil {
		return db.Turret{}, err
	}
	if subtle.ConstantTimeCompare([]byte(HashClaimCode(code)), []byte(t.ClaimCodeHash)) != 1 {
		return db.Turret{}, ErrInvalidClaim
	}
	switch t.OwnerID {
	case userID:
		return t, nil
	case "":
	default:
		return db.Turret{}, db.ErrAlreadyClaimed
	}
	if err := s.repo.ClaimTurret(ctx, robotID, userID); err != nil {
		if errors.Is(err, db.ErrAlreadyClaimed) { // lost a race: re-check who won
			return s.Claim(ctx, userID, robotID, code)
		}
		return db.Turret{}, err
	}
	t.OwnerID = userID
	return t, nil
}

func (s *Service) List(ctx context.Context, userID string) ([]db.Turret, error) {
	return s.repo.ListTurretsByOwner(ctx, userID)
}

// Get returns an owned robot (ErrNotFound for unknown or not owned).
func (s *Service) Get(ctx context.Context, userID, robotID string) (db.Turret, error) {
	t, err := s.repo.GetTurret(ctx, robotID)
	if errors.Is(err, db.ErrNotFound) || (err == nil && t.OwnerID != userID) {
		return db.Turret{}, ErrNotFound
	}
	return t, err
}

// PatchDesired merges p into the current desired state, bumps the version,
// persists it (conditional on the previous version) and publishes the full
// document retained. Returns the new version. Owner-only; rules are not
// patchable (they belong to the arena game service, see SetRules).
func (s *Service) PatchDesired(ctx context.Context, userID, robotID string, p DesiredPatch) (int64, error) {
	get := func() (db.Turret, error) { return s.Get(ctx, userID, robotID) }
	return s.updateDesired(ctx, robotID, get, func(next *payload.Desired) {
		if p.Mode != nil {
			next.Mode = *p.Mode
		}
		if p.Armed != nil {
			next.Armed = *p.Armed
		}
		if p.Config != nil {
			merged := payload.Config{}
			if next.Config != nil {
				merged = *next.Config
			}
			if p.Config.VideoCaptureEnabled != nil {
				merged.VideoCaptureEnabled = p.Config.VideoCaptureEnabled
			}
			if p.Config.TelemetryHz != nil {
				merged.TelemetryHz = p.Config.TelemetryHz
			}
			next.Config = &merged
		}
	})
}

// RulesUpdate is an authority write of the arena game service (ARENA.md):
// Rules replaces desired.rules as a whole; Mode / Armed are optional
// (nil = unchanged).
type RulesUpdate struct {
	Rules payload.Rules
	Mode  *string
	Armed *bool
}

// SetRules writes the match rules (and optionally mode / armed) into the
// robot's desired state through the same versioned, persisted, republished
// path as PatchDesired. It is not owner-restricted (the edge game service
// is the authority over every robot in a match) and not exposed over HTTP.
func (s *Service) SetRules(ctx context.Context, robotID string, u RulesUpdate) (int64, error) {
	get := func() (db.Turret, error) {
		t, err := s.repo.GetTurret(ctx, robotID)
		if errors.Is(err, db.ErrNotFound) {
			return db.Turret{}, ErrNotFound
		}
		return t, err
	}
	return s.updateDesired(ctx, robotID, get, func(next *payload.Desired) {
		r := u.Rules // copy: never alias the caller's or the stored document
		next.Rules = &r
		if u.Mode != nil {
			next.Mode = *u.Mode
		}
		if u.Armed != nil {
			next.Armed = *u.Armed
		}
	})
}

// updateDesired is read → mutate → conditional write (retry on a version
// conflict) → publish newest, under the per-robot lock.
func (s *Service) updateDesired(ctx context.Context, robotID string, get func() (db.Turret, error), mutate func(*payload.Desired)) (int64, error) {
	unlock := s.lock(robotID)
	defer unlock()
	for attempt := 0; attempt < 20; attempt++ {
		if attempt > 0 { // another process won the conditional write; back off
			time.Sleep(time.Duration(5+mrand.IntN(20*attempt)) * time.Millisecond)
		}
		t, err := get()
		if err != nil {
			return 0, err
		}
		next := t.Desired
		next.V = payload.SchemaV
		next.Version = t.Desired.Version + 1
		next.IssuedAtMs = s.now().UnixMilli()
		mutate(&next)
		err = s.repo.PutDesired(ctx, robotID, t.Desired.Version, next)
		if errors.Is(err, db.ErrVersionConflict) {
			continue
		}
		if err != nil {
			return 0, err
		}
		if err := s.publishNewest(ctx, robotID, next); err != nil {
			// Persisted but maybe not on the wire: the next update publishes
			// a newer full document.
			return 0, fmt.Errorf("desired v%d persisted but not published: %w", next.Version, err)
		}
		return next.Version, nil
	}
	return 0, errors.New("desired update: too many concurrent writers")
}

// maxRepublish bounds the re-read loop in publishNewest.
const maxRepublish = 5

// publishNewest publishes d, then re-reads the robot and republishes the
// stored document while it is newer than the last one published. The
// in-process lock does not order publishes of other processes (Lambda
// instances): a delayed publish of v5 may reach the broker after another
// process published v6. Every writer re-reading after its own publish makes
// the last retained publish carry the newest version.
func (s *Service) publishNewest(ctx context.Context, robotID string, d payload.Desired) error {
	for i := 0; ; i++ {
		if err := s.pub.PublishDesired(ctx, robotID, d); err != nil {
			return err
		}
		if i == maxRepublish {
			return nil
		}
		t, err := s.repo.GetTurret(ctx, robotID)
		if err != nil {
			return fmt.Errorf("re-read after publishing v%d: %w", d.Version, err)
		}
		if t.Desired.Version <= d.Version {
			return nil
		}
		d = t.Desired
	}
}
