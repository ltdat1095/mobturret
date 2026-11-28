package game

import (
	"context"
	"encoding/json"
	"strings"
	"sync"
	"time"

	"go.uber.org/zap"

	"mobturret/server/internal/payload"
)

// MatchTopic carries the arena scoreboard (contracts/arena/match-state):
// robots draw health bars over the other tanks, spectators follow the
// match. Display only — robots enforce their own desired `rules`.
const MatchTopic = "arena/match"

// MatchPublisher publishes the scoreboard (QoS 1, retained).
type MatchPublisher interface {
	PublishMatch(ctx context.Context, body []byte) error
}

// How long an ENDED match stays on the scoreboard before it goes idle, and
// the refresh period while a match runs.
const (
	matchEndedVisible = 30 * time.Second
	matchRefresh      = time.Second
)

type matchPlayer struct {
	RobotID string `json:"robot_id"`
	Name    string `json:"name,omitempty"`
	Colour  string `json:"colour,omitempty"`
	HP      int    `json:"hp"`
	HPMax   int    `json:"hp_max"`
	Alive   bool   `json:"alive"`
	Score   int    `json:"score"`
}

type matchState struct {
	V        int           `json:"v"`
	TsMs     int64         `json:"ts_ms"`
	RoomID   *string       `json:"room_id"`
	Phase    *string       `json:"phase"`
	EndsAtMs *int64        `json:"ends_at_ms,omitempty"`
	Players  []matchPlayer `json:"players"`
}

type matchPub struct {
	mu     sync.Mutex
	pub    MatchPublisher
	last   string // last body without ts_ms
	lastAt time.Time
}

// SetMatchPublisher enables the arena/match scoreboard. Tick publishes it
// on every change and every second while a match runs.
func (s *Service) SetMatchPublisher(p MatchPublisher) {
	s.match.mu.Lock()
	s.match.pub = p
	s.match.mu.Unlock()
}

// currentMatch is the scoreboard of the match running in the arena (s.mu
// held): the latest COUNTDOWN / LIVE room, else an ENDED one for a short
// while, else idle.
func (s *Service) currentMatch(now time.Time) (matchState, bool) {
	var pick *room
	for i := len(s.order) - 1; i >= 0; i-- {
		r := s.rooms[s.order[i]]
		if r.phase == payload.PhaseCountdown || r.phase == payload.PhaseLive {
			pick = r
			break
		}
		if pick == nil && r.phase == payload.PhaseEnded && now.Sub(r.endedAt) < matchEndedVisible {
			pick = r
		}
	}
	st := matchState{V: 1, Players: []matchPlayer{}}
	if pick == nil {
		return st, false
	}
	st.RoomID, st.Phase = ptr(pick.id), ptr(pick.phase)
	if !pick.endsAt.IsZero() {
		st.EndsAtMs = ptr(pick.endsAt.UnixMilli())
	}
	for _, p := range pick.players {
		st.Players = append(st.Players, matchPlayer{
			RobotID: p.RobotID, Name: strings.SplitN(p.Email, "@", 2)[0], Colour: p.Colour,
			HP: p.HP, HPMax: pick.hpStart, Alive: p.Alive, Score: p.Score,
		})
	}
	return st, pick.phase != payload.PhaseEnded
}

// publishMatch sends the scoreboard when it changed, or every second while a
// match runs (retained, so late subscribers get the latest).
func (s *Service) publishMatch(ctx context.Context) {
	s.mu.Lock()
	now := s.now()
	st, running := s.currentMatch(now)
	s.mu.Unlock()

	s.match.mu.Lock()
	defer s.match.mu.Unlock()
	if s.match.pub == nil {
		return
	}
	key, _ := json.Marshal(st)
	changed := string(key) != s.match.last
	if !changed && !(running && now.Sub(s.match.lastAt) >= matchRefresh) {
		return
	}
	st.TsMs = now.UnixMilli()
	body, _ := json.Marshal(st)
	if err := s.match.pub.PublishMatch(ctx, body); err != nil {
		s.log.Warn("arena/match publish failed", zap.Error(err))
		return
	}
	s.match.last, s.match.lastAt = string(key), now
}

// PlayerReconnected is called when a player opens a new control session
// for their robot. If they are alive in a COUNTDOWN / LIVE match, MANUAL +
// armed are written again: the robot dropped to SAFE / disarmed when the
// previous lease expired (ARENA.md §5), and the player should not have to
// unlock by hand. No-op outside a match.
func (s *Service) PlayerReconnected(ctx context.Context, robotID, userID string) {
	s.mu.Lock()
	r, p := s.activeRoomOf(robotID)
	if r == nil || p.UserID != userID || !p.Alive ||
		(r.phase != payload.PhaseCountdown && r.phase != payload.PhaseLive) {
		s.mu.Unlock()
		return
	}
	e := s.matchRules(r, p)
	e.update.Armed = ptr(true)
	e.update.Mode = ptr(payload.ModeManual)
	s.log.Info("player reconnected: re-arming", zap.String("room_id", r.id), zap.String("robot_id", robotID))
	s.commit(ctx, []effect{e})
}
