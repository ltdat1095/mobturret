package handlers

import (
	"encoding/json"
	"net/http"
	"strconv"

	"github.com/gin-gonic/gin"
	"github.com/google/uuid"

	mw "mobturret/server/internal/middleware"
	"mobturret/server/internal/turrets"
)

// rtcSession issues a controller lease and tells the app how to reach the
// robot's signaling channel (design.md §3.3-§3.4).
func (h *Handlers) rtcSession(c *gin.Context) {
	id := c.Param("robot_id")
	if !validRobotID(id) {
		fail(c, turrets.ErrNotFound)
		return
	}
	s, err := h.rtc.Session(c.Request.Context(), mw.UserID(c), id)
	if err != nil {
		fail(c, err)
		return
	}
	c.JSON(http.StatusOK, s)
}

// leaseRenew gives the holder of session_id a fresh lease.
func (h *Handlers) leaseRenew(c *gin.Context) {
	id := c.Param("robot_id")
	if !validRobotID(id) {
		fail(c, turrets.ErrNotFound)
		return
	}
	var body struct {
		SessionID string `json:"session_id"`
	}
	if err := decodeBody(c, &body, "session_id"); err != nil {
		fail(c, err)
		return
	}
	if !validUUID(body.SessionID) {
		fail(c, invalid("session_id: must be a UUID"))
		return
	}
	g, err := h.rtc.Renew(c.Request.Context(), mw.UserID(c), id, body.SessionID)
	if err != nil {
		fail(c, err)
		return
	}
	c.JSON(http.StatusOK, g)
}

// leaseRelease ends the caller's hold on the lease (idempotent).
func (h *Handlers) leaseRelease(c *gin.Context) {
	id := c.Param("robot_id")
	if !validRobotID(id) {
		fail(c, turrets.ErrNotFound)
		return
	}
	sid := c.Query("session_id")
	if !validUUID(sid) {
		fail(c, invalid("session_id: must be a UUID"))
		return
	}
	if err := h.rtc.Release(c.Request.Context(), mw.UserID(c), id, sid); err != nil {
		fail(c, err)
		return
	}
	c.Status(http.StatusNoContent)
}

// rtcSignalIn relays a signaling message from the app to the robot.
func (h *Handlers) rtcSignalIn(c *gin.Context) {
	id := c.Param("robot_id")
	if !validRobotID(id) {
		fail(c, turrets.ErrNotFound)
		return
	}
	body, err := readRawJSON(c)
	if err != nil {
		fail(c, err)
		return
	}
	if err := h.rtc.SignalIn(c.Request.Context(), mw.UserID(c), id, body); err != nil {
		fail(c, err)
		return
	}
	c.JSON(http.StatusAccepted, gin.H{"ok": true})
}

// rtcSignalOut returns the signaling messages the robot published after
// `since` (the app polls it; the app never speaks MQTT).
func (h *Handlers) rtcSignalOut(c *gin.Context) {
	id := c.Param("robot_id")
	if !validRobotID(id) {
		fail(c, turrets.ErrNotFound)
		return
	}
	since := int64(0)
	if s := c.Query("since"); s != "" {
		n, err := strconv.ParseInt(s, 10, 64)
		if err != nil || n < 0 {
			fail(c, invalid("since: must be a non-negative integer"))
			return
		}
		since = n
	}
	p, err := h.rtc.Poll(c.Request.Context(), mw.UserID(c), id, since)
	if err != nil {
		fail(c, err)
		return
	}
	c.JSON(http.StatusOK, p)
}

func validUUID(s string) bool {
	_, err := uuid.Parse(s)
	return err == nil && len(s) == 36
}

// readRawJSON reads a raw JSON body — the signaling relay forwards the
// message unchanged (it is a provider-shaped payload, not our own DTO).
func readRawJSON(c *gin.Context) ([]byte, error) {
	b, err := c.GetRawData()
	if err != nil {
		return nil, invalid("cannot read body: %v", err)
	}
	if len(b) == 0 {
		return nil, invalid("body: required")
	}
	if !json.Valid(b) {
		return nil, invalid("body: must be JSON")
	}
	return b, nil
}
