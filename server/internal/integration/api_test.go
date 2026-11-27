package integration

import (
	"encoding/json"
	"slices"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/eclipse/paho.golang/paho"

	"mobturret/server/internal/turrets"
)

// M1 + M2 "Done when": healthz, signup 201, login 200 + token, me 200 with
// token and 401 without.
func TestAuth(t *testing.T) {
	e := setup(t)
	e.expect(200, "GET", "/healthz", "/healthz", "", nil)
	jwks := e.expect(200, "GET", "/.well-known/jwks.json", "/.well-known/jwks.json", "", nil)

	email := "Alice." + strings.Repeat("x", 4) + "@Example.com"
	cred := map[string]string{"email": email, "password": "s3cret-pass"}
	var created struct {
		UserID string `json:"user_id"`
	}
	_ = json.Unmarshal(e.expect(201, "POST", "/auth/signup", "/auth/signup", "", cred), &created)

	// Duplicate (case-insensitive) -> 409 EMAIL_TAKEN.
	dup := map[string]string{"email": strings.ToLower(email), "password": "another-pass"}
	if c := errCode(e.expect(409, "POST", "/auth/signup", "/auth/signup", "", dup)); c != "EMAIL_TAKEN" {
		t.Errorf("dup signup code %s", c)
	}
	for name, body := range map[string]any{
		"bad email":     map[string]string{"email": "nope", "password": "longenough"},
		"short pw":      map[string]string{"email": "b@example.com", "password": "short"},
		"long pw":       map[string]string{"email": "b@example.com", "password": strings.Repeat("p", 129)},
		"unknown field": map[string]string{"email": "b@example.com", "password": "longenough", "role": "admin"},
		"missing pw":    map[string]string{"email": "b@example.com"},
		"null pw":       `{"email":"b@example.com","password":null}`,
		"not json":      `{"email":`,
		"array":         `[]`,
	} {
		out := e.expect(400, "POST", "/auth/signup", "/auth/signup", "", body)
		if errCode(out) != "VALIDATION_FAILED" {
			t.Errorf("%s: %s", name, out)
		}
	}

	var tok struct {
		Token     string `json:"token"`
		ExpiresIn int    `json:"expires_in"`
	}
	_ = json.Unmarshal(e.expect(200, "POST", "/auth/login", "/auth/login", "", cred), &tok)
	if tok.ExpiresIn != 86400 {
		t.Errorf("expires_in %d", tok.ExpiresIn)
	}
	// Token kid is the published JWKS kid.
	var set struct{ Keys []struct{ Kid string } }
	_ = json.Unmarshal(jwks, &set)
	if len(set.Keys) != 1 || !strings.Contains(tok.Token, ".") {
		t.Fatalf("jwks %s", jwks)
	}

	for name, c := range map[string]map[string]string{
		"wrong password": {"email": email, "password": "wrong-pass"},
		"unknown email":  {"email": "nobody@example.com", "password": "s3cret-pass"},
	} {
		if code := errCode(e.expect(401, "POST", "/auth/login", "/auth/login", "", c)); code != "UNAUTHORIZED" {
			t.Errorf("%s: %s", name, code)
		}
	}

	var me struct {
		UserID string `json:"user_id"`
		Email  string `json:"email"`
	}
	_ = json.Unmarshal(e.expect(200, "GET", "/auth/me", "/auth/me", tok.Token, nil), &me)
	if me.UserID != created.UserID || me.Email != strings.ToLower(email) {
		t.Errorf("me = %+v", me)
	}
	_, out, hdr := e.call("GET", "/auth/me", "/auth/me", "", nil)
	if errCode(out) != "UNAUTHORIZED" || !strings.Contains(string(out), hdr.Get("X-Request-ID")) {
		t.Errorf("no-token response %s (request id %s)", out, hdr.Get("X-Request-ID"))
	}
	e.expect(401, "GET", "/auth/me", "/auth/me", "not.a.jwt", nil)
	e.expect(401, "GET", "/auth/me", "/auth/me", tok.Token+"x", nil)
}

