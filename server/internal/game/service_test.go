package game

import (
	"context"
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"sync"
	"testing"
	"time"

	"go.uber.org/zap"

	"mobturret/server/internal/contracttest"
	"mobturret/server/internal/db"
	"mobturret/server/internal/db/memdb"
	"mobturret/server/internal/payload"
	"mobturret/server/internal/turrets"
)

const (
	userA  = "aaaaaaaa-0000-4000-8000-000000000001"
	userB  = "bbbbbbbb-0000-4000-8000-000000000002"
	userC  = "cccccccc-0000-4000-8000-000000000003"
	robotA = "0a0a0a0a-0000-4000-8000-00000000000a"
	robotB = "0b0b0b0b-0000-4000-8000-00000000000b"
	robotC = "0c0c0c0c-0000-4000-8000-00000000000c"
	robotX = "0d0d0d0d-0000-4000-8000-00000000000d" // userA's second robot
)

// fakePub records every published desired document (JSON) per robot.
type fakePub struct {
	mu   sync.Mutex
	fail bool
	docs map[string][][]byte
}

func (p *fakePub) PublishDesired(_ context.Context, robotID string, d payload.Desired) error {
	p.mu.Lock()
	defer p.mu.Unlock()
	if p.fail {
		return errors.New("broker down")
	}
	b, err := json.Marshal(d)
	if err != nil {
		return err
	}
	p.docs[robotID] = append(p.docs[robotID], b)
	return nil
}

type world struct {
	t     *testing.T
	svc   *Service
	repo  *memdb.Memory
	pub   *fakePub
	ct    *contracttest.Contracts
	clock time.Time
}

func newWorld(t *testing.T) *world {
	t.Helper()
	repo := memdb.New()
	ctx := context.Background()
	for _, r := range []struct{ robot, owner, status string }{
		{robotA, userA, payload.StatusOnline},
		{robotB, userB, payload.StatusOnline},
		{robotC, userC, payload.StatusOnline},
		{robotX, userA, payload.StatusOffline},
	} {
		if err := repo.CreateTurret(ctx, db.Turret{
			RobotID: r.robot, OwnerID: r.owner, Status: r.status,
			Desired: payload.Desired{V: 1, Version: 1, Mode: payload.ModeSafe},
		}); err != nil {
			t.Fatal(err)
		}
	}
	for _, u := range []string{userA, userB, userC} {
		_ = repo.CreateUser(ctx, db.User{UserID: u, Email: u[:8] + "@example.com"})
	}
	pub := &fakePub{docs: map[string][][]byte{}}
	w := &world{t: t, repo: repo, pub: pub, ct: contracttest.Load(t), clock: time.UnixMilli(1_700_000_000_000)}
	w.svc = New(turrets.NewService(repo, pub, zap.NewNop()), repo, nil, zap.NewNop())
	w.svc.now = func() time.Time { return w.clock }
	return w
}

func (w *world) advance(d time.Duration) {
	w.clock = w.clock.Add(d)
	w.svc.Tick(context.Background())
}

// last returns the robot's last published desired document, validated
// against state-desired.schema.json.
func (w *world) last(robotID string) map[string]any {
	w.t.Helper()
	w.pub.mu.Lock()
	docs := w.pub.docs[robotID]
	w.pub.mu.Unlock()
	if len(docs) == 0 {
		w.t.Fatalf("%s: nothing published", robotID)
	}
	b := docs[len(docs)-1]
	w.ct.RequireMQTT(w.t, "state-desired.schema.json", b)
	var m map[string]any
	_ = json.Unmarshal(b, &m)
	return m
}

func (w *world) published(robotID string) int {
	w.pub.mu.Lock()
	defer w.pub.mu.Unlock()
	return len(w.pub.docs[robotID])
}

