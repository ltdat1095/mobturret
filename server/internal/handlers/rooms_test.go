package handlers_test

import (
	"context"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"encoding/json"
	"io"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"time"

	"github.com/gin-gonic/gin"
	"go.uber.org/zap"

	"mobturret/server/internal/auth"
	"mobturret/server/internal/contracttest"
	"mobturret/server/internal/db"
	"mobturret/server/internal/db/memdb"
	"mobturret/server/internal/game"
	"mobturret/server/internal/handlers"
	"mobturret/server/internal/lease"
	mw "mobturret/server/internal/middleware"
	"mobturret/server/internal/payload"
	"mobturret/server/internal/rtc"
	"mobturret/server/internal/turrets"
)

const (
	userA  = "aaaaaaaa-0000-4000-8000-000000000001"
	userB  = "bbbbbbbb-0000-4000-8000-000000000002"
	robotA = "0a0a0a0a-0000-4000-8000-00000000000a"
	robotB = "0b0b0b0b-0000-4000-8000-00000000000b"
	userC  = "cccccccc-0000-4000-8000-000000000003"
	robotC = "0c0c0c0c-0000-4000-8000-00000000000c"
	robotO = "0e0e0e0e-0000-4000-8000-00000000000e" // userA, OFFLINE
)

type nopPub struct{}

func (nopPub) PublishDesired(context.Context, string, payload.Desired) error { return nil }
func (nopPub) PublishSignal(context.Context, string, []byte) error           { return nil }

type api struct {
	t   *testing.T
	srv *httptest.Server
	ct  *contracttest.Contracts
	tok map[string]string
}

func newAPI(t *testing.T) *api {
	t.Helper()
	repo := memdb.New()
	ctx := context.Background()
	for _, r := range []struct{ id, owner, status string }{
		{robotA, userA, payload.StatusOnline},
		{robotB, userB, payload.StatusOnline},
		{robotC, userC, payload.StatusOnline},
		{robotO, userA, payload.StatusOffline},
	} {
		if err := repo.CreateTurret(ctx, db.Turret{RobotID: r.id, OwnerID: r.owner, Status: r.status,
			Desired: payload.Desired{V: 1, Version: 1, Mode: payload.ModeSafe}}); err != nil {
			t.Fatal(err)
		}
	}
	_ = repo.CreateUser(ctx, db.User{UserID: userA, Email: "a@example.com"})
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	tokens := auth.NewTokens(key, "test", time.Hour)
	ts := turrets.NewService(repo, nopPub{}, zap.NewNop())
	rs := rtc.New(ts, lease.NewIssuer(key, "cloud", 8*time.Second), nopPub{}, zap.NewNop())
	gs := game.New(ts, repo, nil, zap.NewNop())
	rs.SetMatchGate(gs)

	gin.SetMode(gin.TestMode)
	r := gin.New()
	r.Use(mw.RequestID(zap.NewNop()))
	handlers.New(repo, tokens, ts, rs, gs).Register(r)
	srv := httptest.NewServer(r)
	t.Cleanup(srv.Close)
	a := &api{t: t, srv: srv, ct: contracttest.Load(t), tok: map[string]string{}}
	for _, u := range []string{userA, userB, userC} {
		if a.tok[u], err = tokens.Issue(u); err != nil {
			t.Fatal(err)
		}
	}
	return a
}

// call performs a request, validates the response against openapi.yaml and
// checks the status.
func (a *api) call(want int, user, method, path, tmpl, body string) map[string]any {
	a.t.Helper()
	var rd io.Reader
	if body != "" {
		rd = strings.NewReader(body)
	}
	req, _ := http.NewRequest(method, a.srv.URL+path, rd)
	if user != "" {
		req.Header.Set("Authorization", "Bearer "+a.tok[user])
	}
	resp, err := http.DefaultClient.Do(req)
	if err != nil {
		a.t.Fatal(err)
	}
	defer resp.Body.Close()
	b, _ := io.ReadAll(resp.Body)
	a.ct.RequireResponse(a.t, method, tmpl, resp.StatusCode, b)
	if resp.StatusCode != want {
		a.t.Fatalf("%s %s: %d, want %d: %s", method, path, resp.StatusCode, want, b)
	}
	var m map[string]any
	_ = json.Unmarshal(b, &m)
	return m
}

func code(m map[string]any) string {
	e, _ := m["error"].(map[string]any)
	s, _ := e["code"].(string)
	return s
}

