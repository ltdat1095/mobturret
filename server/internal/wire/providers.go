// Package wire holds the Wire provider set for cmd/server
// (`wire ./cmd/server` regenerates cmd/server/wire_gen.go).
package wire

import (
	"context"
	"time"

	gw "github.com/google/wire"
	"go.uber.org/zap"

	"mobturret/server/internal/auth"
	"mobturret/server/internal/config"
	"mobturret/server/internal/db"
	"mobturret/server/internal/handlers"
	"mobturret/server/internal/logger"
	"mobturret/server/internal/mqtt"
	"mobturret/server/internal/turrets"
)

// ServerSet builds an *App from a context.
var ServerSet = gw.NewSet(
	ProvideConfig,
	ProvideLogger,
	ProvideDynamo,
	gw.Bind(new(db.Users), new(*db.Dynamo)),
	gw.Bind(new(db.Turrets), new(*db.Dynamo)),
	ProvideTokens,
	ProvideMQTTClient,
	gw.Bind(new(turrets.Publisher), new(*mqtt.Client)),
	turrets.NewService,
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

// ProvideTokens fails if the ES256 key is missing: no auto-generation.
func ProvideTokens(cfg config.Config) (*auth.Tokens, error) {
	key, err := auth.LoadPrivateKey(cfg.JWTPrivateKeyFile)
	if err != nil {
		return nil, err
	}
	return auth.NewTokens(key, cfg.JWTIssuer, cfg.JWTTTL), nil
}

func ProvideMQTTClient(cfg config.Config, log *zap.Logger) *mqtt.Client {
	return mqtt.New(mqtt.Options{
		BrokerURL: cfg.MQTTBrokerURL,
		Username:  cfg.MQTTUsername,
		Password:  cfg.MQTTPassword,
		ClientID:  cfg.MQTTClientID,
	}, log.Named("mqtt"))
}

// MQTTIngest marks the started authority connection (subscribed, ingesting).
type MQTTIngest struct{}

func ProvideMQTTIngest(ctx context.Context, c *mqtt.Client, svc *turrets.Service) (MQTTIngest, func(), error) {
	if err := c.Start(ctx, svc.Ingest); err != nil {
		return MQTTIngest{}, nil, err
	}
	return MQTTIngest{}, c.Close, nil
}
