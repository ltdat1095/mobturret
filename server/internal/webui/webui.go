// Package webui serves the developer harness for the real-time plane: a
// browser page that drives a robot over the WebRTC data channels (the
// "relay" signalling flavour — see contracts/rtc/README.md).
//
// It is a dev tool, not the product UI: the Flutter app is the product
// client. The page is mounted only when DEV_UI is on.
package webui

import (
	"embed"
	"net/http"

	"github.com/gin-gonic/gin"
)

//go:embed rtc.html
var files embed.FS

// Register mounts the harness.
func Register(r *gin.Engine) {
	r.GET("/dev/rtc", func(c *gin.Context) {
		b, err := files.ReadFile("rtc.html")
		if err != nil {
			c.JSON(http.StatusInternalServerError, gin.H{"error": "dev ui unavailable"})
			return
		}
		c.Data(http.StatusOK, "text/html; charset=utf-8", b)
	})
}
