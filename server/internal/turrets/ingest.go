package turrets

import (
	"context"
	"errors"
	"strings"

	"go.uber.org/zap"

	"mobturret/server/internal/db"
	"mobturret/server/internal/payload"
)

// Ingest handles one message from turret/+/{state/reported,telemetry,status}.
// Invalid payloads are logged and dropped; unknown fields are ignored. Only
// the latest value is stored. last_seen is the server receive time, except
// for retained messages replayed on subscribe (they are not a sign of life).
func (s *Service) Ingest(ctx context.Context, topic string, body []byte, retained bool) {
	parts := strings.SplitN(topic, "/", 3)
	if len(parts) != 3 || parts[0] != "turret" || !payload.RobotIDPattern.MatchString(parts[1]) {
		s.log.Warn("mqtt: ignoring topic", zap.String("topic", topic))
		return
	}
	robotID, kind := parts[1], parts[2]
	var seen int64
	if !retained {
		seen = s.now().UnixMilli()
	}

	var err error
	switch kind {
	case "state/reported":
		var doc payload.Doc
		if doc, err = payload.ParseReported(body); err == nil {
			err = s.repo.SetReported(ctx, robotID, doc, seen)
		}
	case "telemetry":
		var doc payload.Doc
		if doc, err = payload.ParseTelemetry(body); err == nil {
			err = s.repo.SetTelemetry(ctx, robotID, doc, seen)
		}
	case "status":
		var doc payload.Doc
		if doc, err = payload.ParseStatus(body); err == nil {
			state, _ := payload.String(doc, "state")
			err = s.repo.SetStatus(ctx, robotID, state, seen)
		}
	default:
		return
	}

	switch {
	case err == nil:
	case errors.Is(err, db.ErrNotFound):
		s.log.Warn("mqtt: message for unknown robot dropped", zap.String("topic", topic))
	case errors.Is(err, context.Canceled):
	default:
		s.log.Warn("mqtt: message dropped", zap.String("topic", topic), zap.Bool("retained", retained),
			zap.Error(err), zap.ByteString("payload", truncate(body, 512)))
	}
}

func truncate(b []byte, n int) []byte {
	if len(b) > n {
		return b[:n]
	}
	return b
}