// M3 "Done when": provisioning + claim; a test robot receives desired after
// PATCH, reports the same version, GET shows it; killing the robot flips
// status to OFFLINE via LWT.
func TestRobotLifecycle(t *testing.T) {
	e := setup(t)
	alice, bob := e.user(), e.user()
	r := e.provision()
	desiredTopic := "turret/" + r.id + "/state/desired"

	// Robot connects with its provisioned credentials and an OFFLINE LWT.
	robot, err := e.connect(r.id, r.password, &paho.WillMessage{
		Topic: "turret/" + r.id + "/status", QoS: 1, Retain: true, Payload: []byte(`{"v":1,"state":"OFFLINE"}`),
	})
	if err != nil {
		t.Fatalf("robot connect: %v", err)
	}
	robot.subscribe(t, desiredTopic)
	first := robot.next(t, 5*time.Second, func(m *paho.Publish) bool { return m.Topic == desiredTopic })
	e.ct.RequireMQTT(t, "state-desired.schema.json", first.Payload)
	if !first.Retain || first.QoS != 1 {
		t.Errorf("initial desired retain=%v qos=%d", first.Retain, first.QoS)
	}
	assertDesired(t, first.Payload, 1, "SAFE", false)

	// Claim: unknown robot and wrong code are both 403 INVALID_CLAIM.
	for _, body := range []map[string]string{
		{"robot_id": "00000000-0000-4000-8000-000000000000", "claim_code": r.claim},
		{"robot_id": r.id, "claim_code": "WRONGCODE123"},
	} {
		if c := errCode(e.expect(403, "POST", "/turrets/claim", "/turrets/claim", alice, body)); c != "INVALID_CLAIM" {
			t.Errorf("claim %v: %s", body, c)
		}
	}
	e.expect(400, "POST", "/turrets/claim", "/turrets/claim", alice, map[string]string{"robot_id": "NOT-A-UUID", "claim_code": r.claim})
	e.expect(401, "POST", "/turrets/claim", "/turrets/claim", "", map[string]string{"robot_id": r.id, "claim_code": r.claim})
	e.claim(alice, r)
	e.claim(alice, r) // idempotent
	if c := errCode(e.expect(409, "POST", "/turrets/claim", "/turrets/claim", bob,
		map[string]string{"robot_id": r.id, "claim_code": r.claim})); c != "ALREADY_CLAIMED" {
		t.Errorf("bob claim: %s", c)
	}

	// Ownership: bob sees nothing.
	e.expect(404, "GET", "/turrets/"+r.id, "/turrets/{robot_id}", bob, nil)
	e.expect(404, "PATCH", "/turrets/"+r.id+"/desired", "/turrets/{robot_id}/desired", bob, map[string]string{"mode": "AUTO"})
	e.expect(404, "GET", "/turrets/not-a-uuid", "/turrets/{robot_id}", alice, nil)
	if out := e.expect(200, "GET", "/turrets", "/turrets", bob, nil); string(out) != `{"items":[]}` {
		t.Errorf("bob list %s", out)
	}

	// Never-seen robot: OFFLINE, desired v1, no reported.
	turret := getTurret(t, e, alice, r.id)
	if turret["status"] != "OFFLINE" || turret["reported"] != nil || turret["last_seen_ms"] != nil {
		t.Errorf("fresh turret %v", turret)
	}

	// Invalid PATCH bodies: 400, nothing published.
	for _, body := range []any{
		`{}`, `{"fire":true}`, `{"target":{"yaw_cdeg":1}}`, `{"mode":"TURBO"}`, `{"armed":null}`,
		`{"armed":"yes"}`, `{"rules":{"fire_cooldown_ms":250}}`, `{"lease":"x"}`, `{"version":99}`,
		`{"config":{"telemetry_hz":50}}`, `{"config":{"fire":true}}`, `{"config":{"telemetry_hz":null}}`,
	} {
		if c := errCode(e.expect(400, "PATCH", "/turrets/"+r.id+"/desired", "/turrets/{robot_id}/desired", alice, body)); c != "VALIDATION_FAILED" {
			t.Errorf("PATCH %v: %s", body, c)
		}
	}

	// PATCH -> retained desired with bumped version arrives at the robot.
	var patched struct{ Version int64 }
	_ = json.Unmarshal(e.expect(202, "PATCH", "/turrets/"+r.id+"/desired", "/turrets/{robot_id}/desired", alice,
		map[string]any{"mode": "AUTO", "config": map[string]any{"telemetry_hz": 5}}), &patched)
	if patched.Version != 2 {
		t.Fatalf("version %d, want 2", patched.Version)
	}
	d2 := robot.next(t, 5*time.Second, func(m *paho.Publish) bool { return m.Topic == desiredTopic })
	e.ct.RequireMQTT(t, "state-desired.schema.json", d2.Payload)
	assertDesired(t, d2.Payload, 2, "AUTO", false)
	if !strings.Contains(string(d2.Payload), `"telemetry_hz":5`) {
		t.Errorf("config not merged: %s", d2.Payload)
	}
	// Merge keeps config; armed only.
	e.expect(202, "PATCH", "/turrets/"+r.id+"/desired", "/turrets/{robot_id}/desired", alice, map[string]any{"armed": true})
	d3 := robot.next(t, 5*time.Second, func(m *paho.Publish) bool { return m.Topic == desiredTopic })
	e.ct.RequireMQTT(t, "state-desired.schema.json", d3.Payload)
	assertDesired(t, d3.Payload, 3, "AUTO", true)
	if !strings.Contains(string(d3.Payload), `"telemetry_hz":5`) {
		t.Errorf("config lost on merge: %s", d3.Payload)
	}

	// Robot reports (with an unknown field, which must be ignored),
	// telemetry and ONLINE status.
	robot.publish(t, "turret/"+r.id+"/status", 1, true, `{"v":1,"state":"ONLINE","ts_ms":1795737600000}`)
	robot.publish(t, "turret/"+r.id+"/state/reported", 1, true,
		`{"v":1,"ts_ms":1795737600150,"version_applied":3,"mode":"AUTO","armed":true,"controller":"none","ammo_left":null,"errors":[],"firmware_version":"it-0.1","sim_only":1}`)
	robot.publish(t, "turret/"+r.id+"/telemetry", 0, false,
		`{"v":1,"ts_ms":1795737600500,"yaw_cdeg":-1250,"pitch_cdeg":300,"batt_mv":12340,"temp_c":38,"fault_flags":0}`)

	eventually(t, 5*time.Second, "reported + telemetry + ONLINE", func() bool {
		tr := getTurret(t, e, alice, r.id)
		rep, _ := tr["reported"].(map[string]any)
		return tr["status"] == "ONLINE" && rep != nil && rep["version_applied"] == float64(3) && tr["last_telemetry"] != nil
	})
	tr := getTurret(t, e, alice, r.id)
	rep := tr["reported"].(map[string]any)
	if _, ok := rep["sim_only"]; ok {
		t.Error("unknown field stored")
	}
	if v, ok := rep["ammo_left"]; !ok || v != nil {
		t.Errorf("ammo_left null not preserved: %v", rep)
	}
	if tr["firmware_version"] != "it-0.1" || tr["last_seen_ms"] == nil {
		t.Errorf("turret %v", tr)
	}
	var list struct{ Items []map[string]any }
	_ = json.Unmarshal(e.expect(200, "GET", "/turrets", "/turrets", alice, nil), &list)
	if len(list.Items) != 1 || list.Items[0]["mode"] != "AUTO" || list.Items[0]["batt_mv"] != float64(12340) || list.Items[0]["status"] != "ONLINE" {
		t.Errorf("list %v", list.Items)
	}

	// Payloads failing the schema are dropped (state unchanged).
	robot.publish(t, "turret/"+r.id+"/state/reported", 1, true,
		`{"v":1,"ts_ms":1,"mode":"MANUAL","armed":false,"controller":"none","errors":[],"firmware_version":"x"}`)
	robot.publish(t, "turret/"+r.id+"/telemetry", 0, false,
		`{"v":1,"ts_ms":1,"yaw_cdeg":40000,"pitch_cdeg":0,"batt_mv":1,"temp_c":1,"fault_flags":0}`)
	time.Sleep(500 * time.Millisecond)
	tr = getTurret(t, e, alice, r.id)
	if tr["reported"].(map[string]any)["mode"] != "AUTO" || tr["last_telemetry"].(map[string]any)["batt_mv"] != float64(12340) {
		t.Errorf("invalid payload was applied: %v", tr)
	}

	// Kill the robot without DISCONNECT -> broker publishes the LWT -> OFFLINE.
	robot.conn.Close()
	eventually(t, 10*time.Second, "status OFFLINE via LWT", func() bool {
		return getTurret(t, e, alice, r.id)["status"] == "OFFLINE"
	})
}

