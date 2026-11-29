// Package payload holds the robot MQTT payloads defined in contracts/mqtt.
//
// The server produces state/desired (typed, strict) and consumes
// state/reported, telemetry and status. Consumed payloads are validated
// against the same rules as the JSON Schemas, except that unknown fields are
// ignored and stripped ("producers strict, consumers tolerant",
// contracts/README.md). Stored documents therefore always conform to the
// schemas.
package payload

import (
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"math"
	"regexp"
)

const SchemaV = 1

const (
	ModeManual = "MANUAL"
	ModeAuto   = "AUTO"
	ModeSafe   = "SAFE"

	StatusOnline  = "ONLINE"
	StatusOffline = "OFFLINE"
)

var (
	// RobotIDPattern is common.schema.json#/$defs/robot_id.
	RobotIDPattern = regexp.MustCompile(`^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$`)
	controllerRe   = regexp.MustCompile(`^(none|ai|user:[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}|guest:[A-Za-z0-9_-]{1,64})$`)

	Modes      = []string{ModeManual, ModeAuto, ModeSafe}
	errorCodes = []string{"BATTERY_LOW", "OVERTEMP", "SERVO_FAULT", "STALL", "LINK_DOWN", "DESIRED_REJECTED"}
)

// Doc is a decoded JSON object whose numbers are json.Number, so it
// round-trips JSON <-> DynamoDB without precision loss and preserves null.
type Doc = map[string]any

// Config is common.schema.json#/$defs/config.
type Config struct {
	VideoCaptureEnabled *bool    `json:"video_capture_enabled,omitempty"`
	TelemetryHz         *float64 `json:"telemetry_hz,omitempty"`
}

func (c Config) Validate() error {
	if c.TelemetryHz != nil && (*c.TelemetryHz < 0.2 || *c.TelemetryHz > 10 || math.IsNaN(*c.TelemetryHz)) {
		return errors.New("config.telemetry_hz must be in [0.2, 10]")
	}
	return nil
}

// Match phases written into Rules.MatchPhase by the arena game service.
const (
	PhaseLobby     = "LOBBY"
	PhaseCountdown = "COUNTDOWN"
	PhaseLive      = "LIVE"
	PhaseEnded     = "ENDED"
)

// Rules is common.schema.json#/$defs/rules: constraints written by the
// authority (the arena game service) and enforced on the robot. ammo_left,
// match_phase and hp are always serialized (null = standalone / unlimited),
// so clearing them is explicit on the wire. ammo_left is a refill: the robot
// reloads only when the value differs from the previous desired document.
type Rules struct {
	FireCooldownMs *int64  `json:"fire_cooldown_ms,omitempty"`
	AmmoLeft       *int64  `json:"ammo_left"`
	MatchPhase     *string `json:"match_phase"`
	HP             *int64  `json:"hp"`
	NoFireOnHuman  *bool   `json:"no_fire_on_human,omitempty"`
}

// Desired is state-desired.schema.json. The server is its only producer.
// lease is not written by this server (the rtc service hands leases to the
// app), so it is omitted (optional in the schema). rules is written only by the
// arena game service (turrets.Service.SetRules), never by PATCH.
type Desired struct {
	V          int     `json:"v"`
	Version    int64   `json:"version"`
	IssuedAtMs int64   `json:"issued_at_ms"`
	Mode       string  `json:"mode"`
	Armed      bool    `json:"armed"`
	Rules      *Rules  `json:"rules,omitempty"`
	Config     *Config `json:"config,omitempty"`
}

// Doc converts d to its generic form for storage.
func (d Desired) Doc() (Doc, error) {
	b, err := json.Marshal(d)
	if err != nil {
		return nil, err
	}
	return DecodeObject(b)
}

// DesiredFromDoc is the inverse of Desired.Doc.
func DesiredFromDoc(doc Doc) (Desired, error) {
	var d Desired
	b, err := json.Marshal(doc)
	if err != nil {
		return d, err
	}
	return d, json.Unmarshal(b, &d)
}

