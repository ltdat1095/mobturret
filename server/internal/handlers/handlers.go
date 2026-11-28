// Package handlers implements contracts/http/openapi.yaml on Gin.
package handlers

import (
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"slices"

	"github.com/gin-gonic/gin"
	"go.uber.org/zap"

	"mobturret/server/internal/auth"
	"mobturret/server/internal/db"
	"mobturret/server/internal/game"
	mw "mobturret/server/internal/middleware"
	"mobturret/server/internal/payload"
	"mobturret/server/internal/rtc"
	"mobturret/server/internal/turrets"
)

const maxBodyBytes = 64 << 10

type Handlers struct {
	users   db.Users
	tokens  *auth.Tokens
	turrets *turrets.Service
	rtc     *rtc.Service
	game    *game.Service // nil = no /rooms routes (GAME_ENABLED=false, Lambda)
}

func New(users db.Users, tokens *auth.Tokens, ts *turrets.Service, rs *rtc.Service, gs *game.Service) *Handlers {
	return &Handlers{users: users, tokens: tokens, turrets: ts, rtc: rs, game: gs}
}

// Register mounts every route of the OpenAPI contract.
func (h *Handlers) Register(r *gin.Engine) {
	r.GET("/healthz", func(c *gin.Context) { c.JSON(http.StatusOK, gin.H{"status": "ok"}) })
	r.GET("/.well-known/jwks.json", func(c *gin.Context) { c.JSON(http.StatusOK, h.tokens.JWKS()) })
	r.POST("/auth/signup", h.signup)
	r.POST("/auth/login", h.login)

	authed := r.Group("/", mw.Auth(h.tokens))
	authed.GET("/auth/me", h.me)
	authed.POST("/turrets/claim", h.claim)
	authed.GET("/turrets", h.listTurrets)
	authed.GET("/turrets/:robot_id", h.getTurret)
	authed.PATCH("/turrets/:robot_id/desired", h.patchDesired)
	// Real-time plane (design.md §3.3-§3.4).
	authed.POST("/turrets/:robot_id/rtc-session", h.rtcSession)
	authed.POST("/turrets/:robot_id/rtc-signal", h.rtcSignalIn)
	authed.GET("/turrets/:robot_id/rtc-signal", h.rtcSignalOut)
	authed.POST("/turrets/:robot_id/lease", h.leaseRenew)
	authed.DELETE("/turrets/:robot_id/lease", h.leaseRelease)
	// Arena rooms (ARENA.md): the edge game service only.
	if h.game != nil {
		authed.GET("/rooms", h.listRooms)
		authed.POST("/rooms", h.createRoom)
		authed.GET("/rooms/:room_id", h.getRoom)
		authed.POST("/rooms/:room_id/join", h.joinRoom)
		authed.POST("/rooms/:room_id/leave", h.leaveRoom)
		authed.POST("/rooms/:room_id/start", h.startRoom)
	}

	r.NoRoute(func(c *gin.Context) {
		mw.AbortWithError(c, http.StatusNotFound, mw.CodeNotFound, "no such route")
	})
}

// errValidation marks a client error (400 VALIDATION_FAILED).
type errValidation struct{ msg string }

func (e errValidation) Error() string { return e.msg }

func invalid(format string, a ...any) error { return errValidation{fmt.Sprintf(format, a...)} }

// decodeBody decodes a JSON object body strictly (the OpenAPI request
// schemas are additionalProperties: false): unknown fields, nulls (no request
// field is nullable) and missing required keys are rejected.
func decodeBody(c *gin.Context, dst any, required ...string) error {
	b, err := io.ReadAll(http.MaxBytesReader(c.Writer, c.Request.Body, maxBodyBytes))
	if err != nil {
		return invalid("cannot read body: %v", err)
	}
	doc, err := payload.DecodeObject(b)
	if err != nil {
		return invalid("%v", err)
	}
	if path := findNull(doc, ""); path != "" {
		return invalid("%s: must not be null", path)
	}
	for _, k := range required {
		if _, ok := doc[k]; !ok {
			return invalid("%s: required", k)
		}
	}
	dec := json.NewDecoder(bytes.NewReader(b))
	dec.DisallowUnknownFields()
	if err := dec.Decode(dst); err != nil {
		return invalid("%v", err)
	}
	return nil
}

func findNull(v any, path string) string {
	switch x := v.(type) {
	case nil:
		return path
	case map[string]any:
		for k, e := range x {
			if p := findNull(e, path+"/"+k); p != "" {
				return p
			}
		}
	case []any:
		for i, e := range x {
			if p := findNull(e, fmt.Sprintf("%s/%d", path, i)); p != "" {
				return p
			}
		}
	}
	return ""
}

// fail maps service/repo errors onto the error envelope.
func fail(c *gin.Context, err error) {
	var ve errValidation
	switch {
	case errors.As(err, &ve):
		mw.AbortWithError(c, http.StatusBadRequest, mw.CodeValidationFailed, ve.msg)
	case errors.Is(err, turrets.ErrNotFound):
		mw.AbortWithError(c, http.StatusNotFound, mw.CodeNotFound, "turret not found")
	case errors.Is(err, turrets.ErrInvalidClaim):
		mw.AbortWithError(c, http.StatusForbidden, mw.CodeInvalidClaim, "unknown robot or wrong claim code")
	case errors.Is(err, db.ErrAlreadyClaimed):
		mw.AbortWithError(c, http.StatusConflict, mw.CodeAlreadyClaimed, "robot is owned by another user")
	case errors.Is(err, game.ErrRoomNotFound):
		mw.AbortWithError(c, http.StatusNotFound, mw.CodeNotFound, "room not found")
	case errors.Is(err, game.ErrRoomFull):
		mw.AbortWithError(c, http.StatusConflict, mw.CodeRoomFull, "room is full")
	case errors.Is(err, game.ErrRoomNotJoinable):
		mw.AbortWithError(c, http.StatusConflict, mw.CodeRoomNotJoinable, "room is not in LOBBY")
	case errors.Is(err, game.ErrRobotBusy):
		mw.AbortWithError(c, http.StatusConflict, mw.CodeRobotBusy, "robot is already in a room")
	case errors.Is(err, game.ErrNotHost):
		mw.AbortWithError(c, http.StatusConflict, mw.CodeNotHost, "only the host can start the match")
	case errors.Is(err, game.ErrNotEnoughPlayers):
		mw.AbortWithError(c, http.StatusConflict, mw.CodeNotEnoughPlayers, "at least 2 players are needed")
	case errors.Is(err, rtc.ErrRobotOffline), errors.Is(err, game.ErrRobotOffline):
		mw.AbortWithError(c, http.StatusConflict, mw.CodeRobotOffline, "robot is offline")
	case errors.Is(err, rtc.ErrLeaseHeld):
		mw.AbortWithError(c, http.StatusConflict, mw.CodeLeaseHeld, "another controller holds the lease")
	case errors.Is(err, db.ErrEmailTaken):
		mw.AbortWithError(c, http.StatusConflict, mw.CodeEmailTaken, "email already registered")
	default:
		mw.Logger(c).Error("request failed", zap.Error(err))
		mw.AbortWithError(c, http.StatusInternalServerError, mw.CodeInternal, "internal error")
	}
}

func validRobotID(id string) bool { return payload.RobotIDPattern.MatchString(id) }

func validMode(m string) bool { return slices.Contains(payload.Modes, m) }