// wantRules checks desired.rules (nil value = JSON null) and, if armed /
// mode are non-empty, desired.armed / mode.
func (w *world) wantRules(robotID string, phase any, hp, ammo any, armed *bool, mode string) {
	w.t.Helper()
	d := w.last(robotID)
	r, _ := d["rules"].(map[string]any)
	if r == nil {
		w.t.Fatalf("%s: no rules in %v", robotID, d)
	}
	num := func(v any) any {
		if f, ok := v.(float64); ok {
			return int(f)
		}
		return v
	}
	if r["match_phase"] != phase || num(r["hp"]) != hp || num(r["ammo_left"]) != ammo {
		w.t.Fatalf("%s: rules = %v, want phase %v hp %v ammo %v", robotID, r, phase, hp, ammo)
	}
	for _, k := range []string{"match_phase", "hp", "ammo_left"} {
		if _, ok := r[k]; !ok {
			w.t.Fatalf("%s: rules.%s missing (must be explicit): %v", robotID, k, r)
		}
	}
	if phase != nil && num(r["fire_cooldown_ms"]) != FireCooldownMs {
		w.t.Fatalf("%s: fire_cooldown_ms = %v", robotID, r["fire_cooldown_ms"])
	}
	if armed != nil && d["armed"] != *armed {
		w.t.Fatalf("%s: armed = %v, want %v", robotID, d["armed"], *armed)
	}
	if mode != "" && d["mode"] != mode {
		w.t.Fatalf("%s: mode = %v, want %v", robotID, d["mode"], mode)
	}
}

func yes() *bool { b := true; return &b }
func no() *bool  { b := false; return &b }

func (w *world) room(p CreateParams, joins ...[2]string) Room {
	w.t.Helper()
	r := w.svc.Create(userA, p)
	for _, j := range joins {
		var err error
		if r, err = w.svc.Join(context.Background(), j[0], r.RoomID, j[1]); err != nil {
			w.t.Fatalf("join %v: %v", j, err)
		}
	}
	return r
}

func (w *world) hit(shooter, target string, seq int64) {
	w.svc.Hit(context.Background(), RefereeHit{V(), shooter, target, seq, "HULL", nil})
}

// V is a dummy ts_ms for hits.
func V() int64 { return 1 }

func (w *world) get(id string) Room {
	w.t.Helper()
	r, err := w.svc.Get(id)
	if err != nil {
		w.t.Fatal(err)
	}
	return r
}

func playerOf(r Room, userID string) Player {
	for _, p := range r.Players {
		if p.UserID == userID {
			return p
		}
	}
	return Player{}
}

func TestLifecycleAndRules(t *testing.T) {
	w := newWorld(t)
	ctx := context.Background()
	r := w.room(CreateParams{}, [2]string{userA, robotA}, [2]string{userB, robotB})
	if r.Phase != "LOBBY" || r.MaxPlayers != 4 || r.HPStart != 3 || r.AmmoStart != 20 || r.DurationS != 180 || r.Name != "Arena" {
		t.Fatalf("defaults: %+v", r)
	}
	if r.Players[0].Colour != Colours[0] || r.Players[1].Colour != Colours[1] || r.Players[0].Email != "aaaaaaaa@example.com" {
		t.Fatalf("players: %+v", r.Players)
	}
	if w.published(robotA) != 0 {
		t.Fatal("LOBBY must not write rules")
	}

	if _, err := w.svc.Start(ctx, userB, r.RoomID); !errors.Is(err, ErrNotHost) {
		t.Fatalf("start by non-host: %v", err)
	}
	r, err := w.svc.Start(ctx, userA, r.RoomID)
	if err != nil {
		t.Fatal(err)
	}
	if r.Phase != "COUNTDOWN" || *r.StartsAtMs != w.clock.UnixMilli()+3000 || *r.EndsAtMs != *r.StartsAtMs+180_000 {
		t.Fatalf("countdown: %+v", r)
	}
	for _, id := range []string{robotA, robotB} {
		w.wantRules(id, "COUNTDOWN", 3, 20, yes(), "MANUAL")
	}
	if _, err := w.svc.Start(ctx, userA, r.RoomID); !errors.Is(err, ErrRoomNotJoinable) {
		t.Fatalf("second start: %v", err)
	}
	if _, err := w.svc.Join(ctx, userC, r.RoomID, robotC); !errors.Is(err, ErrRoomNotJoinable) {
		t.Fatalf("join in COUNTDOWN: %v", err)
	}

	w.hit(robotB, robotA, 1) // before LIVE: ignored
	w.advance(2900 * time.Millisecond)
	if w.get(r.RoomID).Phase != "COUNTDOWN" {
		t.Fatal("LIVE too early")
	}
	w.advance(100 * time.Millisecond)
	if got := w.get(r.RoomID); got.Phase != "LIVE" || playerOf(got, userA).HP != 3 {
		t.Fatalf("live: %+v", got)
	}
	w.wantRules(robotA, "LIVE", 3, 20, yes(), "MANUAL")

	w.hit(robotB, robotA, 1)
	w.hit(robotB, robotA, 1) // duplicate shot_seq
	w.hit(robotA, robotA, 9) // self
	w.hit(robotC, robotA, 1) // not in the room
	got := w.get(r.RoomID)
	if a, b := playerOf(got, userA), playerOf(got, userB); a.HP != 2 || b.Score != 1 || b.HP != 3 || a.Score != 0 {
		t.Fatalf("after 1 hit: %+v", got.Players)
	}
	w.wantRules(robotA, "LIVE", 2, 20, yes(), "")
	w.hit(robotA, robotB, 1) // same seq, other shooter: counts
	w.hit(robotB, robotA, 2)
	w.hit(robotB, robotA, 3)
	got = w.get(r.RoomID)
	if a := playerOf(got, userA); a.HP != 0 || a.Alive {
		t.Fatalf("A not out: %+v", a)
	}
	if got.Phase != "ENDED" || got.WinnerUserID == nil || *got.WinnerUserID != userB {
		t.Fatalf("ended: %+v", got)
	}
	w.wantRules(robotA, "ENDED", 0, 0, no(), "")
	w.wantRules(robotB, "ENDED", 2, 0, no(), "")
	w.hit(robotA, robotB, 7) // after ENDED: ignored
	if playerOf(w.get(r.RoomID), userB).HP != 2 {
		t.Fatal("hit counted after ENDED")
	}

	// Leaving an ENDED room clears the rules (standalone again).
	if _, err := w.svc.Leave(ctx, userA, r.RoomID); err != nil {
		t.Fatal(err)
	}
	w.wantRules(robotA, nil, nil, nil, no(), "")
	if len(w.get(r.RoomID).Players) != 2 {
		t.Fatal("ENDED room keeps its result")
	}
	n := w.published(robotA)
	if _, err := w.svc.Leave(ctx, userA, r.RoomID); err != nil || w.published(robotA) != n {
		t.Fatal("second leave must be a no-op")
	}

	// B never leaves: joining a new room releases the ENDED one.
	r2 := w.svc.Create(userB, CreateParams{})
	if _, err := w.svc.Join(ctx, userB, r2.RoomID, robotB); err != nil {
		t.Fatal(err)
	}
	w.wantRules(robotB, nil, nil, nil, nil, "")
}

