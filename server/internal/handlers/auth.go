package handlers

import (
	"crypto/sha256"
	"encoding/base64"
	"errors"
	"net/http"
	"net/mail"
	"strings"
	"time"
	"unicode/utf8"

	"github.com/gin-gonic/gin"
	"github.com/google/uuid"
	"golang.org/x/crypto/bcrypt"

	"mobturret/server/internal/db"
	mw "mobturret/server/internal/middleware"
)

type credentials struct {
	Email    string `json:"email"`
	Password string `json:"password"`
}

// validate checks the OpenAPI Credentials schema and returns the normalized
// (lower-cased) email.
func (cr credentials) validate() (string, error) {
	if len(cr.Email) > 254 {
		return "", invalid("email: too long")
	}
	if a, err := mail.ParseAddress(cr.Email); err != nil || a.Address != cr.Email {
		return "", invalid("email: invalid address")
	}
	if n := utf8.RuneCountInString(cr.Password); n < 8 || n > 128 {
		return "", invalid("password: length must be in [8, 128]")
	}
	return strings.ToLower(cr.Email), nil
}

// bcrypt only uses the first 72 bytes, but the contract allows 128
// characters, so the password is pre-hashed (SHA-256, base64 = 44 bytes).
func bcryptInput(password string) []byte {
	sum := sha256.Sum256([]byte(password))
	return []byte(base64.StdEncoding.EncodeToString(sum[:]))
}

// dummyHash keeps login timing the same for unknown emails.
var dummyHash, _ = bcrypt.GenerateFromPassword([]byte("dummy-password-for-timing"), bcrypt.DefaultCost)

func (h *Handlers) signup(c *gin.Context) {
	var cr credentials
	if err := decodeBody(c, &cr, "email", "password"); err != nil {
		fail(c, err)
		return
	}
	email, err := cr.validate()
	if err != nil {
		fail(c, err)
		return
	}
	hash, err := bcrypt.GenerateFromPassword(bcryptInput(cr.Password), bcrypt.DefaultCost)
	if err != nil {
		fail(c, err)
		return
	}
	u := db.User{UserID: uuid.NewString(), Email: email, PasswordHash: string(hash), CreatedAtMs: time.Now().UnixMilli()}
	if err := h.users.CreateUser(c.Request.Context(), u); err != nil {
		fail(c, err)
		return
	}
	c.JSON(http.StatusCreated, gin.H{"user_id": u.UserID})
}

func (h *Handlers) login(c *gin.Context) {
	var cr credentials
	if err := decodeBody(c, &cr, "email", "password"); err != nil {
		fail(c, err)
		return
	}
	email, err := cr.validate()
	if err != nil {
		fail(c, err)
		return
	}
	u, err := h.users.GetUserByEmail(c.Request.Context(), email)
	if errors.Is(err, db.ErrNotFound) {
		_ = bcrypt.CompareHashAndPassword(dummyHash, bcryptInput(cr.Password))
		mw.AbortWithError(c, http.StatusUnauthorized, mw.CodeUnauthorized, "wrong email or password")
		return
	}
	if err != nil {
		fail(c, err)
		return
	}
	if bcrypt.CompareHashAndPassword([]byte(u.PasswordHash), bcryptInput(cr.Password)) != nil {
		mw.AbortWithError(c, http.StatusUnauthorized, mw.CodeUnauthorized, "wrong email or password")
		return
	}
	tok, err := h.tokens.Issue(u.UserID)
	if err != nil {
		fail(c, err)
		return
	}
	c.JSON(http.StatusOK, gin.H{
		"token":      tok,
		"token_type": "Bearer",
		"expires_in": int(h.tokens.TTL().Seconds()),
	})
}

func (h *Handlers) me(c *gin.Context) {
	u, err := h.users.GetUser(c.Request.Context(), mw.UserID(c))
	if errors.Is(err, db.ErrNotFound) {
		mw.AbortWithError(c, http.StatusUnauthorized, mw.CodeUnauthorized, "user no longer exists")
		return
	}
	if err != nil {
		fail(c, err)
		return
	}
	c.JSON(http.StatusOK, gin.H{"user_id": u.UserID, "email": u.Email, "created_at_ms": u.CreatedAtMs})
}
