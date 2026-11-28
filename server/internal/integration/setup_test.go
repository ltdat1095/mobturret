// Package integration runs the server against real DynamoDB Local and
// Mosquitto (docker compose up -d dynamodb mosquitto). Enable with
// MT_INTEGRATION=1; it reads server/.env (go run ./cmd/devinit) and uses
// throw-away table names.
package integration

import (
	"bytes"
	"context"
	"encoding/json"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"net/url"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/eclipse/paho.golang/paho"
	"github.com/google/uuid"
	"go.uber.org/zap"
	"go.uber.org/zap/zaptest"

	"mobturret/server/internal/auth"
	"mobturret/server/internal/config"
	"mobturret/server/internal/contracttest"
	"mobturret/server/internal/db"
	"mobturret/server/internal/handlers"
	"mobturret/server/internal/lease"
	"mobturret/server/internal/mosquitto"
	"mobturret/server/internal/mqtt"
	"mobturret/server/internal/rtc"
	"mobturret/server/internal/turrets"
	appwire "mobturret/server/internal/wire"
)

type env struct {
	t    *testing.T
	cfg  config.Config
	repo *db.Dynamo
	svc  *turrets.Service
	mq   *mqtt.Client
	srv  *httptest.Server
	ct   *contracttest.Contracts
	log  *zap.Logger
}

func setup(t *testing.T) *env {
	t.Helper()
	if os.Getenv("MT_INTEGRATION") == "" {
		t.Skip("set MT_INTEGRATION=1 (needs docker compose up -d dynamodb mosquitto)")
	}
	ct := contracttest.Load(t) // before Chdir: finds ../contracts from here too
	t.Chdir(serverRoot(t))
	cfg, err := config.Load(".env")
	if err != nil {
		t.Fatal(err)
	}
	sfx := uuid.NewString()[:8]
	cfg.UsersTable, cfg.TurretsTable = "it-"+sfx+"-Users", "it-"+sfx+"-Turrets"
	cfg.MQTTClientID = "it-server-" + sfx
	log := zaptest.NewLogger(t, zaptest.Level(zap.WarnLevel))
	ctx, cancel := context.WithCancel(context.Background())
	t.Cleanup(cancel)

	client, err := db.NewClient(ctx, cfg.AWSRegion, cfg.DynamoDBEndpoint)
	if err != nil {
		t.Fatal(err)
	}
	repo := db.NewDynamo(client, cfg.UsersTable, cfg.TurretsTable)
	if err := repo.EnsureTables(ctx, 5*time.Second); err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { _ = repo.DeleteTables(context.Background()) })

	key, err := auth.LoadPrivateKey(cfg.JWTPrivateKeyFile)
	if err != nil {
		t.Fatal(err)
	}
	tokens := auth.NewTokens(key, cfg.JWTIssuer, cfg.JWTTTL)

	mq := appwire.ProvideMQTTClient(cfg, log)
	svc := turrets.NewService(repo, mq, log)
	if err := mq.Start(ctx, svc.Ingest); err != nil {
		t.Fatal(err)
	}
	t.Cleanup(mq.Close)

	leases := lease.NewIssuer(key, cfg.RTCLeaseIssuer, cfg.RTCLeaseTTL)
	rtcSvc := rtc.New(svc, leases, mq, log)
	srv := httptest.NewServer(appwire.NewEngine(cfg, log, handlers.New(repo, tokens, svc, rtcSvc, nil)))
	t.Cleanup(srv.Close)
	return &env{t: t, cfg: cfg, repo: repo, svc: svc, mq: mq, srv: srv, ct: ct, log: log}
}

func serverRoot(t *testing.T) string {
	wd, _ := os.Getwd()
	for d := wd; filepath.Dir(d) != d; d = filepath.Dir(d) {
		if _, err := os.Stat(filepath.Join(d, "go.mod")); err == nil {
			return d
		}
	}
	t.Fatal("go.mod not found")
	return ""
}

// call performs a request and validates the response against the OpenAPI
// contract for `method tmpl`.
func (e *env) call(method, path, tmpl, token string, body any) (int, []byte, http.Header) {
	e.t.Helper()
	var rd io.Reader
	switch b := body.(type) {
	case nil:
	case string:
		rd = strings.NewReader(b)
	default:
		j, _ := json.Marshal(b)
		rd = bytes.NewReader(j)
	}
	req, _ := http.NewRequest(method, e.srv.URL+path, rd)
	if rd != nil {
		req.Header.Set("Content-Type", "application/json")
	}
	if token != "" {
		req.Header.Set("Authorization", "Bearer "+token)
	}
	resp, err := http.DefaultClient.Do(req)
	if err != nil {
		e.t.Fatal(err)
	}
	defer resp.Body.Close()
	out, _ := io.ReadAll(resp.Body)
	e.ct.RequireResponse(e.t, method, tmpl, resp.StatusCode, out)
	return resp.StatusCode, out, resp.Header
}

func (e *env) expect(want int, method, path, tmpl, token string, body any) []byte {
	e.t.Helper()
	got, out, _ := e.call(method, path, tmpl, token, body)
	if got != want {
		e.t.Fatalf("%s %s: status %d, want %d: %s", method, path, got, want, out)
	}
	return out
}

func errCode(b []byte) string {
	var v struct{ Error struct{ Code string } }
	_ = json.Unmarshal(b, &v)
	return v.Error.Code
}

