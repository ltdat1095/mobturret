// Package wire holds the Wire provider set for cmd/server
// (`wire ./cmd/server` regenerates cmd/server/wire_gen.go).
package wire

import (
	"context"
	"crypto/ecdsa"
	"fmt"
	"time"

	awsconfig "github.com/aws/aws-sdk-go-v2/config"
	"github.com/aws/aws-sdk-go-v2/service/ssm"
	gw "github.com/google/wire"
	"go.uber.org/zap"

	"mobturret/server/internal/auth"
	"mobturret/server/internal/config"
	"mobturret/server/internal/db"
	"mobturret/server/internal/handlers"
	"mobturret/server/internal/iot"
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
	ProvidePublisher,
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

// ProvideTokens fails if the ES256 key is missing: no auto-generation. The
// key comes from SSM when JWT_PRIVATE_KEY_SSM_PARAM is set (Lambda), else
// from JWT_PRIVATE_KEY_FILE.
func ProvideTokens(ctx context.Context, cfg config.Config) (*auth.Tokens, error) {
	var key *ecdsa.PrivateKey
	var err error
	if cfg.JWTPrivateKeySSMParam != "" {
		key, err = loadKeySSM(ctx, cfg)
	} else {
		key, err = auth.LoadPrivateKey(cfg.JWTPrivateKeyFile)
	}
	if err != nil {
		return nil, err
	}
	return auth.NewTokens(key, cfg.JWTIssuer, cfg.JWTTTL), nil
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
