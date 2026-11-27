// Command lambda-ingest is the robot → authority path on AWS: IoT topic rules
// invoke it with one of two event shapes.
//
//   - Robot messages (rules on turret/+/state/reported, turret/+/telemetry,
//     turret/+/status):
//     SELECT encode(*, 'base64') AS payload_b64, topic() AS topic, timestamp() AS rx_ms FROM '<topic filter>'
//     → {"topic": "...", "payload_b64": "...", "rx_ms": <ms>} → turrets.Service.IngestAt.
//   - IoT lifecycle events (SELECT * FROM '$aws/events/presence/disconnected/+')
//     → turrets.Service.Disconnected (backstop for the robot's LWT).
//
// Malformed events are logged and dropped; only storage failures return an
// error, so Lambda retries the (asynchronous) invocation.
//
// Build: GOOS=linux GOARCH=arm64 CGO_ENABLED=0 go build -tags lambda.norpc -o bootstrap ./cmd/lambda-ingest
package main

import (
	"context"
	"encoding/base64"
	"encoding/json"
	"fmt"
	"os"
	"time"

	"github.com/aws/aws-lambda-go/lambda"
	"go.uber.org/zap"

	"mobturret/server/internal/turrets"
	appwire "mobturret/server/internal/wire"
)

func main() {
	h, err := newHandler(context.Background())
	if err != nil {
		fmt.Fprintln(os.Stderr, "lambda-ingest:", err)
		os.Exit(1)
	}
	lambda.Start(h.handle)
}

// event is the union of both shapes (one Lambda for all rules).
type event struct {
	// Robot message rule.
	Topic      string  `json:"topic"`
	PayloadB64 *string `json:"payload_b64"`
	RxMs       int64   `json:"rx_ms"`
	// Lifecycle event.
	EventType        string `json:"eventType"`
	ClientID         string `json:"clientId"`
	Timestamp        int64  `json:"timestamp"`
	DisconnectReason string `json:"disconnectReason"`
}

type handler struct {
	svc *turrets.Service
	log *zap.Logger
	now func() time.Time
}

func newHandler(ctx context.Context) (*handler, error) {
	cfg, err := appwire.ProvideConfig()
	if err != nil {
		return nil, err
	}
	log, _, err := appwire.ProvideLogger(cfg)
	if err != nil {
		return nil, err
	}
	repo, err := appwire.ProvideDynamo(ctx, cfg, log)
	if err != nil {
		return nil, err
	}
	// Ingest never publishes desired documents: no publisher.
	return &handler{svc: turrets.NewService(repo, nil, log), log: log, now: time.Now}, nil
}

func (h *handler) handle(ctx context.Context, raw json.RawMessage) error {
	var ev event
	if err := json.Unmarshal(raw, &ev); err != nil {
		h.log.Warn("ingest: malformed event dropped", zap.Error(err), zap.ByteString("event", truncate(raw)))
		return nil
	}
	switch {
	case ev.EventType == "disconnected":
		// A newer connection with the same client ID kicked this one: the
		// robot is online.
		if ev.DisconnectReason == "DUPLICATE_CLIENT_ID" {
			h.log.Info("ingest: disconnect by duplicate client id ignored", zap.String("client_id", ev.ClientID))
			return nil
		}
		if ev.ClientID == "" || ev.Timestamp <= 0 {
			h.log.Warn("ingest: malformed lifecycle event dropped", zap.ByteString("event", truncate(raw)))
			return nil
		}
		return h.svc.Disconnected(ctx, ev.ClientID, ev.Timestamp)
	case ev.EventType != "":
		h.log.Debug("ingest: lifecycle event ignored", zap.String("event_type", ev.EventType))
		return nil
	case ev.Topic != "" && ev.PayloadB64 != nil:
		body, err := base64.StdEncoding.DecodeString(*ev.PayloadB64)
		if err != nil {
			h.log.Warn("ingest: payload_b64 not base64, dropped", zap.String("topic", ev.Topic), zap.Error(err))
			return nil
		}
		rx := ev.RxMs
		if rx <= 0 {
			rx = h.now().UnixMilli()
		}
		return h.svc.IngestAt(ctx, ev.Topic, body, false, rx)
	default:
		h.log.Warn("ingest: unknown event dropped", zap.ByteString("event", truncate(raw)))
		return nil
	}
}

func truncate(b []byte) []byte {
	if len(b) > 512 {
		return b[:512]
	}
	return b
}
