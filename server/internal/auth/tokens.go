// Package auth issues and verifies ES256 user JWTs (design.md §3.6) and
// exposes the public key as a JWK Set.
package auth

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/sha256"
	"crypto/x509"
	"encoding/base64"
	"encoding/pem"
	"errors"
	"fmt"
	"os"
	"time"

	"github.com/golang-jwt/jwt/v5"
	"github.com/google/uuid"
)

// GenerateKeyPEM returns a new P-256 private key as PKCS#8 PEM.
func GenerateKeyPEM() ([]byte, error) {
	k, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		return nil, err
	}
	der, err := x509.MarshalPKCS8PrivateKey(k)
	if err != nil {
		return nil, err
	}
	return pem.EncodeToMemory(&pem.Block{Type: "PRIVATE KEY", Bytes: der}), nil
}

// LoadPrivateKey reads a P-256 key (PKCS#8 or SEC1 PEM). There is no
// fallback: the server refuses to start without a key.
func LoadPrivateKey(path string) (*ecdsa.PrivateKey, error) {
	if path == "" {
		return nil, errors.New("JWT_PRIVATE_KEY_FILE is not set")
	}
	b, err := os.ReadFile(path)
	if err != nil {
		return nil, fmt.Errorf("JWT private key: %w (dev: run `go run ./cmd/devinit`)", err)
	}
	return ParsePrivateKey(b)
}

func ParsePrivateKey(pemBytes []byte) (*ecdsa.PrivateKey, error) {
	blk, _ := pem.Decode(pemBytes)
	if blk == nil {
		return nil, errors.New("JWT private key: no PEM block")
	}
	var key any
	var err error
	switch blk.Type {
	case "PRIVATE KEY":
		key, err = x509.ParsePKCS8PrivateKey(blk.Bytes)
	case "EC PRIVATE KEY":
		key, err = x509.ParseECPrivateKey(blk.Bytes)
	default:
		return nil, fmt.Errorf("JWT private key: unsupported PEM type %q", blk.Type)
	}
	if err != nil {
		return nil, fmt.Errorf("JWT private key: %w", err)
	}
	ec, ok := key.(*ecdsa.PrivateKey)
	if !ok || ec.Curve != elliptic.P256() {
		return nil, errors.New("JWT private key: must be an EC P-256 key (ES256)")
	}
	return ec, nil
}

// Tokens signs and verifies user JWTs.
type Tokens struct {
	key    *ecdsa.PrivateKey
	kid    string
	jwk    map[string]string
	issuer string
	ttl    time.Duration
	now    func() time.Time
}

func NewTokens(key *ecdsa.PrivateKey, issuer string, ttl time.Duration) *Tokens {
	x, y := coords(&key.PublicKey)
	kid := Thumbprint(&key.PublicKey)
	return &Tokens{
		key: key, kid: kid, issuer: issuer, ttl: ttl, now: time.Now,
		jwk: map[string]string{"kty": "EC", "crv": "P-256", "x": x, "y": y, "kid": kid, "alg": "ES256", "use": "sig"},
	}
}

// Thumbprint is the RFC 7638 JWK thumbprint of a P-256 key: the "kid" of
// every token this server signs (user JWTs and controller leases alike).
func Thumbprint(pub *ecdsa.PublicKey) string {
	x, y := coords(pub)
	// SHA-256 over the required members in lexical order.
	sum := sha256.Sum256(fmt.Appendf(nil, `{"crv":"P-256","kty":"EC","x":"%s","y":"%s"}`, x, y))
	return base64.RawURLEncoding.EncodeToString(sum[:])
}

func coords(pub *ecdsa.PublicKey) (x, y string) {
	b, _ := pub.Bytes() // uncompressed: 0x04 || X(32) || Y(32)
	return base64.RawURLEncoding.EncodeToString(b[1:33]), base64.RawURLEncoding.EncodeToString(b[33:65])
}

// TTL is the token lifetime.
func (t *Tokens) TTL() time.Duration { return t.ttl }

// Issue returns a signed token for userID.
func (t *Tokens) Issue(userID string) (string, error) {
	now := t.now()
	tok := jwt.NewWithClaims(jwt.SigningMethodES256, jwt.RegisteredClaims{
		Issuer:    t.issuer,
		Subject:   userID,
		IssuedAt:  jwt.NewNumericDate(now),
		ExpiresAt: jwt.NewNumericDate(now.Add(t.ttl)),
		ID:        uuid.NewString(),
	})
	tok.Header["kid"] = t.kid
	return tok.SignedString(t.key)
}

// Verify checks signature, alg, kid, issuer and expiry; returns the user id.
func (t *Tokens) Verify(token string) (string, error) {
	var claims jwt.RegisteredClaims
	_, err := jwt.ParseWithClaims(token, &claims, func(tok *jwt.Token) (any, error) {
		if kid, _ := tok.Header["kid"].(string); kid != t.kid {
			return nil, errors.New("unknown kid")
		}
		return &t.key.PublicKey, nil
	},
		jwt.WithValidMethods([]string{jwt.SigningMethodES256.Alg()}),
		jwt.WithIssuer(t.issuer),
		jwt.WithExpirationRequired(),
		jwt.WithTimeFunc(t.now),
	)
	if err != nil {
		return "", err
	}
	if claims.Subject == "" {
		return "", errors.New("missing sub")
	}
	return claims.Subject, nil
}

// JWKS returns the JWK Set document.
func (t *Tokens) JWKS() map[string]any {
	return map[string]any{"keys": []map[string]string{t.jwk}}
}
