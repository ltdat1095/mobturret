package auth

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"encoding/base64"
	"math/big"
	"strings"
	"testing"
	"time"

	"github.com/golang-jwt/jwt/v5"
)

func newTokens(t *testing.T) *Tokens {
	t.Helper()
	pemBytes, err := GenerateKeyPEM()
	if err != nil {
		t.Fatal(err)
	}
	key, err := ParsePrivateKey(pemBytes)
	if err != nil {
		t.Fatal(err)
	}
	return NewTokens(key, "test-iss", 24*time.Hour)
}

func TestIssueVerify(t *testing.T) {
	tk := newTokens(t)
	tok, err := tk.Issue("user-1")
	if err != nil {
		t.Fatal(err)
	}
	sub, err := tk.Verify(tok)
	if err != nil || sub != "user-1" {
		t.Fatalf("Verify = %q, %v", sub, err)
	}

	parsed, _, _ := jwt.NewParser().ParseUnverified(tok, &jwt.RegisteredClaims{})
	if parsed.Header["alg"] != "ES256" || parsed.Header["kid"] != tk.kid {
		t.Errorf("header = %v", parsed.Header)
	}
	exp, _ := parsed.Claims.GetExpirationTime()
	iat, _ := parsed.Claims.GetIssuedAt()
	if exp.Sub(iat.Time) != 24*time.Hour {
		t.Errorf("ttl = %v", exp.Sub(iat.Time))
	}
}

func TestVerifyRejects(t *testing.T) {
	tk := newTokens(t)
	other := newTokens(t)

	expired := *tk
	expired.now = func() time.Time { return time.Now().Add(-25 * time.Hour) }
	expTok, _ := expired.Issue("u")

	otherTok, _ := other.Issue("u") // different key + kid

	sameKidOtherKey := *other
	sameKidOtherKey.kid = tk.kid
	forged, _ := sameKidOtherKey.Issue("u")

	hs := jwt.NewWithClaims(jwt.SigningMethodHS256, jwt.RegisteredClaims{Subject: "u", Issuer: "test-iss",
		ExpiresAt: jwt.NewNumericDate(time.Now().Add(time.Hour))})
	hs.Header["kid"] = tk.kid
	hsTok, _ := hs.SignedString([]byte("secret"))

	wrongIss := *tk
	wrongIss.issuer = "evil"
	issTok, _ := wrongIss.Issue("u")

	for name, tok := range map[string]string{
		"expired": expTok, "other key": otherTok, "forged kid": forged,
		"HS256": hsTok, "issuer": issTok, "garbage": "a.b.c", "empty": "",
	} {
		if _, err := tk.Verify(tok); err == nil {
			t.Errorf("%s: accepted", name)
		}
	}
}

// The JWKS entry must be enough to verify a token (what edges/robots do).
func TestJWKSVerifiesToken(t *testing.T) {
	tk := newTokens(t)
	keys := tk.JWKS()["keys"].([]map[string]string)
	if len(keys) != 1 {
		t.Fatal(keys)
	}
	j := keys[0]
	dec := func(s string) *big.Int {
		b, err := base64.RawURLEncoding.DecodeString(s)
		if err != nil || len(b) != 32 {
			t.Fatalf("bad coordinate %q", s)
		}
		return new(big.Int).SetBytes(b)
	}
	pub := &ecdsa.PublicKey{Curve: elliptic.P256(), X: dec(j["x"]), Y: dec(j["y"])}
	tok, _ := tk.Issue("u")
	_, err := jwt.Parse(tok, func(tok *jwt.Token) (any, error) {
		if tok.Header["kid"] != j["kid"] {
			t.Errorf("kid %v != %v", tok.Header["kid"], j["kid"])
		}
		return pub, nil
	}, jwt.WithValidMethods([]string{"ES256"}))
	if err != nil {
		t.Fatal(err)
	}
}

func TestParsePrivateKeyRejectsNonP256(t *testing.T) {
	if _, err := ParsePrivateKey([]byte("nope")); err == nil {
		t.Error("accepted garbage")
	}
	if _, err := LoadPrivateKey(""); err == nil || !strings.Contains(err.Error(), "JWT_PRIVATE_KEY_FILE") {
		t.Errorf("empty path: %v", err)
	}
	if _, err := LoadPrivateKey("does-not-exist.pem"); err == nil {
		t.Error("missing file accepted")
	}
}
