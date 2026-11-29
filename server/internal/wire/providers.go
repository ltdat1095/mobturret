// Package wire holds the Wire provider set for cmd/server
// (`wire ./cmd/server` regenerates cmd/server/wire_gen.go).
package wire

import (
	"context"
	"crypto/ecdsa"
	"fmt"
	"strings"
	"time"

	awsconfig "github.com/aws/aws-sdk-go-v2/config"
	"github.com/aws/aws-sdk-go-v2/service/ssm"
	gw "github.com/google/wire"
	"go.uber.org/zap"

	"mobturret/server/internal/auth"
	"mobturret/server/internal/config"
	"mobturret/server/internal/db"
	"mobturret/server/internal/game"
	"mobturret/server/internal/handlers"
	"mobturret/server/internal/iot"
	"mobturret/server/internal/lease"
	"mobturret/server/internal/logger"
	"mobturret/server/internal/mqtt"
	"mobturret/server/internal/rtc"
	"mobturret/server/internal/turrets"
)

// ServerSet builds an *App from a context.
var ServerSet = gw.NewSet(
	ProvideConfig,
	ProvideLogger,
	ProvideDynamo,
	gw.Bind(new(db.Users), new(*db.Dynamo)),
	gw.Bind(new(db.Turrets), new(*db.Dynamo)),
	ProvideSigningKey,
	ProvideTokens,
	ProvideLeaseIssuer,
	ProvideMQTTClient,
	ProvidePublisher,
	turrets.NewService,
	ProvideRtcPublisher,
	ProvideRtcService,
	ProvideReferee,
	ProvideGameService,
	ProvideMQTTIngest,
	handlers.New,
	NewEngine,
	gw.Struct(new(App), "*"),
)

func ProvideConfig() (config.Config, error) { return config.Load(".env") }

func ProvideLogger(cfg config.Config) (*zap.Logger, func(), error) {
	l, err := logger.New(cfg.LogLevel, cfg.LogFormat)
	if err != nil {
		return nil, nil, err
	}
	return l, func() { _ = l.Sync() }, nil
}

func ProvideDynamo(ctx context.Context, cfg config.Config, log *zap.Logger) (*db.Dynamo, error) {
	c, err := db.NewClient(ctx, cfg.AWSRegion, cfg.DynamoDBEndpoint)
	if err != nil {
		return nil, err
	}
	d := db.NewDynamo(c, cfg.UsersTable, cfg.TurretsTable)
	if cfg.DynamoDBCreateTables {
		if err := d.EnsureTables(ctx, 30*time.Second); err != nil {
			return nil, err
		}
		log.Info("dynamodb tables ready", zap.String("users", cfg.UsersTable), zap.String("turrets", cfg.TurretsTable))
	}
	return d, nil
}

// ProvideSigningKey fails if the ES256 key is missing: no auto-generation.
// The key comes from SSM when JWT_PRIVATE_KEY_SSM_PARAM is set (Lambda), else
// from JWT_PRIVATE_KEY_FILE. The same key signs user JWTs and controller
// leases, so a robot trusts one issuer key.
func ProvideSigningKey(ctx context.Context, cfg config.Config) (*ecdsa.PrivateKey, error) {
	if cfg.JWTPrivateKeySSMParam != "" {
		return loadKeySSM(ctx, cfg)
	}
	return auth.LoadPrivateKey(cfg.JWTPrivateKeyFile)
}

// ProvideTokens issues the user JWTs.
func ProvideTokens(key *ecdsa.PrivateKey, cfg config.Config) *auth.Tokens {
	return auth.NewTokens(key, cfg.JWTIssuer, cfg.JWTTTL)
}

// ProvideLeaseIssuer issues the controller leases (design.md §3.3).
func ProvideLeaseIssuer(key *ecdsa.PrivateKey, cfg config.Config) *lease.Issuer {
	return lease.NewIssuer(key, cfg.RTCLeaseIssuer, cfg.RTCLeaseTTL)
}

func loadKeySSM(ctx context.Context, cfg config.Config) (*ecdsa.PrivateKey, error) {
	awsCfg, err := awsconfig.LoadDefaultConfig(ctx, awsconfig.WithRegion(cfg.AWSRegion))
	if err != nil {
		return nil, err
	}
	return auth.LoadPrivateKeySSM(ctx, ssm.NewFromConfig(awsCfg), cfg.JWTPrivateKeySSMParam)
}

// ProvidePublisher selects the desired-state publisher (PUBLISHER): the
// MQTT connection (default) or the IoT Data Plane.
func ProvidePublisher(ctx context.Context, cfg config.Config, mq *mqtt.Client) (turrets.Publisher, error) {
	switch cfg.Publisher {
	case "", "mqtt":
		return mq, nil
	case "iot":
		return ProvideIoTPublisher(ctx, cfg)
	default:
		return nil, fmt.Errorf("PUBLISHER: unknown publisher %q (mqtt | iot)", cfg.Publisher)
	}
}

