package auth

import (
	"context"
	"crypto/ecdsa"
	"fmt"

	"github.com/aws/aws-sdk-go-v2/aws"
	"github.com/aws/aws-sdk-go-v2/service/ssm"
)

// SSMGetter is the part of the SSM client used to read the signing key.
type SSMGetter interface {
	GetParameter(ctx context.Context, in *ssm.GetParameterInput, opts ...func(*ssm.Options)) (*ssm.GetParameterOutput, error)
}

// LoadPrivateKeySSM reads the P-256 PEM from an SSM Parameter Store
// SecureString (Lambda). Same validation as LoadPrivateKey.
func LoadPrivateKeySSM(ctx context.Context, c SSMGetter, name string) (*ecdsa.PrivateKey, error) {
	out, err := c.GetParameter(ctx, &ssm.GetParameterInput{Name: aws.String(name), WithDecryption: aws.Bool(true)})
	if err != nil {
		return nil, fmt.Errorf("JWT private key from SSM %s: %w", name, err)
	}
	if out.Parameter == nil || out.Parameter.Value == nil {
		return nil, fmt.Errorf("JWT private key from SSM %s: empty parameter", name)
	}
	return ParsePrivateKey([]byte(*out.Parameter.Value))
}
