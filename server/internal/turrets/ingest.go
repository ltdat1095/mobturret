package turrets

import (
	"context"
	"errors"
	"strings"

	"go.uber.org/zap"

	"mobturret/server/internal/db"
	"mobturret/server/internal/payload"
)

// Ingest handles one message from turret/+/{state/reported,telemetry,status}
// received now on the MQTT connection (mqtt.Handler). See IngestAt.
func (s *Service) Ingest(ctx context.Context, topic string, body []byte, retained bool) {
	err := s.IngestAt(ctx, topic, body, retained, s.now().UnixMilli())
	if err != nil && !errors.Is(err, context.Canceled) {
		s.log.Warn("mqtt: message dropped", zap.String("topic", topic), zap.Bool("retained", retained),
			zap.Error(err), zap.ByteString("payload", truncate(body, 512)))
	}
}

// IngestAt handles one robot message received at rxMs (server or broker
// clock). Invalid payloads and unknown robots are logged and dropped; unknown
// fields are ignored. Only the latest value is stored. last_seen is rxMs,
// except for retained messages replayed on subscribe (they are not a sign of
// life). A status older than the stored one is ignored (db.ErrStaleStatus).
// The returned error is a storage failure worth retrying.
func (s *Service) IngestAt(ctx context.Context, topic string, body []byte, retained bool, rxMs int64) error {
	parts := strings.SplitN(topic, "/", 3)
	if len(parts) != 3 || parts[0] != "turret" || !payload.RobotIDPattern.MatchString(parts[1]) {
		s.log.Warn("mqtt: ignoring topic", zap.String("topic", topic))
		return nil
	}
	robotID, kind := parts[1], parts[2]
	var seen int64
	if !retained {
		seen = rxMs
	}

	var doc payload.Doc
	var err error
	switch kind {
	case "state/reported":
		if doc, err = payload.ParseReported(body); err == nil {
			err = s.repo.SetReported(ctx, robotID, doc, seen)
		}
	case "telemetry":
		if doc, err = payload.ParseTelemetry(body); err == nil {
			err = s.repo.SetTelemetry(ctx, robotID, doc, seen)
		}
	case "status":
		if doc, err = payload.ParseStatus(body); err == nil {
			state, _ := payload.String(doc, "state")
			err = s.repo.SetStatus(ctx, robotID, state, rxMs, seen)
		}
	default:
		return nil
	}

	switch {
	case err == nil:
	case doc == nil: // payload did not parse
		s.log.Warn("mqtt: message dropped", zap.String("topic", topic), zap.Bool("retained", retained),
			zap.Error(err), zap.ByteString("payload", truncate(body, 512)))
	case errors.Is(err, db.ErrNotFound):
		s.log.Warn("mqtt: message for unknown robot dropped", zap.String("topic", topic))
	case errors.Is(err, db.ErrStaleStatus):
		s.log.Info("mqtt: status older than the stored one ignored", zap.String("topic", topic), zap.Int64("rx_ms", rxMs))
	default:
		return err
	}
	return nil
}

// Disconnected handles a broker lifecycle "disconnected" event for clientID
// at atMs (IoT Core: client ID = thing name = robot_id). The robot is marked
// OFFLINE unless it reported a newer status meanwhile (a late event after a
// reconnect must not flip it). Other client IDs (the server, tools) are
// ignored. The returned error is a storage failure worth retrying.
func (s *Service) Disconnected(ctx context.Context, clientID string, atMs int64) error {
	if !payload.RobotIDPattern.MatchString(clientID) {
		s.log.Debug("lifecycle: ignoring client", zap.String("client_id", clientID))
		return nil
	}
	err := s.repo.SetStatus(ctx, clientID, payload.StatusOffline, atMs, 0)
	switch {
	case err == nil:
	case errors.Is(err, db.ErrNotFound):
		s.log.Debug("lifecycle: ignoring unknown client", zap.String("client_id", clientID))
	case errors.Is(err, db.ErrStaleStatus):
		s.log.Info("lifecycle: disconnect older than the stored status ignored",
			zap.String("robot_id", clientID), zap.Int64("timestamp", atMs))
	default:
		return err
	}
	return nil
}

func truncate(b []byte, n int) []byte {
	if len(b) > n {
		return b[:n]
	}
	return b
}
