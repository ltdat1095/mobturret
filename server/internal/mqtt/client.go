// Package mqtt is the server's control-plane connection (design.md §3.2):
// it publishes full desired documents and ingests what robots publish.
package mqtt

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"net/url"
	"time"

	"github.com/eclipse/paho.golang/autopaho"
	"github.com/eclipse/paho.golang/paho"
	"go.uber.org/zap"

	"mobturret/server/internal/payload"
)

// Subscriptions consumed by the authority (design.md §3.2.1). The signaling
// topic carries the robot's WebRTC handshake messages (design.md §3.4).
var Subscriptions = []string{
	"turret/+/state/reported",
	"turret/+/telemetry",
	"turret/+/status",
	"turret/+/signal/out",
}

// ArenaSubscriptions are consumed by the arena game service (ARENA.md):
// referee hits. Subscribed separately from Subscriptions, so a broker ACL
// that does not grant arena/# to the server only loses these.
var ArenaSubscriptions = []string{
	"arena/referee/hit",
}

type Options struct {
	BrokerURL string
	Username  string
	Password  string
	ClientID  string
	// Arena also subscribes ArenaSubscriptions (GAME_ENABLED).
	Arena bool
}

// Handler receives messages on Subscriptions.
type Handler func(ctx context.Context, topic string, body []byte, retained bool)

// Client wraps an auto-reconnecting paho connection.
type Client struct {
	opts Options
	log  *zap.Logger
	cm   *autopaho.ConnectionManager
}

// New returns an unstarted client (so the service that publishes through it
// can be built before the ingest handler is wired in).
func New(o Options, log *zap.Logger) *Client { return &Client{opts: o, log: log} }

// Start connects in the background and keeps reconnecting until ctx is
// cancelled or Close is called. A nil handler makes a publish-only client
// (cmd/provision).
func (c *Client) Start(ctx context.Context, handler Handler) error {
	o, log := c.opts, c.log
	u, err := url.Parse(o.BrokerURL)
	if err != nil {
		return fmt.Errorf("MQTT_BROKER_URL: %w", err)
	}
	cfg := autopaho.ClientConfig{
		ServerUrls:                    []*url.URL{u},
		KeepAlive:                     30,
		CleanStartOnInitialConnection: true,
		ConnectRetryDelay:             2 * time.Second,
		ConnectUsername:               o.Username,
		ConnectPassword:               []byte(o.Password),
		OnConnectionUp: func(cm *autopaho.ConnectionManager, _ *paho.Connack) {
			log.Info("mqtt connected", zap.String("broker", o.BrokerURL))
			if handler == nil {
				return
			}
			subs := make([]paho.SubscribeOptions, len(Subscriptions))
			for i, t := range Subscriptions {
				subs[i] = paho.SubscribeOptions{Topic: t, QoS: 1}
			}
			var arena []paho.SubscribeOptions
			if o.Arena {
				for _, t := range ArenaSubscriptions {
					arena = append(arena, paho.SubscribeOptions{Topic: t, QoS: 1})
				}
			}
			go func() { // OnConnectionUp must not block
				sctx, cancel := context.WithTimeout(ctx, 10*time.Second)
				defer cancel()
				if _, err := cm.Subscribe(sctx, &paho.Subscribe{Subscriptions: subs}); err != nil {
					log.Error("mqtt subscribe failed", zap.Error(err))
				}
				if len(arena) == 0 {
					return
				}
				if _, err := cm.Subscribe(sctx, &paho.Subscribe{Subscriptions: arena}); err != nil {
					log.Error("mqtt arena subscribe failed (broker ACL must grant the server read on arena/#)", zap.Error(err))
				}
			}()
		},
		OnConnectError: func(err error) { log.Warn("mqtt connect failed", zap.Error(err)) },
		ClientConfig: paho.ClientConfig{
			ClientID: o.ClientID,
			OnClientError: func(err error) {
				log.Warn("mqtt client error", zap.Error(err))
			},
		},
	}
	if handler != nil {
		cfg.OnPublishReceived = []func(paho.PublishReceived) (bool, error){
			func(pr paho.PublishReceived) (bool, error) {
				handler(ctx, pr.Packet.Topic, pr.Packet.Payload, pr.Packet.Retain)
				return true, nil
			},
		}
	}
	cm, err := autopaho.NewConnection(ctx, cfg)
	if err != nil {
		return err
	}
	c.cm = cm
	return nil
}

// PublishDesired publishes the full desired document, QoS 1, retained, and
// waits for the broker's PUBACK.
func (c *Client) PublishDesired(ctx context.Context, robotID string, d payload.Desired) error {
	body, err := json.Marshal(d)
	if err != nil {
		return err
	}
	if c.cm == nil {
		return errors.New("mqtt client not started")
	}
	ctx, cancel := context.WithTimeout(ctx, 5*time.Second)
	defer cancel()
	if err := c.cm.AwaitConnection(ctx); err != nil {
		return fmt.Errorf("mqtt not connected: %w", err)
	}
	resp, err := c.cm.Publish(ctx, &paho.Publish{
		Topic:   payload.DesiredTopic(robotID),
		QoS:     1,
		Retain:  true,
		Payload: body,
	})
	if err != nil {
		return fmt.Errorf("publish desired: %w", err)
	}
	if resp != nil && resp.ReasonCode >= 0x80 {
		return fmt.Errorf("publish desired: broker reason code 0x%02x", resp.ReasonCode)
	}
	return nil
}

// Close disconnects cleanly.
func (c *Client) Close() {
	if c.cm == nil {
		return
	}
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	_ = c.cm.Disconnect(ctx)
}

// PublishSignal relays one signaling message to the robot
// (turret/{id}/signal/in). Not retained: a stale handshake is worthless.
func (c *Client) PublishSignal(ctx context.Context, robotID string, body []byte) error {
	return c.Publish(ctx, "turret/"+robotID+"/signal/in", body, 1, false)
}

// Publish publishes on an arbitrary topic, QoS 1, and waits for the PUBACK.
func (c *Client) Publish(ctx context.Context, topic string, body []byte, qos byte, retain bool) error {
	if c.cm == nil {
		return errors.New("mqtt client not started")
	}
	ctx, cancel := context.WithTimeout(ctx, 5*time.Second)
	defer cancel()
	if err := c.cm.AwaitConnection(ctx); err != nil {
		return fmt.Errorf("mqtt not connected: %w", err)
	}
	resp, err := c.cm.Publish(ctx, &paho.Publish{
		Topic:   topic,
		QoS:     qos,
		Retain:  retain,
		Payload: body,
	})
	if err != nil {
		return fmt.Errorf("publish %s: %w", topic, err)
	}
	if resp != nil && resp.ReasonCode >= 0x80 {
		return fmt.Errorf("publish %s: broker reason code 0x%02x", topic, resp.ReasonCode)
	}
	return nil
}