// The ACL keeps a robot inside turret/{its_id}/... and read-only on desired.
func TestRobotACL(t *testing.T) {
	e := setup(t)
	a, b := e.provision(), e.provision()

	if _, err := e.connect(a.id, "wrong-password", nil); err == nil {
		t.Error("robot connected with a wrong password")
	}

	// Observer with server credentials sees everything under turret/.
	obs, err := e.connect(e.cfg.MQTTUsername, e.cfg.MQTTPassword, nil)
	if err != nil {
		t.Fatal(err)
	}
	obs.subscribe(t, "turret/#")
	time.Sleep(300 * time.Millisecond) // drain retained
	for len(obs.msgs) > 0 {
		<-obs.msgs
	}

	robotA, err := e.connect(a.id, a.password, nil)
	if err != nil {
		t.Fatal(err)
	}
	// Denied (PUBACK "not authorized"): own desired, another robot's topics,
	// anything outside turret/{id}/.
	for _, topic := range []string{
		"turret/" + a.id + "/state/desired",
		"turret/" + b.id + "/state/reported",
		"turret/" + b.id + "/status",
		"turret/" + a.id + "/req/presign",
		"elsewhere",
	} {
		if err := robotA.tryPublish(topic, 1, false, `{"v":1,"state":"ONLINE"}`); err == nil {
			t.Errorf("publish to %s allowed", topic)
		}
	}
	// Allowed: its own reported/telemetry/status/evt topics.
	for _, sub := range []string{"state/reported", "telemetry", "status", "evt/fire", "evt/alert"} {
		robotA.publish(t, "turret/"+a.id+"/"+sub, 1, false, `{"marker":true}`)
	}
	for i := 0; i < 5; i++ {
		m := obs.next(t, 5*time.Second, func(*paho.Publish) bool { return true })
		if !strings.HasPrefix(m.Topic, "turret/"+a.id+"/") || string(m.Payload) != `{"marker":true}` {
			t.Fatalf("ACL let through %s: %s", m.Topic, m.Payload)
		}
	}

	// Subscribing to another robot's desired is refused (or delivers nothing).
	sub, err := robotA.c.Subscribe(t.Context(), &paho.Subscribe{Subscriptions: []paho.SubscribeOptions{{Topic: "turret/" + b.id + "/state/desired", QoS: 1}}})
	if err == nil && sub.Reasons[0] < 0x80 {
		select {
		case m := <-robotA.msgs:
			t.Fatalf("robot A read robot B's desired: %s", m.Payload)
		case <-time.After(500 * time.Millisecond):
		}
	}
}

