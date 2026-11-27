package middleware

import (
	"net/http"
	"strings"

	"github.com/gin-gonic/gin"
	"go.uber.org/zap"

	"mobturret/server/internal/auth"
)

const ctxUserID = "user_id"

// Auth requires a valid ES256 bearer token and stores its subject.
func Auth(tokens *auth.Tokens) gin.HandlerFunc {
	return func(c *gin.Context) {
		h := c.GetHeader("Authorization")
		raw, ok := strings.CutPrefix(h, "Bearer ")
		if !ok || raw == "" {
			AbortWithError(c, http.StatusUnauthorized, CodeUnauthorized, "missing bearer token")
			return
		}
		userID, err := tokens.Verify(strings.TrimSpace(raw))
		if err != nil {
			Logger(c).Debug("token rejected", zap.Error(err))
			AbortWithError(c, http.StatusUnauthorized, CodeUnauthorized, "invalid or expired token")
			return
		}
		c.Set(ctxUserID, userID)
		c.Next()
	}
}

// UserID returns the authenticated user id.
func UserID(c *gin.Context) string { return c.GetString(ctxUserID) }