func TestJoinRules(t *testing.T) {
	w := newWorld(t)
	ctx := context.Background()
	r := w.svc.Create(userA, CreateParams{MaxPlayers: 2})
	if _, err := w.svc.Join(ctx, userA, r.RoomID, robotX); !errors.Is(err, ErrRobotOffline) {
		t.Fatalf("offline: %v", err)
	}
	if _, err := w.svc.Join(ctx, userA, r.RoomID, robotB); !errors.Is(err, turrets.ErrNotFound) {
		t.Fatalf("not owned: %v", err)
	}
	if _, err := w.svc.Join(ctx, userA, "5f0c5a1e-0000-4000-8000-000000000000", robotA); !errors.Is(err, ErrRoomNotFound) {
		t.Fatalf("no room: %v", err)
	}
	if _, err := w.svc.Join(ctx, userA, r.RoomID, robotA); err != nil {
		t.Fatal(err)
	}
	if got, err := w.svc.Join(ctx, userA, r.RoomID, robotA); err != nil || len(got.Players) != 1 {
		t.Fatalf("re-join: %v %+v", err, got)
	}
	if _, err := w.svc.Join(ctx, userB, r.RoomID, robotB); err != nil {
		t.Fatal(err)
	}
	if _, err := w.svc.Join(ctx, userC, r.RoomID, robotC); !errors.Is(err, ErrRoomFull) {
		t.Fatalf("full: %v", err)
	}
	r2 := w.svc.Create(userC, CreateParams{})
	if _, err := w.svc.Join(ctx, userA, r2.RoomID, robotA); !errors.Is(err, ErrRobotBusy) {
		t.Fatalf("busy: %v", err)
	}
	if _, err := w.svc.Start(ctx, userC, r2.RoomID); !errors.Is(err, ErrNotEnoughPlayers) {
		t.Fatalf("not enough: %v", err)
	}

	// LOBBY leave removes the player; the freed colour is reused.
	got, err := w.svc.Leave(ctx, userA, r.RoomID)
	if err != nil || len(got.Players) != 1 || got.Players[0].UserID != userB {
		t.Fatalf("leave: %v %+v", err, got)
	}
	got, err = w.svc.Join(ctx, userC, r.RoomID, robotC)
	if err != nil || playerOf(got, userC).Colour != Colours[0] {
		t.Fatalf("colour reuse: %v %+v", err, got)
	}
	// robotA is free again.
	if _, err := w.svc.Join(ctx, userA, r2.RoomID, robotA); err != nil {
		t.Fatal(err)
	}
	if len(w.svc.List()) != 2 {
		t.Fatal("list")
	}
}

