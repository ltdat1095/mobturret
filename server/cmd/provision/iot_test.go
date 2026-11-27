package main

import (
	"bytes"
	"context"
	"errors"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"github.com/aws/aws-sdk-go-v2/aws"
	awsiot "github.com/aws/aws-sdk-go-v2/service/iot"
	"github.com/aws/aws-sdk-go-v2/service/iot/types"
	"go.uber.org/zap"

	"mobturret/server/internal/db/memdb"
	"mobturret/server/internal/payload"
	"mobturret/server/internal/turrets"
)

const certARN = "arn:aws:iot:ap-southeast-1:123456789012:cert/abc"

type fakeIoT struct {
	calls     []string
	failOn    string
	thing     string
	policy    string
	target    string
	principal string
}

func (f *fakeIoT) call(name string) error {
	f.calls = append(f.calls, name)
	if f.failOn == name {
		return errors.New("AccessDenied")
	}
	return nil
}

func (f *fakeIoT) DescribeEndpoint(_ context.Context, in *awsiot.DescribeEndpointInput, _ ...func(*awsiot.Options)) (*awsiot.DescribeEndpointOutput, error) {
	if aws.ToString(in.EndpointType) != "iot:Data-ATS" {
		return nil, errors.New("wrong endpoint type")
	}
	return &awsiot.DescribeEndpointOutput{EndpointAddress: aws.String("xxxx-ats.iot.ap-southeast-1.amazonaws.com")}, f.call("DescribeEndpoint")
}

func (f *fakeIoT) CreateThing(_ context.Context, in *awsiot.CreateThingInput, _ ...func(*awsiot.Options)) (*awsiot.CreateThingOutput, error) {
	f.thing = aws.ToString(in.ThingName)
	return &awsiot.CreateThingOutput{ThingName: in.ThingName}, f.call("CreateThing")
}

func (f *fakeIoT) CreateKeysAndCertificate(_ context.Context, in *awsiot.CreateKeysAndCertificateInput, _ ...func(*awsiot.Options)) (*awsiot.CreateKeysAndCertificateOutput, error) {
	if !in.SetAsActive {
		return nil, errors.New("certificate not active")
	}
	return &awsiot.CreateKeysAndCertificateOutput{
		CertificateArn: aws.String(certARN),
		CertificatePem: aws.String("-----BEGIN CERTIFICATE-----\nfake\n-----END CERTIFICATE-----\n"),
		KeyPair:        &types.KeyPair{PrivateKey: aws.String("-----BEGIN RSA PRIVATE KEY-----\nfake\n-----END RSA PRIVATE KEY-----\n")},
	}, f.call("CreateKeysAndCertificate")
}

func (f *fakeIoT) AttachPolicy(_ context.Context, in *awsiot.AttachPolicyInput, _ ...func(*awsiot.Options)) (*awsiot.AttachPolicyOutput, error) {
	f.policy, f.target = aws.ToString(in.PolicyName), aws.ToString(in.Target)
	return &awsiot.AttachPolicyOutput{}, f.call("AttachPolicy")
}

func (f *fakeIoT) AttachThingPrincipal(_ context.Context, in *awsiot.AttachThingPrincipalInput, _ ...func(*awsiot.Options)) (*awsiot.AttachThingPrincipalOutput, error) {
	if aws.ToString(in.ThingName) != f.thing {
		return nil, errors.New("wrong thing")
	}
	f.principal = aws.ToString(in.Principal)
	return &awsiot.AttachThingPrincipalOutput{}, f.call("AttachThingPrincipal")
}

type fakePub struct {
	endpoint string
	got      []payload.Desired
}

func (p *fakePub) PublishDesired(_ context.Context, _ string, d payload.Desired) error {
	p.got = append(p.got, d)
	return nil
}

func newProvisioner(t *testing.T, api *fakeIoT) (iotProvisioner, *memdb.Memory, *fakePub) {
	t.Helper()
	t.Chdir(t.TempDir())
	repo, pub := memdb.New(), &fakePub{}
	return iotProvisioner{
		api:  api,
		repo: repo,
		newPub: func(_ context.Context, endpoint string) (turrets.Publisher, error) {
			pub.endpoint = endpoint
			return pub, nil
		},
		log:        zap.NewNop(),
		secretsDir: filepath.Join("secrets", "robots"),
	}, repo, pub
}

