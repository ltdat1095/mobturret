// Package db defines the repositories (design.md §5) and their DynamoDB
// implementation. The arena edge server will add a SQLite implementation of
// the same interfaces (ARENA.md §13).
package db

import (
	"context"
	"errors"

	"mobturret/server/internal/payload"
)

var (
	ErrNotFound       = errors.New("not found")
	ErrEmailTaken     = errors.New("email already registered")
	ErrAlreadyClaimed = errors.New("robot already claimed")
	// ErrVersionConflict: the stored desired version is not the expected one.
	ErrVersionConflict = errors.New("desired version conflict")
	// ErrStaleStatus: the stored status is newer than the one being set.
	ErrStaleStatus = errors.New("stored status is newer")
)

// User is design.md §5.1.1 (push_tokens not used before Phase 2).
type User struct {
	UserID       string
	Email        string // normalized (lower-case)
	PasswordHash string
	CreatedAtMs  int64
}

// Turret is design.md §5.1.2.
type Turret struct {
	RobotID         string
	OwnerID         string // empty until claimed
	ClaimCodeHash   string
	HWSerial        string
	Status          string // ONLINE | OFFLINE
	LastSeenMs      int64  // 0 = never seen
	FirmwareVersion string
	Desired         payload.Desired
	Reported        payload.Doc // nil until the robot has reported once
	LastTelemetry   payload.Doc // nil until the first telemetry
}

type Users interface {
	// CreateUser fails with ErrEmailTaken if the email is registered.
	CreateUser(ctx context.Context, u User) error
	GetUser(ctx context.Context, userID string) (User, error)
	GetUserByEmail(ctx context.Context, email string) (User, error)
}

type Turrets interface {
	CreateTurret(ctx context.Context, t Turret) error
	GetTurret(ctx context.Context, robotID string) (Turret, error)
	ListTurretsByOwner(ctx context.Context, ownerID string) ([]Turret, error)
	// ClaimTurret sets owner_id if the robot has no owner yet, else
	// ErrAlreadyClaimed.
	ClaimTurret(ctx context.Context, robotID, ownerID string) error
	// PutDesired stores d only if the stored desired.version equals
	// prevVersion (ErrVersionConflict otherwise).
	PutDesired(ctx context.Context, robotID string, prevVersion int64, d payload.Desired) error
	// The Set* methods store the latest value only. seenMs > 0 also updates
	// last_seen. Unknown robots yield ErrNotFound (no item is created).
	SetReported(ctx context.Context, robotID string, doc payload.Doc, seenMs int64) error
	SetTelemetry(ctx context.Context, robotID string, doc payload.Doc, seenMs int64) error
	// SetStatus stores status with its time atMs (status_ms) unless the
	// stored status_ms is newer (ErrStaleStatus): on Lambda, status messages
	// and lifecycle events are not processed in order.
	SetStatus(ctx context.Context, robotID, status string, atMs, seenMs int64) error
}
