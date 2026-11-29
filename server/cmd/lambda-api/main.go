// Command lambda-api serves the REST API (the same Gin engine as cmd/server)
// on AWS Lambda behind an API Gateway HTTP API ($default route, payload
// format 2.0). CORS stays in Gin: preflight OPTIONS requests reach the
// Lambda through $default. Desired documents are published through the IoT
// Data Plane (PUBLISHER=iot); there is no MQTT connection.
//
// Build: GOOS=linux GOARCH=arm64 CGO_ENABLED=0 go build -tags lambda.norpc -o bootstrap ./cmd/lambda-api
package main

import (
	"context"
	"fmt"
	"os"

	"github.com/aws/aws-lambda-go/events"
	"github.com/aws/aws-lambda-go/lambda"
	ginadapter "github.com/awslabs/aws-lambda-go-api-proxy/gin"
	"github.com/gin-gonic/gin"

	"mobturret/server/internal/handlers"
	"mobturret/server/internal/turrets"
	appwire "mobturret/server/internal/wire"
)

func main() {
	engine, err := newEngine(context.Background())
	if err != nil {
		fmt.Fprintln(os.Stderr, "lambda-api:", err)
		os.Exit(1)
	}
	lambda.Start(handler(engine))
}

func newEngine(ctx context.Context) (*gin.Engine, error) {
	cfg, err := appwire.ProvideConfig()
	if err != nil {
		return nil, err
	}
	if cfg.Publisher != "iot" {
		return nil, fmt.Errorf("PUBLISHER=%q: lambda-api has no MQTT connection, set PUBLISHER=iot", cfg.Publisher)
	}
	log, _, err := appwire.ProvideLogger(cfg)
	if err != nil {
		return nil, err
	}
	repo, err := appwire.ProvideDynamo(ctx, cfg, log)
	if err != nil {
		return nil, err
	}
	key, err := appwire.ProvideSigningKey(ctx, cfg)
	if err != nil {
		return nil, err
	}
	tokens := appwire.ProvideTokens(key, cfg)
	pub, err := appwire.ProvideIoTPublisher(ctx, cfg)
	if err != nil {
		return nil, err
	}
	svc := turrets.NewService(repo, pub, log)
	leases := appwire.ProvideLeaseIssuer(key, cfg)
	rtcSvc := appwire.ProvideRtcService(svc, leases, pub, log)
	// No game service: arena rooms live on the edge server (one process,
	// in-memory rooms, local referee over MQTT), never on Lambda. /rooms is
	// therefore 404 here.
	return appwire.NewEngine(cfg, log, handlers.New(repo, tokens, svc, rtcSvc, nil)), nil
}

func handler(engine *gin.Engine) func(context.Context, events.APIGatewayV2HTTPRequest) (events.APIGatewayV2HTTPResponse, error) {
	return ginadapter.NewV2(engine).ProxyWithContext
}