func TestRoomsContract(t *testing.T) {
	a := newAPI(t)
	a.call(401, "", "GET", "/rooms", "/rooms", "")
	if got := a.call(200, userA, "GET", "/rooms", "/rooms", ""); len(got["items"].([]any)) != 0 {
		t.Fatalf("items: %v", got)
	}
	for _, bad := range []string{`{"max_players":5}`, `{"hp_start":0}`, `{"name":""}`, `{"duration_s":10}`, `{"x":1}`, `{"name":null}`} {
		if m := a.call(400, userA, "POST", "/rooms", "/rooms", bad); code(m) != "VALIDATION_FAILED" {
			t.Fatalf("%s: %v", bad, m)
		}
	}
	room := a.call(201, userA, "POST", "/rooms", "/rooms", `{"name":"Pit","max_players":2,"hp_start":2,"duration_s":60}`)
	id := room["room_id"].(string)
	base := "/rooms/" + id
	a.call(404, userA, "GET", "/rooms/nope", "/rooms/{room_id}", "")
	a.call(404, userA, "GET", "/rooms/5f0c5a1e-0000-4000-8000-000000000000", "/rooms/{room_id}", "")
	a.call(200, userB, "GET", base, "/rooms/{room_id}", "")

	a.call(400, userA, "POST", base+"/join", "/rooms/{room_id}/join", `{}`)
	a.call(404, userA, "POST", base+"/join", "/rooms/{room_id}/join", `{"robot_id":"`+robotB+`"}`)
	if m := a.call(409, userA, "POST", base+"/join", "/rooms/{room_id}/join", `{"robot_id":"`+robotO+`"}`); code(m) != "ROBOT_OFFLINE" {
		t.Fatal(m)
	}
	a.call(200, userA, "POST", base+"/join", "/rooms/{room_id}/join", `{"robot_id":"`+robotA+`"}`)
	if m := a.call(409, userA, "POST", base+"/start", "/rooms/{room_id}/start", ""); code(m) != "NOT_ENOUGH_PLAYERS" {
		t.Fatal(m)
	}
	other := a.call(201, userB, "POST", "/rooms", "/rooms", `{}`)["room_id"].(string)
	if m := a.call(409, userA, "POST", "/rooms/"+other+"/join", "/rooms/{room_id}/join", `{"robot_id":"`+robotA+`"}`); code(m) != "ROBOT_BUSY" {
		t.Fatal(m)
	}
	a.call(200, userB, "POST", base+"/join", "/rooms/{room_id}/join", `{"robot_id":"`+robotB+`"}`)
	if m := a.call(409, userB, "POST", base+"/start", "/rooms/{room_id}/start", ""); code(m) != "NOT_HOST" {
		t.Fatal(m)
	}
	started := a.call(200, userA, "POST", base+"/start", "/rooms/{room_id}/start", "")
	if started["phase"] != "COUNTDOWN" || started["starts_at_ms"] == nil {
		t.Fatalf("start: %v", started)
	}
	if m := a.call(409, userA, "POST", base+"/join", "/rooms/{room_id}/join", `{"robot_id":"`+robotA+`"}`); code(m) != "ROOM_NOT_JOINABLE" {
		t.Fatal(m)
	}
	// rtc-session: the robot's own player still gets it during the match.
	a.call(200, userA, "POST", "/turrets/"+robotA+"/rtc-session", "/turrets/{robot_id}/rtc-session", "")

	left := a.call(200, userA, "POST", base+"/leave", "/rooms/{room_id}/leave", "")
	if left["phase"] != "COUNTDOWN" {
		t.Fatalf("leave: %v", left)
	}
	a.call(404, userA, "POST", "/rooms/5f0c5a1e-0000-4000-8000-000000000000/leave", "/rooms/{room_id}/leave", "")
	list := a.call(200, userB, "GET", "/rooms", "/rooms", "")
	if len(list["items"].([]any)) != 2 {
		t.Fatalf("list: %v", list)
	}
}

func TestRoomsFull(t *testing.T) {
	a := newAPI(t)
	id := a.call(201, userA, "POST", "/rooms", "/rooms", `{"max_players":2}`)["room_id"].(string)
	base := "/rooms/" + id
	a.call(200, userA, "POST", base+"/join", "/rooms/{room_id}/join", `{"robot_id":"`+robotA+`"}`)
	a.call(200, userB, "POST", base+"/join", "/rooms/{room_id}/join", `{"robot_id":"`+robotB+`"}`)
	if m := a.call(409, userC, "POST", base+"/join", "/rooms/{room_id}/join", `{"robot_id":"`+robotC+`"}`); code(m) != "ROOM_FULL" {
		t.Fatal(m)
	}
	got := a.call(200, userA, "POST", base+"/leave", "/rooms/{room_id}/leave", "")
	if len(got["players"].([]any)) != 1 {
		t.Fatalf("LOBBY leave: %v", got)
	}
	a.call(200, userC, "POST", base+"/join", "/rooms/{room_id}/join", `{"robot_id":"`+robotC+`"}`)
}