func TestTimeUpWinnerAndTie(t *testing.T) {
	w := newWorld(t)
	ctx := context.Background()
	r := w.room(CreateParams{DurationS: 30}, [2]string{userA, robotA}, [2]string{userB, robotB}, [2]string{userC, robotC})
	if _, err := w.svc.Start(ctx, userA, r.RoomID); err != nil {
		t.Fatal(err)
	}
	w.advance(3 * time.Second)
	w.hit(robotA, robotB, 1) // B 2 hp, A score 1
	w.hit(robotC, robotA, 1) // A 2 hp, C score 1
	w.hit(robotC, robotB, 2) // B 1 hp, C score 2
	w.advance(29 * time.Second)
	if w.get(r.RoomID).Phase != "LIVE" {
		t.Fatal("ended early")
	}
	w.advance(time.Second)
	got := w.get(r.RoomID)
	// A: hp 2 score 1; C: hp 3 score 2 → C.
	if got.Phase != "ENDED" || got.WinnerUserID == nil || *got.WinnerUserID != userC {
		t.Fatalf("winner: %+v", got)
	}

	// Tie on hp and score → null winner.
	r = w.room(CreateParams{DurationS: 30})
	for _, j := range [][2]string{{userA, robotA}, {userB, robotB}} {
		if _, err := w.svc.Join(ctx, j[0], r.RoomID, j[1]); err != nil {
			t.Fatal(err)
		}
	}
	if _, err := w.svc.Start(ctx, userA, r.RoomID); err != nil {
		t.Fatal(err)
	}
	w.advance(33 * time.Second)
	if got := w.get(r.RoomID); got.Phase != "ENDED" || got.WinnerUserID != nil {
		t.Fatalf("tie: %+v", got)
	}
	b, _ := json.Marshal(w.get(r.RoomID))
	var m map[string]any
	_ = json.Unmarshal(b, &m)
	if v, ok := m["winner_user_id"]; !ok || v != nil {
		t.Fatalf("winner_user_id must be null: %s", b)
	}
}

func TestForfeit(t *testing.T) {
	w := newWorld(t)
	ctx := context.Background()
	r := w.room(CreateParams{}, [2]string{userA, robotA}, [2]string{userB, robotB}, [2]string{userC, robotC})
	if _, err := w.svc.Start(ctx, userA, r.RoomID); err != nil {
		t.Fatal(err)
	}
	// Forfeit during COUNTDOWN.
	got, err := w.svc.Leave(ctx, userC, r.RoomID)
	if err != nil || playerOf(got, userC).Alive || playerOf(got, userC).HP != 0 || got.Phase != "COUNTDOWN" {
		t.Fatalf("forfeit: %v %+v", err, got)
	}
	w.wantRules(robotC, "COUNTDOWN", 0, 20, no(), "")
	if _, ok := w.svc.MatchController(robotC); ok {
		t.Fatal("forfeited robot still bound")
	}
	w.advance(3 * time.Second)
	if w.get(r.RoomID).Phase != "LIVE" {
		t.Fatal("not live")
	}
	if uid, ok := w.svc.MatchController(robotA); !ok || uid != userA {
		t.Fatal("MatchController")
	}
	// Forfeit in LIVE → one alive → ENDED, B wins.
	got, _ = w.svc.Leave(ctx, userA, r.RoomID)
	if got.Phase != "ENDED" || got.WinnerUserID == nil || *got.WinnerUserID != userB {
		t.Fatalf("after forfeit: %+v", got)
	}
	// Players who already left get their rules cleared at ENDED.
	w.wantRules(robotA, nil, nil, nil, nil, "")
	w.wantRules(robotC, nil, nil, nil, nil, "")
	w.wantRules(robotB, "ENDED", 3, 0, no(), "")
	if _, ok := w.svc.MatchController(robotB); ok {
		t.Fatal("ENDED room still gates")
	}

	// ENDED rooms are forgotten after the retention; B's rules are cleared.
	w.advance(endedRetention)
	if _, err := w.svc.Get(r.RoomID); !errors.Is(err, ErrRoomNotFound) {
		t.Fatalf("not collected: %v", err)
	}
	w.wantRules(robotB, nil, nil, nil, nil, "")
}

