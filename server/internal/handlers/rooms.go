package handlers

import (
	"net/http"
	"unicode/utf8"

	"github.com/gin-gonic/gin"

	"mobturret/server/internal/game"
	mw "mobturret/server/internal/middleware"
)

// Arena rooms (openapi.yaml /rooms…, ARENA.md), served by the edge game
// service. Every authenticated user sees every room.

func (h *Handlers) listRooms(c *gin.Context) {
	c.JSON(http.StatusOK, gin.H{"items": h.game.List()})
}

func (h *Handlers) createRoom(c *gin.Context) {
	var body struct {
		Name       *string `json:"name"`
		MaxPlayers *int    `json:"max_players"`
		HPStart    *int    `json:"hp_start"`
		AmmoStart  *int    `json:"ammo_start"`
		DurationS  *int    `json:"duration_s"`
	}
	if err := decodeBody(c, &body); err != nil {
		fail(c, err)
		return
	}
	var p game.CreateParams
	if body.Name != nil {
		if n := utf8.RuneCountInString(*body.Name); n < 1 || n > 40 {
			fail(c, invalid("name: length must be in [1, 40]"))
			return
		}
		p.Name = *body.Name
	}
	for _, f := range []struct {
		name     string
		v        *int
		min, max int
		dst      *int
	}{
		{"max_players", body.MaxPlayers, 2, 4, &p.MaxPlayers},
		{"hp_start", body.HPStart, 1, 10, &p.HPStart},
		{"ammo_start", body.AmmoStart, 1, 100, &p.AmmoStart},
		{"duration_s", body.DurationS, 30, 1800, &p.DurationS},
	} {
		if f.v == nil {
			continue
		}
		if *f.v < f.min || *f.v > f.max {
			fail(c, invalid("%s: must be in [%d, %d]", f.name, f.min, f.max))
			return
		}
		*f.dst = *f.v
	}
	c.JSON(http.StatusCreated, h.game.Create(mw.UserID(c), p))
}

func (h *Handlers) getRoom(c *gin.Context) {
	id, ok := roomID(c)
	if !ok {
		return
	}
	r, err := h.game.Get(id)
	if err != nil {
		fail(c, err)
		return
	}
	c.JSON(http.StatusOK, r)
}

// joinRoom: an unknown or not-owned robot is 404 (turrets.ErrNotFound).
func (h *Handlers) joinRoom(c *gin.Context) {
	id, ok := roomID(c)
	if !ok {
		return
	}
	var body struct {
		RobotID string `json:"robot_id"`
	}
	if err := decodeBody(c, &body, "robot_id"); err != nil {
		fail(c, err)
		return
	}
	if !validRobotID(body.RobotID) {
		fail(c, invalid("robot_id: must be a robot id"))
		return
	}
	r, err := h.game.Join(c.Request.Context(), mw.UserID(c), id, body.RobotID)
	if err != nil {
		fail(c, err)
		return
	}
	c.JSON(http.StatusOK, r)
}

func (h *Handlers) leaveRoom(c *gin.Context) {
	id, ok := roomID(c)
	if !ok {
		return
	}
	r, err := h.game.Leave(c.Request.Context(), mw.UserID(c), id)
	if err != nil {
		fail(c, err)
		return
	}
	c.JSON(http.StatusOK, r)
}

func (h *Handlers) startRoom(c *gin.Context) {
	id, ok := roomID(c)
	if !ok {
		return
	}
	r, err := h.game.Start(c.Request.Context(), mw.UserID(c), id)
	if err != nil {
		fail(c, err)
		return
	}
	c.JSON(http.StatusOK, r)
}

// roomID returns the path room id; a malformed one is 404 (like robot ids).
func roomID(c *gin.Context) (string, bool) {
	id := c.Param("room_id")
	if !validUUID(id) {
		fail(c, game.ErrRoomNotFound)
		return "", false
	}
	return id, true
}
