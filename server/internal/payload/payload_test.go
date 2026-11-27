package payload_test

import (
	"encoding/json"
	"strings"
	"testing"

	"mobturret/server/internal/contracttest"
	"mobturret/server/internal/payload"
)

var consumed = []struct {
	prefix, schema string
	parse          func([]byte) (payload.Doc, error)
}{
	{"state-reported", "state-reported.schema.json", payload.ParseReported},
	{"telemetry", "telemetry.schema.json", payload.ParseTelemetry},
	{"status", "status.schema.json", payload.ParseStatus},
}

// Every valid fixture is accepted, and what the server stores still matches
// the schema.
func TestParseAcceptsValidExamples(t *testing.T) {
	ct := contracttest.Load(t)
	for _, k := range consumed {
		for name, b := range ct.Examples(t, "valid", k.prefix) {
			doc, err := k.parse(b)
			if err != nil {
				t.Errorf("%s: rejected: %v", name, err)
				continue
			}
			out, _ := json.Marshal(doc)
			ct.RequireMQTT(t, k.schema, out)
		}
	}
}

// Every invalid fixture is dropped.
func TestParseRejectsInvalidExamples(t *testing.T) {
	ct := contracttest.Load(t)
	for _, k := range consumed {
		for name, b := range ct.Examples(t, "invalid", k.prefix) {
			if _, err := k.parse(b); err == nil {
				t.Errorf("%s: accepted, want rejected", name)
			}
		}
	}
}

// Consumers are tolerant: unknown fields (top level and nested) are ignored
// and stripped, so the stored document is schema-valid.
func TestParseIgnoresUnknownFields(t *testing.T) {
	ct := contracttest.Load(t)
	cases := []struct {
		parse  func([]byte) (payload.Doc, error)
		schema string
		body   string
	}{
		{payload.ParseReported, "state-reported.schema.json",
			`{"v":1,"ts_ms":1,"version_applied":3,"mode":"AUTO","armed":true,"controller":"ai","errors":[{"code":"STALL","x":1}],"firmware_version":"f","future_field":{"a":1}}`},
		{payload.ParseTelemetry, "telemetry.schema.json",
			`{"v":1,"ts_ms":1,"yaw_cdeg":0,"pitch_cdeg":0,"batt_mv":1,"temp_c":1,"fault_flags":0,"servos":[{"id":1,"pos":2,"rpm":9}],"extra":true}`},
		{payload.ParseStatus, "status.schema.json", `{"v":1,"state":"ONLINE","boot_id":"x"}`},
	}
	for _, c := range cases {
		doc, err := c.parse([]byte(c.body))
		if err != nil {
			t.Fatalf("rejected %s: %v", c.body, err)
		}
		out, _ := json.Marshal(doc)
		if strings.Contains(string(out), "future_field") || strings.Contains(string(out), "rpm") ||
			strings.Contains(string(out), `"x"`) || strings.Contains(string(out), "boot_id") || strings.Contains(string(out), "extra") {
			t.Errorf("unknown field kept: %s", out)
		}
		ct.RequireMQTT(t, c.schema, out)
	}
}

func TestParseEdgeCases(t *testing.T) {
	reported := func(patch string) string {
		return `{"v":1,"ts_ms":1,"version_applied":3,"mode":"AUTO","armed":true,"controller":"none","errors":[],"firmware_version":"f"` + patch + `}`
	}
	ok := []string{
		reported(`,"ammo_left":null`), // null = unlimited, must be preserved
		reported(`,"ammo_left":5`),
		`{"v":1,"ts_ms":1.0,"version_applied":3,"mode":"AUTO","armed":true,"controller":"guest:bob_1","errors":[],"firmware_version":"f"}`,
	}
	for _, b := range ok {
		if _, err := payload.ParseReported([]byte(b)); err != nil {
			t.Errorf("rejected %s: %v", b, err)
		}
	}
	doc, _ := payload.ParseReported([]byte(reported(`,"ammo_left":null`)))
	if v, present := doc["ammo_left"]; !present || v != nil {
		t.Errorf("ammo_left null not preserved: %#v", doc)
	}
	bad := []string{
		strings.Replace(reported(""), `"armed":true`, `"armed":null`, 1), // required, not nullable
		reported(`,"ammo_left":-1`),
		reported(`,"cooldown_remaining_ms":1.5`),
		strings.Replace(reported(""), `"v":1`, `"v":2`, 1),
		strings.Replace(reported(""), `"firmware_version":"f"`, `"firmware_version":""`, 1),
		strings.Replace(reported(""), `"errors":[]`, `"errors":[{"detail":"no code"}]`, 1),
		`[]`, `not json`, reported("") + `{}`,
	}
	for _, b := range bad {
		if _, err := payload.ParseReported([]byte(b)); err == nil {
			t.Errorf("accepted %s", b)
		}
	}
	if _, err := payload.ParseTelemetry([]byte(`{"v":1,"ts_ms":1,"yaw_cdeg":0,"pitch_cdeg":0,"batt_mv":1,"temp_c":1,"fault_flags":0,"servos":[{"id":1,"pos":1},{"id":2,"pos":1},{"id":3,"pos":1},{"id":4,"pos":1},{"id":5,"pos":1},{"id":6,"pos":1},{"id":7,"pos":1},{"id":8,"pos":1},{"id":9,"pos":1}]}`)); err == nil {
		t.Error("accepted 9 servos (maxItems 8)")
	}
}

// Everything the server can publish on state/desired matches the schema.
func TestDesiredMatchesSchema(t *testing.T) {
	ct := contracttest.Load(t)
	on, hz := true, 2.5
	for _, d := range []payload.Desired{
		{V: 1, Version: 1, IssuedAtMs: 1795737600000, Mode: payload.ModeSafe},
		{V: 1, Version: 9, IssuedAtMs: 1795737600000, Mode: payload.ModeAuto, Armed: true,
			Config: &payload.Config{VideoCaptureEnabled: &on, TelemetryHz: &hz}},
		{V: 1, Version: 2, IssuedAtMs: 1, Mode: payload.ModeManual, Config: &payload.Config{}},
	} {
		b, _ := json.Marshal(d)
		ct.RequireMQTT(t, "state-desired.schema.json", b)

		doc, err := d.Doc()
		if err != nil {
			t.Fatal(err)
		}
		back, err := payload.DesiredFromDoc(doc)
		if err != nil {
			t.Fatal(err)
		}
		b2, _ := json.Marshal(back)
		if string(b) != string(b2) {
			t.Errorf("round trip changed desired: %s -> %s", b, b2)
		}
	}
}