// user signs up + logs in a fresh user and returns its token.
func (e *env) user() string {
	e.t.Helper()
	email := "u-" + uuid.NewString()[:8] + "@example.com"
	cred := map[string]string{"email": email, "password": "correct horse"}
	e.expect(201, "POST", "/auth/signup", "/auth/signup", "", cred)
	var tok struct{ Token string }
	_ = json.Unmarshal(e.expect(200, "POST", "/auth/login", "/auth/login", "", cred), &tok)
	return tok.Token
}

type robotCreds struct{ id, claim, password string }

// provision runs the same steps as cmd/provision (DB + retained desired +
// Mosquitto password file + broker reload).
func (e *env) provision() robotCreds {
	e.t.Helper()
	ctx := context.Background()
	p, err := e.svc.Provision(ctx, "")
	if err != nil {
		e.t.Fatal(err)
	}
	pw := "pw-" + uuid.NewString()
	if err := mosquitto.SetPassword(e.cfg.MosquittoPasswdFile, p.RobotID, pw); err != nil {
		e.t.Fatal(err)
	}
	if err := mosquitto.Reload(ctx, e.cfg.MosquittoReloadCmd); err != nil {
		e.t.Fatal(err)
	}
	e.t.Cleanup(func() { // leave no retained messages or credentials behind
		if c, err := e.connect(e.cfg.MQTTUsername, e.cfg.MQTTPassword, nil); err == nil {
			for _, sub := range []string{"state/desired", "state/reported", "status"} {
				_ = c.tryPublish("turret/"+p.RobotID+"/"+sub, 1, true, "")
			}
		}
		_ = mosquitto.RemoveUser(e.cfg.MosquittoPasswdFile, p.RobotID)
		_ = mosquitto.Reload(context.Background(), e.cfg.MosquittoReloadCmd)
	})
	return robotCreds{id: p.RobotID, claim: p.ClaimCode, password: pw}
}

func (e *env) claim(token string, r robotCreds) {
	e.t.Helper()
	e.expect(200, "POST", "/turrets/claim", "/turrets/claim", token,
		map[string]string{"robot_id": r.id, "claim_code": r.claim})
}

// fakeRobot is a bare MQTT v5 client so the test can drop the TCP
// connection without DISCONNECT (exercises the LWT).
type fakeRobot struct {
	c    *paho.Client
	conn net.Conn
	msgs chan *paho.Publish
}

func (e *env) connect(username, password string, will *paho.WillMessage) (*fakeRobot, error) {
	u, err := url.Parse(e.cfg.MQTTBrokerURL)
	if err != nil {
		return nil, err
	}
	conn, err := net.DialTimeout("tcp", u.Host, 5*time.Second)
	if err != nil {
		return nil, err
	}
	r := &fakeRobot{conn: conn, msgs: make(chan *paho.Publish, 64)}
	r.c = paho.NewClient(paho.ClientConfig{
		Conn: conn,
		OnPublishReceived: []func(paho.PublishReceived) (bool, error){
			func(pr paho.PublishReceived) (bool, error) { r.msgs <- pr.Packet; return true, nil },
		},
	})
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	ca, err := r.c.Connect(ctx, &paho.Connect{
		ClientID: "it-" + uuid.NewString()[:8], KeepAlive: 30, CleanStart: true,
		Username: username, UsernameFlag: true, Password: []byte(password), PasswordFlag: true,
		WillMessage: will,
	})
	if err != nil {
		conn.Close()
		if ca != nil {
			return nil, fmt.Errorf("connack 0x%02x: %w", ca.ReasonCode, err)
		}
		return nil, err
	}
	e.t.Cleanup(func() { conn.Close() })
	return r, nil
}

func (r *fakeRobot) subscribe(t *testing.T, topic string) {
	t.Helper()
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	sa, err := r.c.Subscribe(ctx, &paho.Subscribe{Subscriptions: []paho.SubscribeOptions{{Topic: topic, QoS: 1}}})
	if err != nil {
		t.Fatal(err)
	}
	if sa.Reasons[0] >= 0x80 {
		t.Fatalf("subscribe %s refused: 0x%02x", topic, sa.Reasons[0])
	}
}

func (r *fakeRobot) publish(t *testing.T, topic string, qos byte, retain bool, body string) {
	t.Helper()
	if err := r.tryPublish(topic, qos, retain, body); err != nil {
		t.Fatalf("publish %s: %v", topic, err)
	}
}

// tryPublish returns the broker's refusal (PUBACK reason >= 0x80) as an error.
func (r *fakeRobot) tryPublish(topic string, qos byte, retain bool, body string) error {
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	_, err := r.c.Publish(ctx, &paho.Publish{Topic: topic, QoS: qos, Retain: retain, Payload: []byte(body)})
	return err
}

// next waits for a message matching pred.
func (r *fakeRobot) next(t *testing.T, timeout time.Duration, pred func(*paho.Publish) bool) *paho.Publish {
	t.Helper()
	deadline := time.After(timeout)
	for {
		select {
		case m := <-r.msgs:
			if pred(m) {
				return m
			}
		case <-deadline:
			t.Fatalf("no matching MQTT message within %v", timeout)
			return nil
		}
	}
}

// eventually polls cond until it returns true.
func eventually(t *testing.T, timeout time.Duration, what string, cond func() bool) {
	t.Helper()
	deadline := time.Now().Add(timeout)
	for !cond() {
		if time.Now().After(deadline) {
			t.Fatalf("timed out waiting for %s", what)
		}
		time.Sleep(50 * time.Millisecond)
	}
}
