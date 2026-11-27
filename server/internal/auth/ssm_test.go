package auth

import (
	"context"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/x509"
	"encoding/pem"
	"strings"
	"testing"
	"time"

	"github.com/aws/aws-sdk-go-v2/aws"
	"github.com/aws/aws-sdk-go-v2/service/ssm"
	"github.com/aws/aws-sdk-go-v2/service/ssm/types"
)

type fakeSSM struct {
	value string
	in    *ssm.GetParameterInput
}

func (f *fakeSSM) GetParameter(_ context.Context, in *ssm.GetParameterInput, _ ...func(*ssm.Options)) (*ssm.GetParameterOutput, error) {
	f.in = in
	return &ssm.GetParameterOutput{Parameter: &types.Parameter{Value: aws.String(f.value)}}, nil
}

func TestLoadPrivateKeySSM(t *testing.T) {
	pemBytes, err := GenerateKeyPEM()
	if err != nil {
		t.Fatal(err)
	}
	f := &fakeSSM{value: string(pemBytes)}
	key, err := LoadPrivateKeySSM(context.Background(), f, "/mobturret/dev/jwt_es256_pem")
	if err != nil {
		t.Fatal(err)
	}
	if *f.in.Name != "/mobturret/dev/jwt_es256_pem" || !*f.in.WithDecryption {
		t.Fatalf("GetParameter input = %+v", f.in)
	}
	// Same key as the file path gives the same kid.
	fileKey, _ := ParsePrivateKey(pemBytes)
	if NewTokens(key, "i", time.Hour).kid != NewTokens(fileKey, "i", time.Hour).kid {
		t.Fatal("kid differs between SSM and file key")
	}
}

func TestLoadPrivateKeySSMRejectsNonP256(t *testing.T) {
	k, _ := ecdsa.GenerateKey(elliptic.P384(), rand.Reader)
	der, _ := x509.MarshalPKCS8PrivateKey(k)
	f := &fakeSSM{value: string(pem.EncodeToMemory(&pem.Block{Type: "PRIVATE KEY", Bytes: der}))}
	_, err := LoadPrivateKeySSM(context.Background(), f, "p")
	if err == nil || !strings.Contains(err.Error(), "P-256") {
		t.Fatalf("err = %v, want P-256 error", err)
	}
}
