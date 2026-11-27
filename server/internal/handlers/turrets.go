package handlers

import (
	"context"
	"net/http"
	"unicode/utf8"

	"github.com/gin-gonic/gin"

	"mobturret/server/internal/db"
	mw "mobturret/server/internal/middleware"
	"mobturret/server/internal/payload"
	"mobturret/server/internal/turrets"
)

// turretView is the OpenAPI Turret schema.
type turretView struct {
	RobotID         string          `json:"robot_id"`
	Status          string          `json:"status"`
	LastSeenMs      *int64          `json:"last_seen_ms,omitempty"`
	FirmwareVersion string          `json:"firmware_version,omitempty"`
	Desired         payload.Desired `json:"desired"`
	Reported        payload.Doc     `json:"reported,omitempty"`
	LastTelemetry   payload.Doc     `json:"last_telemetry,omitempty"`
}

// summaryView is the OpenAPI TurretSummary schema.
type summaryView struct {
	RobotID    string `json:"robot_id"`
	Status     string `json:"status"`
	LastSeenMs *int64 `json:"last_seen_ms,omitempty"`
	Mode       string `json:"mode,omitempty"`
	BattMv     *int64 `json:"batt_mv,omitempty"`
}

func lastSeen(t db.Turret) *int64 {
	if t.LastSeenMs == 0 {
		return nil
	}
	return &t.LastSeenMs
}

func toView(t db.Turret) turretView {
	return turretView{
		RobotID: t.RobotID, Status: t.Status, LastSeenMs: lastSeen(t),
		FirmwareVersion: t.FirmwareVersion, Desired: t.Desired,
		Reported: t.Reported, LastTelemetry: t.LastTelemetry,
	}
}

func toSummary(t db.Turret) summaryView {
	s := summaryView{RobotID: t.RobotID, Status: t.Status, LastSeenMs: lastSeen(t)}
	s.Mode, _ = payload.String(t.Reported, "mode")
	if b, ok := payload.Int(t.LastTelemetry, "batt_mv"); ok {
		s.BattMv = &b
	}
	return s
}

func (h *Handlers) claim(c *gin.Context) {
	var req struct {
		RobotID   string `json:"robot_id"`
		ClaimCode string `json:"claim_code"`
	}
	if err := decodeBody(c, &req, "robot_id", "claim_code"); err != nil {
		fail(c, err)
		return
	}
	if !validRobotID(req.RobotID) {
		fail(c, invalid("robot_id: must be a lower-case UUID"))
		return
	}
	if n := utf8.RuneCountInString(req.ClaimCode); n < 8 || n > 64 {
		fail(c, invalid("claim_code: length must be in [8, 64]"))
		return
	}
	t, err := h.turrets.Claim(c.Request.Context(), mw.UserID(c), req.RobotID, req.ClaimCode)
	if err != nil {
		fail(c, err)
		return
	}
	c.JSON(http.StatusOK, toView(t))
}

func (h *Handlers) listTurrets(c *gin.Context) {
	ts, err := h.turrets.List(c.Request.Context(), mw.UserID(c))
	if err != nil {
		fail(c, err)
		return
	}
	items := make([]summaryView, len(ts))
	for i, t := range ts {
		items[i] = toSummary(t)
	}
	c.JSON(http.StatusOK, gin.H{"items": items})
}

func (h *Handlers) getTurret(c *gin.Context) {
	id := c.Param("robot_id")
	if !validRobotID(id) { // the contract has no 400 here; not a robot of yours
		fail(c, turrets.ErrNotFound)
		return
	}
	t, err := h.turrets.Get(c.Request.Context(), mw.UserID(c), id)
	if err != nil {
		fail(c, err)
		return
	}
	c.JSON(http.StatusOK, toView(t))
}

func (h *Handlers) patchDesired(c *gin.Context) {
	id := c.Param("robot_id")
	if !validRobotID(id) {
		fail(c, turrets.ErrNotFound)
		return
	}
	// Only mode / armed / config: rules and lease are authority-managed, and
	// there is no fire/target field by design (design.md §3.1).
	var req struct {
		Mode   *string         `json:"mode"`
		Armed  *bool           `json:"armed"`
		Config *payload.Config `json:"config"`
	}
	if err := decodeBody(c, &req); err != nil {
		fail(c, err)
		return
	}
	if req.Mode == nil && req.Armed == nil && req.Config == nil {
		fail(c, invalid("body: at least one of mode, armed, config is required"))
		return
	}
	if req.Mode != nil && !validMode(*req.Mode) {
		fail(c, invalid("mode: must be one of %v", payload.Modes))
		return
	}
	if req.Config != nil {
		if err := req.Config.Validate(); err != nil {
			fail(c, invalid("%v", err))
			return
		}
	}
	v, err := h.turrets.PatchDesired(context.WithoutCancel(c.Request.Context()), mw.UserID(c), id, turrets.DesiredPatch{
		Mode: req.Mode, Armed: req.Armed, Config: req.Config,
	})
	if err != nil {
		fail(c, err)
		return
	}
	c.JSON(http.StatusAccepted, gin.H{"version": v})
}
