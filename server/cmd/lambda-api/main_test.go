package main

import (
	"context"
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/aws/aws-lambda-go/events"
	"go.uber.org/zap"

	"mobturret/server/internal/auth"
	"mobturret/server/internal/config"
	"mobturret/server/internal/contracttest"
	"mobturret/server/internal/db/memdb"
	"mobturret/server/internal/handlers"
	"mobturret/server/internal/lease"
	"mobturret/server/internal/payload"
	"mobturret/server/internal/rtc"
	"mobturret/server/internal/turrets"
	appwire "mobturret/server/internal/wire"
)

type fakePub struct{ got []payload.Desired }

func (p *fakePub) PublishSignal(_ context.Context, _ string, _ []byte) error { return nil }

func (p *fakePub) PublishDesired(_ context.Context, _ string, d payload.Desired) error {
	p.got = append(p.got, d)
	return nil
}

// event loads a recorded API Gateway HTTP API (payload 2.0) event and fills
// its {{PLACEHOLDERS}}.
func event(t *testing.T, name string, vars map[string]string) events.APIGatewayV2HTTPRequest {
	t.Helper()
	b, err := os.ReadFile(filepath.Join("testdata", name))
	if err != nil {
		t.Fatal(err)
	}
	s := string(b)
	for k, v := range vars {
		s = strings.ReplaceAll(s, "{{"+k+"}}", v)
	}
	var ev events.APIGatewayV2HTTPRequest
	if err := json.Unmarshal([]byte(s), &ev); err != nil {
		t.Fatal(err)
	}
	return ev
}

func TestRecordedEvents(t *testing.T) {
	ct := contracttest.Load(t)
	pemBytes, err := auth.GenerateKeyPEM()
	if err != nil {
		t.Fatal(err)
	}
	key, _ := auth.ParsePrivateKey(pemBytes)
	tokens := auth.NewTokens(key, "test", time.Hour)
	repo := memdb.New()
	pub := &fakePub{}
	svc := turrets.NewService(repo, pub, zap.NewNop())
	cfg := config.Config{CORSAllowOrigins: []string{"http://localhost:5173"}}
	leases := lease.NewIssuer(key, "test", 8*time.Second)
	rtcSvc := rtc.New(svc, leases, pub, zap.NewNop())
	h := handler(appwire.NewEngine(cfg, zap.NewNop(), handlers.New(repo, tokens, svc, rtcSvc, nil)))
	ctx := context.Background()

	call := func(ev events.APIGatewayV2HTTPRequest, want int, tmpl string) events.APIGatewayV2HTTPResponse {
		t.Helper()
		resp, err := h(ctx, ev)
		if err != nil {
			t.Fatal(err)
		}
		if resp.StatusCode != want {
			t.Fatalf("%s %s: status %d, want %d: %s", ev.RequestContext.HTTP.Method, ev.RawPath, resp.StatusCode, want, resp.Body)
		}
		if tmpl != "" {
			ct.RequireResponse(t, ev.RequestContext.HTTP.Method, tmpl, resp.StatusCode, []byte(resp.Body))
		}
		return resp
	}

	resp := call(event(t, "get-healthz.json", nil), 200, "/healthz")
	if resp.Headers["X-Request-Id"] == "" {
		t.Errorf("no X-Request-ID header: %v", resp.Headers)
	}

	call(event(t, "post-signup.json", nil), 201, "/auth/signup")
	resp = call(event(t, "post-login.json", nil), 200, "/auth/login") // base64 body
	var login struct{ Token string }
	if err := json.Unmarshal([]byte(resp.Body), &login); err != nil || login.Token == "" {
		t.Fatalf("login body %s", resp.Body)
	}
	userID, err := tokens.Verify(login.Token)
	if err != nil {
		t.Fatal(err)
	}

	p, err := svc.Provision(ctx, "")
	if err != nil {
		t.Fatal(err)
	}
	if _, err := svc.Claim(ctx, userID, p.RobotID, p.ClaimCode); err != nil {
		t.Fatal(err)
	}
	vars := map[string]string{"ROBOT_ID": p.RobotID, "TOKEN": login.Token}

	// Preflight reaches the Lambda through $default and is answered by Gin.
	resp = call(event(t, "options-preflight.json", vars), 204, "")
	if resp.Headers["Access-Control-Allow-Origin"] != "http://localhost:5173" ||
		!strings.Contains(resp.Headers["Access-Control-Allow-Methods"], "PATCH") {
		t.Fatalf("preflight headers %v", resp.Headers)
	}

	resp = call(event(t, "patch-desired.json", vars), 202, "/turrets/{robot_id}/desired")
	if resp.Headers["Access-Control-Allow-Origin"] != "http://localhost:5173" {
		t.Errorf("no CORS header on PATCH: %v", resp.Headers)
	}
	last := pub.got[len(pub.got)-1]
	if last.Version != 2 || last.Mode != payload.ModeAuto || !last.Armed {
		t.Fatalf("published %+v", last)
	}
	body, _ := json.Marshal(last)
	ct.RequireMQTT(t, "state-desired.schema.json", body)

	// No token: 401 through the same path.
	delete(vars, "TOKEN")
	ev := event(t, "patch-desired.json", vars)
	delete(ev.Headers, "authorization")
	call(ev, 401, "/turrets/{robot_id}/desired")
}
