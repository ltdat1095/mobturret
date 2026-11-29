// Package iot publishes desired documents through the AWS IoT Data Plane
// (Phase 2): same topic, payload, QoS 1 and retain flag as the Mosquitto
// path in internal/mqtt.
package iot

import (
	"context"
	"encoding/json"
	"fmt"

	"github.com/aws/aws-sdk-go-v2/aws"
	awsconfig "github.com/aws/aws-sdk-go-v2/config"
	"github.com/aws/aws-sdk-go-v2/service/iotdataplane"

	"mobturret/server/internal/payload"
)

// DataPlane is the part of the IoT Data Plane client the publisher uses.
type DataPlane interface {
	Publish(ctx context.Context, in *iotdataplane.PublishInput, opts ...func(*iotdataplane.Options)) (*iotdataplane.PublishOutput, error)
}

// NewDataPlaneClient returns a client for endpoint
// (https://<prefix>-ats.iot.<region>.amazonaws.com).
func NewDataPlaneClient(ctx context.Context, region, endpoint string) (*iotdataplane.Client, error) {
	if endpoint == "" {
		return nil, fmt.Errorf("IOT_DATA_ENDPOINT is not set")
	}
	cfg, err := awsconfig.LoadDefaultConfig(ctx, awsconfig.WithRegion(region))
	if err != nil {
		return nil, err
	}
	return iotdataplane.NewFromConfig(cfg, func(o *iotdataplane.Options) {
		o.BaseEndpoint = aws.String(endpoint)
	}), nil
}

// Publisher implements turrets.Publisher on IoT Core.
type Publisher struct{ c DataPlane }

func NewPublisher(c DataPlane) *Publisher { return &Publisher{c: c} }

// PublishDesired publishes the full desired document, QoS 1, retained.
func (p *Publisher) PublishDesired(ctx context.Context, robotID string, d payload.Desired) error {
	body, err := json.Marshal(d)
	if err != nil {
		return err
	}
	_, err = p.c.Publish(ctx, &iotdataplane.PublishInput{
		Topic:   aws.String(payload.DesiredTopic(robotID)),
		Qos:     1,
		Retain:  true,
		Payload: body,
	})
	if err != nil {
		return fmt.Errorf("publish desired: %w", err)
	}
	return nil
}

// PublishSignal relays one WebRTC signaling message to the robot
// (turret/{id}/signal/in), QoS 1, not retained.
func (p *Publisher) PublishSignal(ctx context.Context, robotID string, body []byte) error {
	_, err := p.c.Publish(ctx, &iotdataplane.PublishInput{
		Topic:   aws.String("turret/" + robotID + "/signal/in"),
		Qos:     1,
		Retain:  false,
		Payload: body,
	})
	if err != nil {
		return fmt.Errorf("publish signal: %w", err)
	}
	return nil
}