// ProvideIoTPublisher publishes through the IoT Data Plane at IOT_DATA_ENDPOINT.
func ProvideIoTPublisher(ctx context.Context, cfg config.Config) (*iot.Publisher, error) {
	c, err := iot.NewDataPlaneClient(ctx, cfg.AWSRegion, cfg.IoTDataEndpoint)
	if err != nil {
		return nil, err
	}
	return iot.NewPublisher(c), nil
}

func ProvideMQTTClient(cfg config.Config, log *zap.Logger) *mqtt.Client {
	return mqtt.New(mqtt.Options{
		BrokerURL: cfg.MQTTBrokerURL,
		Username:  cfg.MQTTUsername,
		Password:  cfg.MQTTPassword,
		ClientID:  cfg.MQTTClientID,
		Arena:     cfg.GameEnabled,
	}, log.Named("mqtt"))
}

// ProvideRtcPublisher selects the signaling transport: the MQTT connection
// (default) or the IoT Data Plane.
func ProvideRtcPublisher(ctx context.Context, cfg config.Config, mq *mqtt.Client) (rtc.Publisher, error) {
	switch cfg.Publisher {
	case "", "mqtt":
		return mq, nil
	case "iot":
		p, err := ProvideIoTPublisher(ctx, cfg)
		if err != nil {
			return nil, err
		}
		return p, nil
	default:
		return nil, fmt.Errorf("PUBLISHER: unknown publisher %q (mqtt | iot)", cfg.Publisher)
	}
}

// ProvideRtcService wires the real-time plane: leases + signaling relay.
func ProvideRtcService(ts *turrets.Service, li *lease.Issuer, pub rtc.Publisher, log *zap.Logger) *rtc.Service {
	return rtc.New(ts, li, pub, log.Named("rtc"))
}

// ProvideReferee is the referee source fed by the MQTT ingest path
// (arena/referee/hit).
func ProvideReferee(log *zap.Logger) *game.MQTTReferee {
	return game.NewMQTTReferee(log.Named("referee"))
}

// ProvideGameService builds the arena game service and runs its ticker
// until ctx is cancelled (or cleanup). nil when GAME_ENABLED=false: no
// /rooms routes, no rtc gating.
func ProvideGameService(ctx context.Context, cfg config.Config, ts *turrets.Service, users db.Users, rs *rtc.Service, ref *game.MQTTReferee, mq *mqtt.Client, log *zap.Logger) (*game.Service, func()) {
	if !cfg.GameEnabled {
		return nil, func() {}
	}
	gs := game.New(ts, users, ref, log.Named("game"))
	rs.SetMatchGate(gs)
	gs.SetMatchPublisher(matchPublisher{mq})
	gctx, cancel := context.WithCancel(ctx)
	go gs.Run(gctx)
	return gs, cancel
}

// MQTTIngest marks the started authority connection (subscribed, ingesting).
type MQTTIngest struct{}

func ProvideMQTTIngest(ctx context.Context, c *mqtt.Client, svc *turrets.Service, rs *rtc.Service, ref *game.MQTTReferee) (MQTTIngest, func(), error) {
	if err := c.Start(ctx, IngestHandler(svc, rs, ref)); err != nil {
		return MQTTIngest{}, nil, err
	}
	return MQTTIngest{}, c.Close, nil
}

// IngestHandler routes the server's MQTT subscriptions: the robot's
// signaling messages (turret/{id}/signal/out) go to the rtc service,
// referee hits to the game service's referee source, everything else is
// robot state.
func IngestHandler(svc *turrets.Service, rs *rtc.Service, ref *game.MQTTReferee) mqtt.Handler {
	return func(ctx context.Context, topic string, body []byte, retained bool) {
		if topic == game.RefereeHitTopic {
			if ref != nil && !retained { // a retained hit is a stale replay
				ref.Deliver(body)
			}
			return
		}
		if id, ok := signalTopicRobot(topic); ok {
			rs.FromRobot(id, body)
			return
		}
		svc.Ingest(ctx, topic, body, retained)
	}
}

// signalTopicRobot extracts the robot id from turret/{id}/signal/out.
func signalTopicRobot(topic string) (string, bool) {
	const suffix = "/signal/out"
	if len(topic) <= len(suffix) || topic[len(topic)-len(suffix):] != suffix {
		return "", false
	}
	id := topic[:len(topic)-len(suffix)]
	if !strings.HasPrefix(id, "turret/") {
		return "", false
	}
	return strings.TrimPrefix(id, "turret/"), true
}

// matchPublisher sends the arena scoreboard (game.MatchTopic) retained.
type matchPublisher struct{ c *mqtt.Client }

func (m matchPublisher) PublishMatch(ctx context.Context, body []byte) error {
	return m.c.Publish(ctx, game.MatchTopic, body, 1, true)
}
