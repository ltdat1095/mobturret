package game

import (
	"context"
	"encoding/json"
	"sync"
	"testing"
	"time"
)

type fakeMatchPub struct {
	mu   sync.Mutex
	msgs []map[string]any
	raw  [][]byte
}

func (f *fakeMatchPub) PublishMatch(_ context.Context, body []byte) error {
	f.mu.Lock()
	defer f.mu.Unlock()
	var m map[string]any
	_ = json.Unmarshal(body, &m)
	f.msgs = append(f.msgs, m)
	f.raw = append(f.raw, append([]byte(nil), body...))
	return nil
}

func (f *fakeMatchPub) count() int {
	f.mu.Lock()
	defer f.mu.Unlock()
	return len(f.msgs)
}

func (f *fakeMatchPub) last() map[string]any {
	f.mu.Lock()
	defer f.mu.Unlock()
	return f.msgs[len(f.msgs)-1]
}

func playersByRobot(m map[string]any) map[string]map[string]any {
	out := map[string]map[string]any{}
	for _, p := range m["players"].([]any) {
		pm := p.(map[string]any)
		out[pm["robot_id"].(string)] = pm
	}
	return out
}

func TestMatchStatePublished(t *testing.T) {
	w := newWorld(t)
	ctx := context.Background()
	mp := &fakeMatchPub{}
	w.svc.SetMatchPublisher(mp)

	// Idle: one retained "nothing running", then quiet.
	w.svc.Tick(ctx)
	w.svc.Tick(ctx)
	if mp.count() != 1 || mp.last()["room_id"] != nil || len(mp.last()["players"].([]any)) != 0 {
		t.Fatalf("idle: %d %v", mp.count(), mp.last())
	}
	w.advance(5 * time.Second)
	w.svc.Tick(ctx)
	if mp.count() != 1 {
		t.Fatal("idle state is not refreshed")
	}

	r := w.room(CreateParams{}, [2]string{userA, robotA}, [2]string{userB, robotB})
	if _, err := w.svc.Start(ctx, userA, r.RoomID); err != nil {
		t.Fatal(err)
	}
	w.svc.Tick(ctx)
	m := mp.last()
	if m["room_id"] != r.RoomID || m["phase"] != "COUNTDOWN" {
		t.Fatalf("countdown: %v", m)
	}
	ps := playersByRobot(m)
	if ps[robotA]["hp"] != float64(3) || ps[robotA]["hp_max"] != float64(3) || ps[robotA]["name"] != "aaaaaaaa" ||
		ps[robotA]["colour"] != Colours[0] || ps[robotB]["alive"] != true {
		t.Fatalf("players: %v", ps)
	}

	w.advance(3 * time.Second)
	w.svc.Tick(ctx) // → LIVE
	n := mp.count()
	w.hit(robotA, robotB, 1)
	w.svc.Tick(ctx)
	if mp.count() != n+1 {
		t.Fatal("hit not published on the next tick")
	}
	ps = playersByRobot(mp.last())
	if mp.last()["phase"] != "LIVE" || ps[robotB]["hp"] != float64(2) || ps[robotA]["score"] != float64(1) {
		t.Fatalf("after hit: %v", mp.last())
	}
	if _, ok := mp.last()["ends_at_ms"]; !ok {
		t.Fatal("ends_at_ms missing")
	}

	// Unchanged while LIVE: refreshed once per second, not every tick.
	n = mp.count()
	w.advance(300 * time.Millisecond)
	w.svc.Tick(ctx)
	if mp.count() != n {
		t.Fatal("published without change within a second")
	}
	w.advance(800 * time.Millisecond)
	w.svc.Tick(ctx)
	if mp.count() != n+1 {
		t.Fatal("no 1 Hz refresh while LIVE")
	}

	// Ends → ENDED shown for a while, then idle.
	w.hit(robotA, robotB, 2)
	w.hit(robotA, robotB, 3)
	w.svc.Tick(ctx)
	if mp.last()["phase"] != "ENDED" {
		t.Fatalf("ended: %v", mp.last())
	}
	w.advance(matchEndedVisible + time.Second)
	w.svc.Tick(ctx)
	if mp.last()["room_id"] != nil {
		t.Fatalf("not idle after the ended window: %v", mp.last())
	}

	for i, b := range mp.raw {
		if err := w.ct.ValidateSchema("arena/match-state.schema.json", b); err != nil {
			t.Fatalf("message %d invalid: %v\n%s", i, err, b)
		}
	}
}

func TestPlayerReconnectedRearms(t *testing.T) {
	w := newWorld(t)
	ctx := context.Background()
	r := w.room(CreateParams{}, [2]string{userA, robotA}, [2]string{userB, robotB})
	if _, err := w.svc.Start(ctx, userA, r.RoomID); err != nil {
		t.Fatal(err)
	}
	w.advance(3 * time.Second)
	w.svc.Tick(ctx) // LIVE

	// Outside a match / someone else / wrong robot: nothing written.
	before := w.published(robotC)
	w.svc.PlayerReconnected(ctx, robotC, userC)
	if w.published(robotC) != before {
		t.Fatal("wrote for a robot outside a match")
	}
	before = w.published(robotA)
	w.svc.PlayerReconnected(ctx, robotA, userB)
	if w.published(robotA) != before {
		t.Fatal("wrote for another user")
	}

	// The player comes back: MANUAL + armed with the LIVE rules.
	w.svc.PlayerReconnected(ctx, robotA, userA)
	if w.published(robotA) != before+1 {
		t.Fatal("no re-arm write")
	}
	w.wantRules(robotA, "LIVE", 3, 20, yes(), "MANUAL")

	// An eliminated player is not re-armed.
	w.hit(robotA, robotB, 1)
	w.hit(robotA, robotB, 2)
	w.hit(robotA, robotB, 3)
	before = w.published(robotB)
	w.svc.PlayerReconnected(ctx, robotB, userB)
	if w.published(robotB) != before {
		t.Fatal("re-armed an eliminated player")
	}
}