var reportedRule = object(map[string]rule{
	"v":                     integer(SchemaV, SchemaV),
	"ts_ms":                 integer(0, math.MaxInt64),
	"version_applied":       integer(0, math.MaxInt64),
	"mode":                  enum(Modes...),
	"armed":                 boolean(),
	"controller":            pattern(controllerRe),
	"ammo_left":             nullable(integer(0, math.MaxInt64)),
	"cooldown_remaining_ms": integer(0, math.MaxInt64),
	"errors": array(-1, object(map[string]rule{
		"code":    enum(errorCodes...),
		"detail":  str(0, 256),
		"version": integer(1, math.MaxInt64),
	}, "code")),
	"firmware_version": str(1, 64),
}, "v", "ts_ms", "version_applied", "mode", "armed", "controller", "errors", "firmware_version")

var telemetryRule = object(map[string]rule{
	"v":           integer(SchemaV, SchemaV),
	"ts_ms":       integer(0, math.MaxInt64),
	"yaw_cdeg":    integer(math.MinInt16, math.MaxInt16),
	"pitch_cdeg":  integer(math.MinInt16, math.MaxInt16),
	"batt_mv":     integer(0, math.MaxUint16),
	"temp_c":      integer(math.MinInt8, math.MaxInt8),
	"fault_flags": integer(0, math.MaxUint32),
	"servos": array(8, object(map[string]rule{
		"id":     integer(0, 253),
		"pos":    integer(0, 4095),
		"load":   integer(math.MinInt16, math.MaxInt16),
		"temp_c": integer(math.MinInt8, math.MaxInt8),
	}, "id", "pos")),
}, "v", "ts_ms", "yaw_cdeg", "pitch_cdeg", "batt_mv", "temp_c", "fault_flags")

var statusRule = object(map[string]rule{
	"v":     integer(SchemaV, SchemaV),
	"state": enum(StatusOnline, StatusOffline),
	"ts_ms": integer(0, math.MaxInt64),
}, "v", "state")

// ParseReported validates a state/reported payload.
func ParseReported(b []byte) (Doc, error) { return parse(b, reportedRule) }

// ParseTelemetry validates a telemetry payload.
func ParseTelemetry(b []byte) (Doc, error) { return parse(b, telemetryRule) }

// ParseStatus validates a status payload (including the LWT).
func ParseStatus(b []byte) (Doc, error) { return parse(b, statusRule) }

func parse(b []byte, r rule) (Doc, error) {
	doc, err := DecodeObject(b)
	if err != nil {
		return nil, err
	}
	out, err := r(doc)
	if err != nil {
		return nil, err
	}
	return out.(Doc), nil
}

// DecodeObject decodes a single JSON object with numbers as json.Number.
func DecodeObject(b []byte) (Doc, error) {
	dec := json.NewDecoder(bytes.NewReader(b))
	dec.UseNumber()
	var v any
	if err := dec.Decode(&v); err != nil {
		return nil, fmt.Errorf("invalid JSON: %w", err)
	}
	if _, err := dec.Token(); err != io.EOF {
		return nil, errors.New("invalid JSON: trailing data")
	}
	m, ok := v.(map[string]any)
	if !ok {
		return nil, errors.New("must be a JSON object")
	}
	return m, nil
}

// Int returns an integer field of a sanitized Doc (ok=false if absent).
func Int(d Doc, key string) (int64, bool) {
	n, ok := d[key].(json.Number)
	if !ok {
		return 0, false
	}
	i, err := n.Int64()
	return i, err == nil
}

// String returns a string field of a Doc.
func String(d Doc, key string) (string, bool) {
	s, ok := d[key].(string)
	return s, ok
}

// DesiredTopic is turret/{robot_id}/state/desired (design.md §3.2.1).
func DesiredTopic(robotID string) string { return "turret/" + robotID + "/state/desired" }
