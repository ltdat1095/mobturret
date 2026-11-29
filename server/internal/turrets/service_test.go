package turrets

import (
	"context"
	"sync"
	"testing"
	"time"

	"go.uber.org/zap"

	"mobturret/server/internal/db"
	"mobturret/server/internal/db/memdb"
	"mobturret/server/internal/payload"
)

const (
	robotID = "0b0e7a52-3f0c-4c8e-9d2a-7f1f6c1d2e3f"
	ownerID = "11111111-2222-4333-8444-555555555555"
)

// fakePub records publishes in "broker" order; hook runs before a publish is
// recorded (so it can delay it).
type fakePub struct {
	mu   sync.Mutex
	hook func(payload.Desired)
	got  []int64
}

func (p *fakePub) PublishDesired(_ context.Context, _ string, d payload.Desired) error {
	if p.hook != nil {
		p.hook(d)
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	p.got = append(p.got, d.Version)
	return nil
}

func (p *fakePub) versions() []int64 {
	p.mu.Lock()
	defer p.mu.Unlock()
	return append([]int64(nil), p.got...)
}

func newRepo(t *testing.T, version int64) *memdb.Memory {
	t.Helper()
	repo := memdb.New()
	err := repo.CreateTurret(context.Background(), db.Turret{
		RobotID: robotID, OwnerID: ownerID, Status: payload.StatusOffline,
		Desired: payload.Desired{V: 1, Version: version, Mode: payload.ModeSafe},
	})
	if err != nil {
		t.Fatal(err)
	}
	return repo
}

// Two processes (own Service, own lock) on one table: v5's publish is delayed
// until after v6 was written and published. The last publish must be v6.
func TestRepublishIfNewer(t *testing.T) {
	repo := newRepo(t, 4)
	release := make(chan struct{})
	inPublish := make(chan struct{})
	pub := &fakePub{hook: func(d payload.Desired) {
		if d.Version == 5 {
			close(inPublish)
			<-release
		}
	}}
	a := NewService(repo, pub, zap.NewNop())
	b := NewService(repo, pub, zap.NewNop())
	ctx := context.Background()

	done := make(chan error, 1)
	manual := payload.ModeManual
	go func() {
		v, err := a.PatchDesired(ctx, ownerID, robotID, DesiredPatch{Mode: &manual})
		if err == nil && v != 5 {
			t.Errorf("a: version %d, want 5", v)
		}
		done <- err
	}()
	<-inPublish // v5 persisted, its publish is in flight

	armed := true
	if v, err := b.PatchDesired(ctx, ownerID, robotID, DesiredPatch{Armed: &armed}); err != nil || v != 6 {
		t.Fatalf("b: %d, %v", v, err)
	}
	close(release)
	if err := <-done; err != nil {
		t.Fatal(err)
	}

	got := pub.versions()
	want := []int64{6, 5, 6}
	if len(got) != len(want) {
		t.Fatalf("publishes %v, want %v", got, want)
	}
	for i := range want {
		if got[i] != want[i] {
			t.Fatalf("publishes %v, want %v", got, want)
		}
	}
	tur, _ := repo.GetTurret(ctx, robotID)
	if tur.Desired.Version != 6 || tur.Desired.Mode != payload.ModeManual || !tur.Desired.Armed {
		t.Fatalf("stored %+v", tur.Desired)
	}
}

// A writer that keeps losing to newer versions stops after maxRepublish
// re-reads (each newer writer does its own re-read).
func TestRepublishBounded(t *testing.T) {
	repo := newRepo(t, 1)
	pub := &fakePub{}
	pub.hook = func(d payload.Desired) { // another process writes a newer version on every publish
		cur, _ := repo.GetTurret(context.Background(), robotID)
		next := cur.Desired
		next.Version++
		_ = repo.PutDesired(context.Background(), robotID, cur.Desired.Version, next)
	}
	s := NewService(repo, pub, zap.NewNop())
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	safe := payload.ModeSafe
	if _, err := s.PatchDesired(ctx, ownerID, robotID, DesiredPatch{Mode: &safe}); err != nil {
		t.Fatal(err)
	}
	if n := len(pub.versions()); n != maxRepublish+1 {
		t.Fatalf("%d publishes, want %d", n, maxRepublish+1)
	}
}

// SetRules is not owner-restricted, bumps the version, and a later owner
// PATCH keeps the rules.
func TestSetRulesThenPatchKeepsRules(t *testing.T) {
	repo := newRepo(t, 3)
	pub := &fakePub{}
	svc := NewService(repo, pub, zap.NewNop())
	ctx := context.Background()
	hp, phase := int64(2), payload.PhaseLive
	armed := true
	v, err := svc.SetRules(ctx, robotID, RulesUpdate{Rules: payload.Rules{HP: &hp, MatchPhase: &phase}, Armed: &armed})
	if err != nil || v != 4 {
		t.Fatalf("SetRules: v%d %v", v, err)
	}
	mode := payload.ModeManual
	if _, err := svc.PatchDesired(ctx, ownerID, robotID, DesiredPatch{Mode: &mode}); err != nil {
		t.Fatal(err)
	}
	got, _ := repo.GetTurret(ctx, robotID)
	if got.Desired.Version != 5 || got.Desired.Rules == nil || *got.Desired.Rules.HP != 2 || !got.Desired.Armed || got.Desired.Mode != mode {
		t.Fatalf("desired: %+v rules %+v", got.Desired, got.Desired.Rules)
	}
	if _, err := svc.SetRules(ctx, "00000000-0000-4000-8000-000000000000", RulesUpdate{}); err != ErrNotFound {
		t.Fatalf("unknown robot: %v", err)
	}
	if vs := pub.versions(); len(vs) != 2 || vs[1] != 5 {
		t.Fatalf("published %v", vs)
	}
}