func parseLines(out string) map[string]string {
	kv := map[string]string{}
	for _, l := range strings.Split(strings.TrimSpace(out), "\n") {
		k, v, _ := strings.Cut(l, "=")
		kv[k] = v
	}
	return kv
}

func TestProvisionIoT(t *testing.T) {
	api := &fakeIoT{}
	p, repo, pub := newProvisioner(t, api)
	var out bytes.Buffer
	if err := p.run(context.Background(), &out, "SN-1", "mobturret-dev-robot", ""); err != nil {
		t.Fatal(err)
	}
	kv := parseLines(out.String())
	id := kv["ROBOT_ID"]
	want := map[string]string{
		"BROKER_URL":     "ssl://xxxx-ats.iot.ap-southeast-1.amazonaws.com:8883",
		"MQTT_CERT_FILE": "server/secrets/robots/" + id + "/cert.pem",
		"MQTT_KEY_FILE":  "server/secrets/robots/" + id + "/key.pem",
	}
	for k, v := range want {
		if kv[k] != v {
			t.Errorf("%s=%q, want %q", k, kv[k], v)
		}
	}
	if len(kv) != 6 || kv["CLAIM_CODE"] == "" || !strings.HasPrefix(kv["CLAIM_QR"], `'{"claim_code":`) {
		t.Errorf("output:\n%s", out.String())
	}

	wantCalls := "DescribeEndpoint CreateThing CreateKeysAndCertificate AttachPolicy AttachThingPrincipal"
	if got := strings.Join(api.calls, " "); got != wantCalls {
		t.Errorf("calls %q, want %q", got, wantCalls)
	}
	if api.thing != id || api.policy != "mobturret-dev-robot" || api.target != certARN || api.principal != certARN {
		t.Errorf("thing %q policy %q target %q principal %q", api.thing, api.policy, api.target, api.principal)
	}

	for _, f := range []string{"cert.pem", "key.pem"} {
		b, err := os.ReadFile(filepath.Join("secrets", "robots", id, f))
		if err != nil || !bytes.Contains(b, []byte("fake")) {
			t.Errorf("%s: %v %q", f, err, b)
		}
	}

	// Turrets item as without --iot; desired v1 published via the IoT
	// endpoint from DescribeEndpoint.
	tur, err := repo.GetTurret(context.Background(), id)
	if err != nil || tur.HWSerial != "SN-1" || tur.Status != payload.StatusOffline || tur.ClaimCodeHash != turrets.HashClaimCode(kv["CLAIM_CODE"]) {
		t.Fatalf("turret %+v, %v", tur, err)
	}
	if pub.endpoint != "https://xxxx-ats.iot.ap-southeast-1.amazonaws.com" || len(pub.got) != 1 || pub.got[0].Version != 1 {
		t.Errorf("publish endpoint %q desired %+v", pub.endpoint, pub.got)
	}
}

func TestProvisionIoTExplicitEndpoint(t *testing.T) {
	p, _, pub := newProvisioner(t, &fakeIoT{})
	if err := p.run(context.Background(), &bytes.Buffer{}, "", "pol", "https://custom.example"); err != nil {
		t.Fatal(err)
	}
	if pub.endpoint != "https://custom.example" {
		t.Errorf("endpoint %q", pub.endpoint)
	}
}

// A failed attach still prints the claim code (shown only once) and keeps
// the private key on disk.
func TestProvisionIoTAttachFails(t *testing.T) {
	api := &fakeIoT{failOn: "AttachPolicy"}
	p, _, _ := newProvisioner(t, api)
	var out bytes.Buffer
	err := p.run(context.Background(), &out, "", "pol", "")
	if err == nil || !strings.Contains(err.Error(), "AccessDenied") {
		t.Fatalf("err = %v", err)
	}
	kv := parseLines(out.String())
	if kv["CLAIM_CODE"] == "" || kv["BROKER_URL"] != "" {
		t.Errorf("output:\n%s", out.String())
	}
	if _, err := os.Stat(filepath.Join("secrets", "robots", kv["ROBOT_ID"], "key.pem")); err != nil {
		t.Error(err)
	}
}

func TestProvisionIoTNeedsPolicy(t *testing.T) {
	api := &fakeIoT{}
	p, _, _ := newProvisioner(t, api)
	if err := p.run(context.Background(), &bytes.Buffer{}, "", "", ""); err == nil || len(api.calls) != 0 {
		t.Fatalf("err %v calls %v", err, api.calls)
	}
}
