package game

import (
	"encoding/json"
	"errors"
	"fmt"
	"math"

	"go.uber.org/zap"

	"mobturret/server/internal/payload"
)

// RefereeHitTopic is contracts/arena/referee-hit.schema.json (QoS 1, not
// retained). The referee-camera system on a real arena and arena_sim in
// simulation both publish it.
const RefereeHitTopic = "arena/referee/hit"

// RefereeHit is one confirmed hit reported by the referee.
type RefereeHit struct {
	TsMs           int64
	ShooterRobotID string
	TargetRobotID  string
	ShotSeq        int64
	Zone           string   // "HULL" | "TURRET" | "" (absent)
	Confidence     *float64 // nil = absent
}

// RefereeSource delivers referee hits to the game service. A real arena and
// arena_sim are both behind the same source (ARENA.md §7).
type RefereeSource interface {
	Hits() <-chan RefereeHit
}

// MQTTReferee is the RefereeSource fed by the server's MQTT ingest path:
// the ingest handler calls Deliver for every message on RefereeHitTopic.
type MQTTReferee struct {
	ch  chan RefereeHit
	log *zap.Logger
}

// NewMQTTReferee returns a source with a bounded buffer (hits arriving while
// the buffer is full are dropped and logged: the ingest path never blocks).
func NewMQTTReferee(log *zap.Logger) *MQTTReferee {
	return &MQTTReferee{ch: make(chan RefereeHit, 256), log: log}
}

func (r *MQTTReferee) Hits() <-chan RefereeHit { return r.ch }

// Deliver decodes one arena/referee/hit payload and queues it. Invalid
// payloads are logged and dropped.
func (r *MQTTReferee) Deliver(body []byte) {
	h, err := ParseRefereeHit(body)
	if err != nil {
		r.log.Warn("referee hit dropped", zap.Error(err), zap.ByteString("payload", body))
		return
	}
	select {
	case r.ch <- h:
	default:
		r.log.Warn("referee hit dropped: queue full",
			zap.String("shooter", h.ShooterRobotID), zap.Int64("shot_seq", h.ShotSeq))
	}
}

// ParseRefereeHit validates a referee-hit payload tolerantly: the schema's
// required fields and ranges are enforced, unknown fields are ignored
// ("producers strict, consumers tolerant", contracts/README.md).
func ParseRefereeHit(body []byte) (RefereeHit, error) {
	doc, err := payload.DecodeObject(body)
	if err != nil {
		return RefereeHit{}, err
	}
	var h RefereeHit
	v, ok := payload.Int(doc, "v")
	if !ok || v != payload.SchemaV {
		return h, errors.New("v: must be 1")
	}
	if h.TsMs, ok = payload.Int(doc, "ts_ms"); !ok || h.TsMs < 0 {
		return h, errors.New("ts_ms: must be a non-negative integer")
	}
	if h.ShooterRobotID, ok = payload.String(doc, "shooter_robot_id"); !ok || !payload.RobotIDPattern.MatchString(h.ShooterRobotID) {
		return h, errors.New("shooter_robot_id: must be a robot id")
	}
	if h.TargetRobotID, ok = payload.String(doc, "target_robot_id"); !ok || !payload.RobotIDPattern.MatchString(h.TargetRobotID) {
		return h, errors.New("target_robot_id: must be a robot id")
	}
	if h.ShotSeq, ok = payload.Int(doc, "shot_seq"); !ok || h.ShotSeq < 1 || h.ShotSeq > math.MaxUint32 {
		return h, errors.New("shot_seq: must be in [1, 4294967295]")
	}
	if z, present := doc["zone"]; present {
		s, _ := z.(string)
		if s != "HULL" && s != "TURRET" {
			return h, errors.New("zone: must be HULL or TURRET")
		}
		h.Zone = s
	}
	if c, present := doc["confidence"]; present {
		n, ok := c.(json.Number)
		f, err := n.Float64()
		if !ok || err != nil || f < 0 || f > 1 {
			return h, fmt.Errorf("confidence: must be in [0, 1]")
		}
		h.Confidence = &f
	}
	return h, nil
}
