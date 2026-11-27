package iot

import (
	"context"
	"testing"

	"github.com/aws/aws-sdk-go-v2/service/iotdataplane"

	"mobturret/server/internal/contracttest"
	"mobturret/server/internal/payload"
)

type fakeDataPlane struct{ in []*iotdataplane.PublishInput }

func (f *fakeDataPlane) Publish(_ context.Context, in *iotdataplane.PublishInput, _ ...func(*iotdataplane.Options)) (*iotdataplane.PublishOutput, error) {
	f.in = append(f.in, in)
	return &iotdataplane.PublishOutput{}, nil
}

func TestPublishDesired(t *testing.T) {
	ct := contracttest.Load(t)
	f := &fakeDataPlane{}
	id := "0b0e7a52-3f0c-4c8e-9d2a-7f1f6c1d2e3f"
	d := payload.Desired{V: 1, Version: 7, IssuedAtMs: 1, Mode: payload.ModeAuto, Armed: true}
	if err := NewPublisher(f).PublishDesired(context.Background(), id, d); err != nil {
		t.Fatal(err)
	}
	if len(f.in) != 1 {
		t.Fatalf("%d publishes", len(f.in))
	}
	in := f.in[0]
	if *in.Topic != "turret/"+id+"/state/desired" || in.Qos != 1 || !in.Retain {
		t.Fatalf("topic %q qos %d retain %v", *in.Topic, in.Qos, in.Retain)
	}
	ct.RequireMQTT(t, "state-desired.schema.json", in.Payload)
}
