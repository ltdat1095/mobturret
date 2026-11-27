package turrets

import (
	"context"
	"errors"
	"testing"

	"go.uber.org/zap"

	"mobturret/server/internal/db/memdb"
	"mobturret/server/internal/payload"
)

const (
	telemetryBody = `{"v":1,"ts_ms":1,"yaw_cdeg":0,"pitch_cdeg":0,"batt_mv":7400,"temp_c":30,"fault_flags":0}`
	onlineBody    = `{"v":1,"state":"ONLINE"}`
	offlineBody   = `{"v":1,"state":"OFFLINE"}`
)

func TestIngestAtUsesReceiveTime(t *testing.T) {
	repo := newRepo(t, 1)
	s := NewService(repo, nil, zap.NewNop())
	ctx := context.Background()
	if err := s.IngestAt(ctx, "turret/"+robotID+"/telemetry", []byte(telemetryBody), false, 1234); err != nil {
		t.Fatal(err)
	}
	tur, _ := repo.GetTurret(ctx, robotID)
	if tur.LastSeenMs != 1234 || tur.LastTelemetry == nil {
		t.Fatalf("last_seen %d telemetry %v", tur.LastSeenMs, tur.LastTelemetry)
	}
	// Retained replays are not a sign of life.
	if err := s.IngestAt(ctx, "turret/"+robotID+"/telemetry", []byte(telemetryBody), true, 9999); err != nil {
		t.Fatal(err)
	}
	if tur, _ = repo.GetTurret(ctx, robotID); tur.LastSeenMs != 1234 {
		t.Fatalf("last_seen %d after retained", tur.LastSeenMs)
	}
}

func TestIngestAtDropsWithoutError(t *testing.T) {
	s := NewService(newRepo(t, 1), nil, zap.NewNop())
	ctx := context.Background()
	for _, c := range []struct{ topic, body string }{
		{"turret/" + robotID + "/telemetry", `{"v":1}`},                          // invalid payload
		{"turret/" + robotID + "/telemetry", `not json`},                         // malformed
		{"turret/aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee/telemetry", telemetryBody}, // unknown robot
		{"turret/not-a-uuid/status", onlineBody},                                 // bad topic
		{"turret/" + robotID + "/evt/fire", `{}`},                                // not ingested
	} {
		if err := s.IngestAt(ctx, c.topic, []byte(c.body), false, 1); err != nil {
			t.Errorf("%s %s: %v", c.topic, c.body, err)
		}
	}
}

var errThrottled = errors.New("throttled")

// throttled fails every telemetry write like a DynamoDB throttle would.
type throttled struct{ *memdb.Memory }

func (throttled) SetTelemetry(context.Context, string, payload.Doc, int64) error { return errThrottled }

func TestIngestAtReturnsTransientErrors(t *testing.T) {
	s := NewService(throttled{newRepo(t, 1)}, nil, zap.NewNop())
	err := s.IngestAt(context.Background(), "turret/"+robotID+"/telemetry", []byte(telemetryBody), false, 1)
	if !errors.Is(err, errThrottled) {
		t.Fatalf("err = %v, want throttled", err)
	}
}

func TestStatusOrdering(t *testing.T) {
	repo := newRepo(t, 1)
	s := NewService(repo, nil, zap.NewNop())
	ctx := context.Background()
	status := func() string { tur, _ := repo.GetTurret(ctx, robotID); return tur.Status }
	topic := "turret/" + robotID + "/status"

	must := func(err error) {
		t.Helper()
		if err != nil {
			t.Fatal(err)
		}
	}
	must(s.IngestAt(ctx, topic, []byte(onlineBody), false, 200))
	// A late LWT from the previous session is older than the ONLINE.
	must(s.IngestAt(ctx, topic, []byte(offlineBody), false, 100))
	if status() != payload.StatusOnline {
		t.Fatal("late OFFLINE status flipped the robot")
	}
	// A late lifecycle disconnect after a reconnect is ignored too.
	must(s.Disconnected(ctx, robotID, 150))
	if status() != payload.StatusOnline {
		t.Fatal("late disconnect event flipped the robot")
	}
	// A newer disconnect marks it OFFLINE.
	must(s.Disconnected(ctx, robotID, 300))
	if status() != payload.StatusOffline {
		t.Fatal("disconnect did not mark OFFLINE")
	}
	// Unknown and non-robot client IDs are ignored.
	must(s.Disconnected(ctx, "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee", 400))
	must(s.Disconnected(ctx, "mobturret-server", 400))
}