func TestFailedWriteIsRetried(t *testing.T) {
	w := newWorld(t)
	ctx := context.Background()
	r := w.room(CreateParams{}, [2]string{userA, robotA}, [2]string{userB, robotB})
	w.pub.fail = true
	if _, err := w.svc.Start(ctx, userA, r.RoomID); err != nil {
		t.Fatal(err) // the match starts; rules are retried
	}
	w.pub.fail = false
	w.advance(time.Millisecond)
	w.wantRules(robotA, "COUNTDOWN", 3, 20, yes(), "MANUAL")
	n := w.published(robotA)
	w.advance(time.Millisecond)
	if w.published(robotA) != n {
		t.Fatal("retried after success")
	}
}

func TestRunConsumesReferee(t *testing.T) {
	w := newWorld(t)
	ref := NewMQTTReferee(zap.NewNop())
	w.svc.ref = ref
	ctx := context.Background()
	r := w.room(CreateParams{}, [2]string{userA, robotA}, [2]string{userB, robotB})
	if _, err := w.svc.Start(ctx, userA, r.RoomID); err != nil {
		t.Fatal(err)
	}
	w.clock = w.clock.Add(3 * time.Second)
	rctx, cancel := context.WithCancel(ctx)
	done := make(chan struct{})
	go func() { w.svc.Run(rctx); close(done) }()
	defer func() { cancel(); <-done }()
	deadline := time.Now().Add(2 * time.Second)
	for w.livePhase(r.RoomID) != "LIVE" && time.Now().Before(deadline) {
		time.Sleep(10 * time.Millisecond)
	}
	ref.Deliver([]byte(`{"v":1,"ts_ms":5,"shooter_robot_id":"` + robotA + `","target_robot_id":"` + robotB + `","shot_seq":1,"extra":true}`))
	ref.Deliver([]byte(`{"v":1,"ts_ms":5}`)) // invalid: dropped
	for time.Now().Before(deadline) {
		if g, _ := w.svc.Get(r.RoomID); playerOf(g, userB).HP == 2 {
			return
		}
		time.Sleep(10 * time.Millisecond)
	}
	t.Fatal("hit not applied through Run")
}

func (w *world) livePhase(id string) string {
	r, _ := w.svc.Get(id)
	return r.Phase
}

func TestParseRefereeHitExamples(t *testing.T) {
	ct := contracttest.Load(t)
	for _, kind := range []string{"valid", "invalid"} {
		files, _ := filepath.Glob(filepath.Join(ct.Dir, "arena", "examples", kind, "referee-hit*.json"))
		if len(files) == 0 {
			t.Fatalf("no %s referee-hit examples", kind)
		}
		for _, f := range files {
			b, _ := os.ReadFile(f)
			_, err := ParseRefereeHit(b)
			if (kind == "valid") != (err == nil) {
				t.Errorf("%s: err = %v", f, err)
			}
			if schemaErr := ct.ValidateSchema("arena/referee-hit.schema.json", b); (kind == "valid") != (schemaErr == nil) {
				t.Errorf("%s: schema says %v", f, schemaErr)
			}
		}
	}
	for _, bad := range []string{
		`{"v":1,"ts_ms":1,"shooter_robot_id":"` + robotA + `","target_robot_id":"` + robotB + `","shot_seq":0}`,
		`{"v":2,"ts_ms":1,"shooter_robot_id":"` + robotA + `","target_robot_id":"` + robotB + `","shot_seq":1}`,
		`{"v":1,"ts_ms":1,"shooter_robot_id":"` + robotA + `","target_robot_id":"` + robotB + `","shot_seq":1,"zone":"LEG"}`,
		`{"v":1,"ts_ms":1,"shooter_robot_id":"` + robotA + `","target_robot_id":"` + robotB + `","shot_seq":1,"confidence":2}`,
		`[]`,
	} {
		if _, err := ParseRefereeHit([]byte(bad)); err == nil {
			t.Errorf("accepted %s", bad)
		}
	}
	h, err := ParseRefereeHit([]byte(`{"v":1,"ts_ms":1,"shooter_robot_id":"` + robotA + `","target_robot_id":"` + robotB + `","shot_seq":4294967295,"zone":"TURRET","confidence":0.5,"x":1}`))
	if err != nil || h.ShotSeq != 4294967295 || h.Zone != "TURRET" || *h.Confidence != 0.5 {
		t.Fatalf("%+v %v", h, err)
	}
}
