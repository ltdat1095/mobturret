package rtc

import (
	"context"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"errors"
	"testing"
	"time"

	"go.uber.org/zap"

	"mobturret/server/internal/db"
	"mobturret/server/internal/db/memdb"
	"mobturret/server/internal/lease"
	"mobturret/server/internal/payload"
	"mobturret/server/internal/turrets"
)

const (
	robotID = "0b0e7a52-3f0c-4c8e-9d2a-7f1f6c1d2e3f"
	ownerA  = "11111111-2222-4333-8444-555555555555"
)

type nopDesired struct{}

func (nopDesired) PublishDesired(context.Context, string, payload.Desired) error { return nil }

type fakeSignal struct{ got [][]byte }

func (f *fakeSignal) PublishSignal(_ context.Context, _ string, b []byte) error {
	f.got = append(f.got, b)
	return nil
}

type world struct {
	svc   *Service
	repo  *memdb.Memory
	sig   *fakeSignal
	clock time.Time
	li    *lease.Issuer
}

func newWorld(t *testing.T, status string) *world {
	t.Helper()
	repo := memdb.New()
	if err := repo.CreateTurret(context.Background(), db.Turret{
		RobotID: robotID, OwnerID: ownerA, Status: status,
		Desired: payload.Desired{V: 1, Version: 1, Mode: payload.ModeSafe},
	}); err != nil {
		t.Fatal(err)
	}
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	w := &world{repo: repo, sig: &fakeSignal{}, clock: time.Now()}
	w.li = lease.NewIssuer(key, "cloud", 8*time.Second)
	w.svc = New(turrets.NewService(repo, nopDesired{}, zap.NewNop()), w.li, w.sig, zap.NewNop())
	w.svc.now = func() time.Time { return w.clock }
	return w
}

func TestSessionOfflineRobot(t *testing.T) {
	w := newWorld(t, payload.StatusOffline)
	if _, err := w.svc.Session(context.Background(), ownerA, robotID); !errors.Is(err, ErrRobotOffline) {
		t.Fatalf("err = %v, want ErrRobotOffline", err)
	}
}

func TestSessionNotOwner(t *testing.T) {
	w := newWorld(t, payload.StatusOnline)
	other := "99999999-2222-4333-8444-555555555555"
	if _, err := w.svc.Session(context.Background(), other, robotID); !errors.Is(err, turrets.ErrNotFound) {
		t.Fatalf("err = %v, want ErrNotFound", err)
	}
}

func TestSessionRenewReleaseAndTakeover(t *testing.T) {
	w := newWorld(t, payload.StatusOnline)
	ctx := context.Background()
	s1, err := w.svc.Session(ctx, ownerA, robotID)
	if err != nil {
		t.Fatal(err)
	}
	if s1.Signaling.Type != "relay" || s1.Signaling.URL != "/turrets/"+robotID+"/rtc-signal" {
		t.Fatalf("signaling = %+v", s1.Signaling)
	}
	c1, err := w.li.Verify(s1.Lease)
	if err != nil {
		t.Fatal(err)
	}
	if c1.RobotID != robotID || c1.Controller != "user:"+ownerA || s1.LeaseExpMs != c1.ExpiresAt*1000 {
		t.Fatalf("claims %+v exp_ms %d", c1, s1.LeaseExpMs)
	}

	g, err := w.svc.Renew(ctx, ownerA, robotID, s1.SessionID)
	if err != nil {
		t.Fatal(err)
	}
	c2, _ := w.li.Verify(g.Lease)
	if c2.Seq <= c1.Seq {
		t.Fatalf("renewed seq %d not > %d", c2.Seq, c1.Seq)
	}

	// Same user opens a second session: takes over, old session can't renew.
	s2, err := w.svc.Session(ctx, ownerA, robotID)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := w.svc.Renew(ctx, ownerA, robotID, s1.SessionID); !errors.Is(err, ErrLeaseHeld) {
		t.Fatalf("old session renew: %v, want ErrLeaseHeld", err)
	}

	// Release of a stale session is a no-op; the current one still renews.
	if err := w.svc.Release(ctx, ownerA, robotID, s1.SessionID); err != nil {
		t.Fatal(err)
	}
	if _, err := w.svc.Renew(ctx, ownerA, robotID, s2.SessionID); err != nil {
		t.Fatal(err)
	}
	if err := w.svc.Release(ctx, ownerA, robotID, s2.SessionID); err != nil {
		t.Fatal(err)
	}
	if _, err := w.svc.Renew(ctx, ownerA, robotID, s2.SessionID); !errors.Is(err, ErrLeaseHeld) {
		t.Fatalf("after release: %v, want ErrLeaseHeld", err)
	}
}