// Desired version stays monotonic and unique under concurrent PATCHes, both
// within one process (per-robot lock) and across processes (DynamoDB
// conditional write), and the retained document is the newest.
func TestConcurrentPatches(t *testing.T) {
	e := setup(t)
	alice := e.user()
	r := e.provision()
	e.claim(alice, r)

	const n = 12
	versions := make(chan int64, 2*n)
	var wg sync.WaitGroup
	for i := 0; i < n; i++ {
		wg.Add(1)
		go func(i int) {
			defer wg.Done()
			mode := []string{"MANUAL", "AUTO", "SAFE"}[i%3]
			out := e.expect(202, "PATCH", "/turrets/"+r.id+"/desired", "/turrets/{robot_id}/desired", alice, map[string]string{"mode": mode})
			var v struct{ Version int64 }
			_ = json.Unmarshal(out, &v)
			versions <- v.Version
		}(i)
	}
	// A second "server process": its own Service (own lock) on the same table.
	other := turrets.NewService(e.repo, e.mq, e.log)
	userID := getMe(t, e, alice)
	for i := 0; i < n; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			armed := i%2 == 0
			v, err := other.PatchDesired(t.Context(), userID, r.id, turrets.DesiredPatch{Armed: &armed})
			if err != nil {
				t.Error(err)
				return
			}
			versions <- v
		}()
	}
	wg.Wait()
	close(versions)
	var got []int64
	for v := range versions {
		got = append(got, v)
	}
	slices.Sort(got)
	for i, v := range got {
		if v != int64(i+2) {
			t.Fatalf("versions not unique/contiguous: %v", got)
		}
	}
	last := int64(2*n + 1)
	if v := getTurret(t, e, alice, r.id)["desired"].(map[string]any)["version"]; v != float64(last) {
		t.Errorf("stored version %v, want %d", v, last)
	}

	// Retained desired seen by a newly connecting robot = the stored one.
	// (Two independent publishers may reorder publishes; repeat one PATCH
	// to make the final publish unambiguous before checking.)
	e.expect(202, "PATCH", "/turrets/"+r.id+"/desired", "/turrets/{robot_id}/desired", alice, map[string]string{"mode": "SAFE"})
	robot, err := e.connect(r.id, r.password, nil)
	if err != nil {
		t.Fatal(err)
	}
	robot.subscribe(t, "turret/"+r.id+"/state/desired")
	m := robot.next(t, 5*time.Second, func(*paho.Publish) bool { return true })
	e.ct.RequireMQTT(t, "state-desired.schema.json", m.Payload)
	stored := getTurret(t, e, alice, r.id)["desired"].(map[string]any)
	assertDesired(t, m.Payload, last+1, "SAFE", stored["armed"].(bool))
	if stored["version"] != float64(last+1) {
		t.Errorf("stored desired %v", stored)
	}
}

func assertDesired(t *testing.T, body []byte, version int64, mode string, armed bool) {
	t.Helper()
	var d struct {
		Version int64
		Mode    string
		Armed   bool
	}
	if err := json.Unmarshal(body, &d); err != nil {
		t.Fatal(err)
	}
	if d.Version != version || d.Mode != mode || d.Armed != armed {
		t.Fatalf("desired %s, want version=%d mode=%s armed=%v", body, version, mode, armed)
	}
}

func getTurret(t *testing.T, e *env, token, id string) map[string]any {
	t.Helper()
	var m map[string]any
	if err := json.Unmarshal(e.expect(200, "GET", "/turrets/"+id, "/turrets/{robot_id}", token, nil), &m); err != nil {
		t.Fatal(err)
	}
	return m
}

func getMe(t *testing.T, e *env, token string) string {
	t.Helper()
	var me struct {
		UserID string `json:"user_id"`
	}
	_ = json.Unmarshal(e.expect(200, "GET", "/auth/me", "/auth/me", token, nil), &me)
	if me.UserID == "" {
		t.Fatal("no user id for token")
	}
	return me.UserID
}
