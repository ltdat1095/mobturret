// Package middleware holds the Gin middleware and the shared error envelope.
package middleware

import (
	"time"

	"github.com/gin-gonic/gin"
	"github.com/google/uuid"
	"go.uber.org/zap"
)

const (
	HeaderRequestID = "X-Request-ID"
	ctxRequestID    = "request_id"
	ctxLogger       = "logger"
)

// RequestID assigns every request a fresh UUID (context + response header)
// and logs one access line per request.
func RequestID(log *zap.Logger) gin.HandlerFunc {
	return func(c *gin.Context) {
		id := uuid.NewString()
		l := log.With(zap.String("request_id", id))
		c.Set(ctxRequestID, id)
		c.Set(ctxLogger, l)
		c.Header(HeaderRequestID, id)
		start := time.Now()
		c.Next()
		l.Info("http",
			zap.String("method", c.Request.Method),
			zap.String("path", c.Request.URL.Path),
			zap.Int("status", c.Writer.Status()),
			zap.Duration("latency", time.Since(start)))
	}
}

// RequestIDOf returns the request id set by RequestID.
func RequestIDOf(c *gin.Context) string { return c.GetString(ctxRequestID) }

// Logger returns the request-scoped logger.
func Logger(c *gin.Context) *zap.Logger {
	if l, ok := c.Get(ctxLogger); ok {
		return l.(*zap.Logger)
	}
	return zap.NewNop()
}

// Error codes of the OpenAPI Error envelope.
const (
	CodeValidationFailed = "VALIDATION_FAILED"
	CodeUnauthorized     = "UNAUTHORIZED"
	CodeNotFound         = "NOT_FOUND"
	CodeEmailTaken       = "EMAIL_TAKEN"
	CodeInvalidClaim     = "INVALID_CLAIM"
	CodeAlreadyClaimed   = "ALREADY_CLAIMED"
	CodeRobotOffline     = "ROBOT_OFFLINE"
	CodeLeaseHeld        = "LEASE_HELD"
	CodeRoomFull         = "ROOM_FULL"
	CodeRoomNotJoinable  = "ROOM_NOT_JOINABLE"
	CodeRobotBusy        = "ROBOT_BUSY"
	CodeNotHost          = "NOT_HOST"
	CodeNotEnoughPlayers = "NOT_ENOUGH_PLAYERS"
	CodeInternal         = "INTERNAL"
)

// AbortWithError writes the OpenAPI Error envelope and aborts the chain.
func AbortWithError(c *gin.Context, status int, code, message string) {
	c.AbortWithStatusJSON(status, gin.H{"error": gin.H{
		"code":       code,
		"message":    message,
		"request_id": RequestIDOf(c),
	}})
}