// A valid lease held by someone else (e.g. an arena guest) blocks the
// owner until it expires.
func TestLeaseHeldUntilExpiry(t *testing.T) {
	w := newWorld(t, payload.StatusOnline)
	ctx := context.Background()
	w.svc.holders[robotID] = holder{
		userID: "guest-1", sessionID: "s", expires: w.clock.Add(5 * time.Second),
	}
	if _, err := w.svc.Session(ctx, ownerA, robotID); !errors.Is(err, ErrLeaseHeld) {
		t.Fatalf("err = %v, want ErrLeaseHeld", err)
	}
	w.clock = w.clock.Add(6 * time.Second)
	if _, err := w.svc.Session(ctx, ownerA, robotID); err != nil {
		t.Fatalf("after expiry: %v", err)
	}
}

func TestRelayOnlyForHolderAndBufferReset(t *testing.T) {
	w := newWorld(t, payload.StatusOnline)
	ctx := context.Background()
	if err := w.svc.SignalIn(ctx, ownerA, robotID, []byte(`{"v":1,"type":"hello"}`)); !errors.Is(err, ErrLeaseHeld) {
		t.Fatalf("signal without session: %v, want ErrLeaseHeld", err)
	}
	w.svc.FromRobot(robotID, []byte(`{"v":1,"type":"offer","sdp":"old"}`))

	if _, err := w.svc.Session(ctx, ownerA, robotID); err != nil {
		t.Fatal(err)
	}
	p, err := w.svc.Poll(ctx, ownerA, robotID, 0)
	if err != nil {
		t.Fatal(err)
	}
	if len(p.Items) != 0 {
		t.Fatalf("stale offer leaked into the new session: %s", p.Items[0].Msg)
	}
	if err := w.svc.SignalIn(ctx, ownerA, robotID, []byte(`{"v":1,"type":"hello"}`)); err != nil {
		t.Fatal(err)
	}
	if len(w.sig.got) != 1 {
		t.Fatalf("published %d", len(w.sig.got))
	}
	w.svc.FromRobot(robotID, []byte(`{"v":1,"type":"offer","sdp":"new"}`))
	p, _ = w.svc.Poll(ctx, ownerA, robotID, 0)
	if len(p.Items) != 1 || p.Next != p.Items[0].Seq {
		t.Fatalf("poll = %+v", p)
	}
	p2, _ := w.svc.Poll(ctx, ownerA, robotID, p.Next)
	if len(p2.Items) != 0 || p2.Next != p.Next {
		t.Fatalf("second poll = %+v", p2)
	}
}

type fakeGate struct{ uid string }

func (g fakeGate) MatchController(string) (string, bool) { return g.uid, g.uid != "" }

// During a match only the robot's player may open / renew a session.
func TestMatchGate(t *testing.T) {
	w := newWorld(t, payload.StatusOnline)
	ctx := context.Background()
	s, err := w.svc.Session(ctx, ownerA, robotID)
	if err != nil {
		t.Fatal(err)
	}
	w.svc.SetMatchGate(fakeGate{uid: ownerA})
	if _, err := w.svc.Renew(ctx, ownerA, robotID, s.SessionID); err != nil {
		t.Fatalf("player renew: %v", err)
	}
	w.svc.SetMatchGate(fakeGate{uid: "99999999-2222-4333-8444-555555555555"})
	if _, err := w.svc.Session(ctx, ownerA, robotID); !errors.Is(err, ErrLeaseHeld) {
		t.Fatalf("session: %v, want ErrLeaseHeld", err)
	}
	if _, err := w.svc.Renew(ctx, ownerA, robotID, s.SessionID); !errors.Is(err, ErrLeaseHeld) {
		t.Fatalf("renew: %v, want ErrLeaseHeld", err)
	}
	w.svc.SetMatchGate(fakeGate{}) // no match
	if _, err := w.svc.Session(ctx, ownerA, robotID); err != nil {
		t.Fatal(err)
	}
}

type hookGate struct {
	fakeGate
	calls [][2]string
}

func (g *hookGate) PlayerReconnected(_ context.Context, robot, user string) {
	g.calls = append(g.calls, [2]string{robot, user})
}

// Every successful session tells the game (re-arm after a lost lease);
// refused sessions do not.
func TestReconnectHook(t *testing.T) {
	w := newWorld(t, payload.StatusOnline)
	ctx := context.Background()
	g := &hookGate{fakeGate: fakeGate{uid: ownerA}}
	w.svc.SetMatchGate(g)
	if _, err := w.svc.Session(ctx, ownerA, robotID); err != nil {
		t.Fatal(err)
	}
	if len(g.calls) != 1 || g.calls[0] != [2]string{robotID, ownerA} {
		t.Fatalf("calls = %v", g.calls)
	}
	g.uid = "99999999-2222-4333-8444-555555555555"
	if _, err := w.svc.Session(ctx, ownerA, robotID); !errors.Is(err, ErrLeaseHeld) {
		t.Fatal(err)
	}
	if len(g.calls) != 1 {
		t.Fatal("hook called for a refused session")
	}
}
