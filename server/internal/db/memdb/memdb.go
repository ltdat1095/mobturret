// Package memdb is an in-memory db.Users + db.Turrets with the same
// conditional semantics as the DynamoDB implementation. Test-only: used by
// unit tests that must not need DynamoDB Local.
package memdb

import (
	"context"
	"errors"
	"sync"

	"mobturret/server/internal/db"
	"mobturret/server/internal/payload"
)

type Memory struct {
	mu       sync.Mutex
	users    map[string]db.User
	turrets  map[string]db.Turret
	statusMs map[string]int64
}

func New() *Memory {
	return &Memory{users: map[string]db.User{}, turrets: map[string]db.Turret{}, statusMs: map[string]int64{}}
}

func (m *Memory) CreateUser(_ context.Context, u db.User) error {
	m.mu.Lock()
	defer m.mu.Unlock()
	for _, o := range m.users {
		if o.Email == u.Email {
			return db.ErrEmailTaken
		}
	}
	m.users[u.UserID] = u
	return nil
}

func (m *Memory) GetUser(_ context.Context, userID string) (db.User, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	u, ok := m.users[userID]
	if !ok {
		return db.User{}, db.ErrNotFound
	}
	return u, nil
}

func (m *Memory) GetUserByEmail(_ context.Context, email string) (db.User, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	for _, u := range m.users {
		if u.Email == email {
			return u, nil
		}
	}
	return db.User{}, db.ErrNotFound
}

func (m *Memory) CreateTurret(_ context.Context, t db.Turret) error {
	m.mu.Lock()
	defer m.mu.Unlock()
	if _, ok := m.turrets[t.RobotID]; ok {
		return errors.New("robot exists")
	}
	m.turrets[t.RobotID] = t
	return nil
}

func (m *Memory) GetTurret(_ context.Context, robotID string) (db.Turret, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	t, ok := m.turrets[robotID]
	if !ok {
		return db.Turret{}, db.ErrNotFound
	}
	return t, nil
}

func (m *Memory) ListTurretsByOwner(_ context.Context, ownerID string) ([]db.Turret, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	res := []db.Turret{}
	for _, t := range m.turrets {
		if t.OwnerID == ownerID {
			res = append(res, t)
		}
	}
	return res, nil
}

func (m *Memory) ClaimTurret(_ context.Context, robotID, ownerID string) error {
	return m.edit(robotID, func(t *db.Turret) error {
		if t.OwnerID != "" {
			return db.ErrAlreadyClaimed
		}
		t.OwnerID = ownerID
		return nil
	})
}

func (m *Memory) PutDesired(_ context.Context, robotID string, prevVersion int64, d payload.Desired) error {
	return m.edit(robotID, func(t *db.Turret) error {
		if t.Desired.Version != prevVersion {
			return db.ErrVersionConflict
		}
		t.Desired = d
		return nil
	})
}

func (m *Memory) SetReported(_ context.Context, robotID string, doc payload.Doc, seenMs int64) error {
	return m.edit(robotID, func(t *db.Turret) error {
		t.Reported = doc
		t.FirmwareVersion, _ = payload.String(doc, "firmware_version")
		seen(t, seenMs)
		return nil
	})
}

func (m *Memory) SetTelemetry(_ context.Context, robotID string, doc payload.Doc, seenMs int64) error {
	return m.edit(robotID, func(t *db.Turret) error {
		t.LastTelemetry = doc
		seen(t, seenMs)
		return nil
	})
}

func (m *Memory) SetStatus(_ context.Context, robotID, status string, atMs, seenMs int64) error {
	return m.edit(robotID, func(t *db.Turret) error {
		if prev, ok := m.statusMs[robotID]; ok && prev > atMs {
			return db.ErrStaleStatus
		}
		m.statusMs[robotID] = atMs
		t.Status = status
		seen(t, seenMs)
		return nil
	})
}

func seen(t *db.Turret, seenMs int64) {
	if seenMs > 0 {
		t.LastSeenMs = seenMs
	}
}

// edit applies f to a copy of the stored robot and keeps it if f succeeds.
func (m *Memory) edit(robotID string, f func(*db.Turret) error) error {
	m.mu.Lock()
	defer m.mu.Unlock()
	t, ok := m.turrets[robotID]
	if !ok {
		return db.ErrNotFound
	}
	if err := f(&t); err != nil {
		return err
	}
	m.turrets[robotID] = t
	return nil
}
