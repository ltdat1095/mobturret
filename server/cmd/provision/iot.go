package main

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"

	"github.com/aws/aws-sdk-go-v2/aws"
	awsiot "github.com/aws/aws-sdk-go-v2/service/iot"
	"go.uber.org/zap"

	"mobturret/server/internal/db"
	"mobturret/server/internal/turrets"
)

// iotAPI is the part of the IoT control-plane client provisioning uses.
type iotAPI interface {
	DescribeEndpoint(ctx context.Context, in *awsiot.DescribeEndpointInput, opts ...func(*awsiot.Options)) (*awsiot.DescribeEndpointOutput, error)
	CreateThing(ctx context.Context, in *awsiot.CreateThingInput, opts ...func(*awsiot.Options)) (*awsiot.CreateThingOutput, error)
	CreateKeysAndCertificate(ctx context.Context, in *awsiot.CreateKeysAndCertificateInput, opts ...func(*awsiot.Options)) (*awsiot.CreateKeysAndCertificateOutput, error)
	AttachPolicy(ctx context.Context, in *awsiot.AttachPolicyInput, opts ...func(*awsiot.Options)) (*awsiot.AttachPolicyOutput, error)
	AttachThingPrincipal(ctx context.Context, in *awsiot.AttachThingPrincipalInput, opts ...func(*awsiot.Options)) (*awsiot.AttachThingPrincipalOutput, error)
}

// iotProvisioner registers a robot on IoT Core (PLAN.md P2-M3): the Turrets
// item + claim code as without --iot, then thing <robot_id> with a new
// active certificate, the robot policy attached to the certificate and the
// certificate attached to the thing. The initial desired document goes out
// through the IoT Data Plane.
type iotProvisioner struct {
	api        iotAPI
	repo       db.Turrets
	newPub     func(ctx context.Context, endpoint string) (turrets.Publisher, error)
	log        *zap.Logger
	secretsDir string // cert/key go to <secretsDir>/<robot_id>/, relative to server/
}

func (p iotProvisioner) run(ctx context.Context, out io.Writer, hwSerial, policy, dataEndpoint string) error {
	if policy == "" {
		return errors.New("--iot needs the robot policy name (--iot-policy or IOT_ROBOT_POLICY, e.g. mobturret-dev-robot)")
	}
	ep, err := p.api.DescribeEndpoint(ctx, &awsiot.DescribeEndpointInput{EndpointType: aws.String("iot:Data-ATS")})
	if err != nil {
		return fmt.Errorf("describe IoT endpoint: %w", err)
	}
	host := aws.ToString(ep.EndpointAddress)
	if dataEndpoint == "" {
		dataEndpoint = "https://" + host
	}
	pub, err := p.newPub(ctx, dataEndpoint)
	if err != nil {
		return err
	}
	r, err := turrets.NewService(p.repo, pub, p.log).Provision(ctx, hwSerial)
	if err != nil {
		return err
	}

	certFile, keyFile, credErr := p.register(ctx, r.RobotID, policy)
	// Print even on a credential error: the robot exists and its claim code
	// is shown only once.
	qr, err := json.Marshal(map[string]string{"robot_id": r.RobotID, "claim_code": r.ClaimCode})
	if err != nil {
		return err
	}
	fmt.Fprintf(out, "ROBOT_ID=%s\nCLAIM_CODE=%s\nCLAIM_QR='%s'\n", r.RobotID, r.ClaimCode, qr)
	if credErr != nil {
		return fmt.Errorf("IoT credentials not complete for thing %s: %w", r.RobotID, credErr)
	}
	fmt.Fprintf(out, "BROKER_URL=ssl://%s:8883\nMQTT_CERT_FILE=%s\nMQTT_KEY_FILE=%s\n",
		host, repoPath(certFile), repoPath(keyFile))
	return nil
}

// register creates the thing and its certificate and writes cert.pem +
// key.pem (the private key is returned only once, so it is written before
// the attach calls).
func (p iotProvisioner) register(ctx context.Context, robotID, policy string) (certFile, keyFile string, err error) {
	if _, err = p.api.CreateThing(ctx, &awsiot.CreateThingInput{ThingName: aws.String(robotID)}); err != nil {
		return "", "", fmt.Errorf("create thing: %w", err)
	}
	kc, err := p.api.CreateKeysAndCertificate(ctx, &awsiot.CreateKeysAndCertificateInput{SetAsActive: true})
	if err != nil {
		return "", "", fmt.Errorf("create certificate: %w", err)
	}
	if kc.KeyPair == nil || kc.CertificateArn == nil {
		return "", "", errors.New("create certificate: incomplete response")
	}
	dir := filepath.Join(p.secretsDir, robotID)
	certFile, keyFile = filepath.Join(dir, "cert.pem"), filepath.Join(dir, "key.pem")
	if err = os.MkdirAll(dir, 0o700); err != nil {
		return "", "", err
	}
	if err = os.WriteFile(certFile, []byte(aws.ToString(kc.CertificatePem)), 0o600); err != nil {
		return "", "", err
	}
	if err = os.WriteFile(keyFile, []byte(aws.ToString(kc.KeyPair.PrivateKey)), 0o600); err != nil {
		return "", "", err
	}
	if _, err = p.api.AttachPolicy(ctx, &awsiot.AttachPolicyInput{PolicyName: aws.String(policy), Target: kc.CertificateArn}); err != nil {
		return "", "", fmt.Errorf("attach policy %s (cert in %s): %w", policy, dir, err)
	}
	if _, err = p.api.AttachThingPrincipal(ctx, &awsiot.AttachThingPrincipalInput{ThingName: aws.String(robotID), Principal: kc.CertificateArn}); err != nil {
		return "", "", fmt.Errorf("attach certificate to thing (cert in %s): %w", dir, err)
	}
	return certFile, keyFile, nil
}

// repoPath turns a path relative to server/ into one relative to the repo root.
func repoPath(p string) string { return "server/" + filepath.ToSlash(p) }
