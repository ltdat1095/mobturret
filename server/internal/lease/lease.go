// Package lease issues and verifies the controller lease (design.md §3.3,
// ARENA.md §5): a short-lived ES256 token that says who may drive a robot.
//
// The authority (this server in standalone mode, the edge in an arena)
// signs it; the robot verifies the signature locally against its trusted
// issuer keys, so no round-trip is needed when the lease expires.
package lease

import (
	"crypto/ecdsa"
	"errors"
	"fmt"
	"time"

	"github.com/golang-jwt/jwt/v5"

	"mobturret/server/internal/auth"
)

// Claims is the claim set of a lease (contracts/rtc/lease.schema.json).
type Claims struct {
	RobotID    string `json:"robot_id"`
	Controller string `json:"controller"`
	MatchID    string `json:"match_id,omitempty"`
	Issuer     string `json:"iss"`
	ExpiresAt  int64  `json:"exp"`
	Seq        int64  `json:"seq"`
}

// jwt.Claims: the lease uses "exp" and "iss" like a registered token, the
// rest is MobTurret-specific.
func (c Claims) GetExpirationTime() (*jwt.NumericDate, error) {
	return jwt.NewNumericDate(time.Unix(c.ExpiresAt, 0)), nil
}

func (c Claims) GetIssuedAt() (*jwt.NumericDate, error)  { return nil, nil }
func (c Claims) GetNotBefore() (*jwt.NumericDate, error) { return nil, nil }
func (c Claims) GetIssuer() (string, error)              { return c.Issuer, nil }
func (c Claims) GetSubject() (string, error)             { return c.Controller, nil }
func (c Claims) GetAudience() (jwt.ClaimStrings, error)  { return nil, nil }

// Issuer signs leases with the same ES256 key as the user tokens: the robot
// only has to trust one issuer key (the JWKS the server already publishes).
type Issuer struct {
	key *ecdsa.PrivateKey
	kid string
	iss string
	ttl time.Duration
	now func() time.Time
	seq func() int64
}

// NewIssuer returns an issuer with the given TTL. seq is a monotonic
// counter shared by all leases: the robot ignores a lease whose seq is not
// newer than the one it holds.
func NewIssuer(key *ecdsa.PrivateKey, iss string, ttl time.Duration) *Issuer {
	return &Issuer{
		key: key,
		kid: auth.Thumbprint(&key.PublicKey),
		iss: iss,
		ttl: ttl,
		now: time.Now,
		seq: func() int64 { return time.Now().UnixNano() },
	}
}

// TTL is the lease lifetime.
func (i *Issuer) TTL() time.Duration { return i.ttl }

// Issue signs a lease for robotID. controller is "user:<id>", "guest:<id>"
// or "ai" (ARENA.md §5).
func (i *Issuer) Issue(robotID, controller string) (string, Claims, error) {
	now := i.now()
	c := Claims{
		RobotID:    robotID,
		Controller: controller,
		Issuer:     i.iss,
		ExpiresAt:  now.Add(i.ttl).Unix(),
		Seq:        i.seq(),
	}
	tok := jwt.NewWithClaims(jwt.SigningMethodES256, c)
	tok.Header["kid"] = i.kid
	s, err := tok.SignedString(i.key)
	if err != nil {
		return "", Claims{}, err
	}
	return s, c, nil
}

// Verify checks the signature, algorithm, issuer and expiry, and returns the
// claims. The robot-side check is stricter (it also compares robot_id and
// seq); this is the server checking its own token.
func (i *Issuer) Verify(token string) (Claims, error) {
	var c Claims
	_, err := jwt.ParseWithClaims(token, &c, func(tok *jwt.Token) (any, error) {
		if kid, _ := tok.Header["kid"].(string); kid != i.kid {
			return nil, errors.New("unknown kid")
		}
		return &i.key.PublicKey, nil
	},
		jwt.WithValidMethods([]string{jwt.SigningMethodES256.Alg()}),
		jwt.WithIssuer(i.iss),
		jwt.WithExpirationRequired(),
		jwt.WithTimeFunc(i.now),
	)
	if err != nil {
		return Claims{}, err
	}
	if c.RobotID == "" || c.Controller == "" || c.Seq <= 0 {
		return Claims{}, fmt.Errorf("lease: incomplete claims")
	}
	return c, nil
}
