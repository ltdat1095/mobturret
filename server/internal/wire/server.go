package wire

import (
	"net/http"

	"github.com/gin-gonic/gin"
	"go.uber.org/zap"

	"mobturret/server/internal/config"
	"mobturret/server/internal/handlers"
	mw "mobturret/server/internal/middleware"
	"mobturret/server/internal/webui"
)

// App is everything cmd/server needs to run.
type App struct {
	Config config.Config
	Log    *zap.Logger
	Engine *gin.Engine
	MQTT   MQTTIngest
}

// NewEngine builds the Gin engine: request id + access log, panic recovery
// (error envelope), CORS, then the contract routes.
func NewEngine(cfg config.Config, log *zap.Logger, h *handlers.Handlers) *gin.Engine {
	gin.SetMode(gin.ReleaseMode)
	r := gin.New()
	r.Use(
		mw.RequestID(log),
		gin.CustomRecovery(func(c *gin.Context, rec any) {
			mw.Logger(c).Error("panic", zap.Any("recovered", rec))
			mw.AbortWithError(c, http.StatusInternalServerError, mw.CodeInternal, "internal error")
		}),
		mw.CORS(cfg.CORSAllowOrigins),
	)
	h.Register(r)
	if cfg.DevUI {
		webui.Register(r)
	}
	return r
}
