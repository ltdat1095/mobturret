package main

import (
	"context"
	"errors"
	"os"
	"path/filepath"
	"testing"
	"time"

	"go.uber.org/zap"

	"mobturret/server/internal/db"
	"mobturret/server/internal/db/memdb"
	"mobturret/server/internal/payload"
	"mobturret/server/internal/turrets"
)

const robotID = "0b0e7a52-3f0c-4c8e-9d2a-7f1f6c1d2e3f" // as in testdata/

func newTestHandler(t *testing.T, repo db.Turrets) *handler {
	t.Helper()
	if err := repo.CreateTurret(context.Background(), db.Turret{
		RobotID: robotID, Status: payload.StatusOffline,
		Desired: payload.Desired{V: 1, Version: 1, Mode: payload.ModeSafe},
	}); err != nil {
		t.Fatal(err)
	}
	return &handler{svc: turrets.NewService(repo, nil, zap.NewNop()), log: zap.NewNop(), now: time.Now}
}

func fixture(t *testing.T, name string) []byte {
	t.Helper()
	b, err := os.ReadFile(filepath.Join("testdata", name))
	if err != nil {
		t.Fatal(err)
	}
	return b
}

func TestRecordedEvents(t *testing.T) {
	repo := memdb.New()
	h := newTestHandler(t, repo)
	ctx := context.Background()
	get := func() db.Turret {
		tur, err := repo.GetTurret(ctx, robotID)
		if err != nil {
			t.Fatal(err)
		}
		return tur
	}
	handle := func(name string) {
		t.Helper()
		if err := h.handle(ctx, fixture(t, name)); err != nil {
			t.Fatalf("%s: %v", name, err)
		}
	}

	handle("rule-status-online.json")
	handle("rule-reported.json")
	handle("rule-telemetry.json")
	tur := get()
	if tur.Status != payload.StatusOnline || tur.Reported == nil || tur.LastTelemetry == nil ||
		tur.FirmwareVersion == "" || tur.LastSeenMs != 1795737600600 {
		t.Fatalf("after rule events: %+v", tur)
	}

	// A disconnect older than the ONLINE status (late delivery after a
	// reconnect), a kick by a newer session, and a non-robot client change
	// nothing.
	handle("lifecycle-disconnected-late.json")
	handle("lifecycle-disconnected-duplicate.json")
	handle("lifecycle-disconnected-server.json")
	if tur = get(); tur.Status != payload.StatusOnline {
		t.Fatalf("status %s, want ONLINE", tur.Status)
	}

	handle("lifecycle-disconnected.json")
	if tur = get(); tur.Status != payload.StatusOffline || tur.LastSeenMs != 1795737600600 {
		t.Fatalf("after disconnect: status %s last_seen %d", tur.Status, tur.LastSeenMs)
	}
}

func TestMalformedEventsDropped(t *testing.T) {
	h := newTestHandler(t, memdb.New())
	for _, raw := range []string{
		`not json`,
		`{}`,
		`[1,2]`,
		`{"topic":"turret/` + robotID + `/status","payload_b64":"%%%","rx_ms":1}`,
		`{"topic":"turret/` + robotID + `/status","payload_b64":"bm90IGpzb24=","rx_ms":1}`, // "not json"
		`{"eventType":"disconnected","timestamp":1}`,
		`{"eventType":"connected","clientId":"` + robotID + `","timestamp":1}`,
	} {
		if err := h.handle(context.Background(), []byte(raw)); err != nil {
			t.Errorf("%s: %v", raw, err)
		}
	}
}

var errThrottled = errors.New("throttled")

type throttled struct{ *memdb.Memory }

func (throttled) SetStatus(context.Context, string, string, int64, int64) error { return errThrottled }

// Storage failures are returned so Lambda retries the invocation.
func TestTransientErrorsReturned(t *testing.T) {
	h := newTestHandler(t, throttled{memdb.New()})
	for _, name := range []string{"rule-status-online.json", "lifecycle-disconnected.json"} {
		if err := h.handle(context.Background(), fixture(t, name)); !errors.Is(err, errThrottled) {
			t.Errorf("%s: err = %v, want throttled", name, err)
		}
	}
}
