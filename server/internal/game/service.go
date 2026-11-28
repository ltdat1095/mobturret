// Package game is the edge game service (ARENA.md): arena rooms, the match
// lifecycle LOBBY → COUNTDOWN → LIVE → ENDED, and HP / score from referee
// hits. The service is the referee authority; robots only enforce the
// `rules` it writes into their desired state (turrets.Service.SetRules).
//
// Rooms live in process memory: fine for the edge server (one process).
// A restart loses every room; robots keep their last desired rules until
// the next write. Persisting rooms (SQLite on the edge, DynamoDB for online
// play) is later work.
package game

import (
	"cmp"
	"context"
	"errors"
	"slices"
	"sync"
	"time"

	"github.com/google/uuid"
	"go.uber.org/zap"

	"mobturret/server/internal/db"
	"mobturret/server/internal/payload"
	"mobturret/server/internal/turrets"
)

var (
	ErrRoomNotFound     = errors.New("room not found")             // 404 NOT_FOUND
	ErrRoomFull         = errors.New("room is full")               // 409 ROOM_FULL
	ErrRoomNotJoinable  = errors.New("room is not in LOBBY")       // 409 ROOM_NOT_JOINABLE
	ErrRobotBusy        = errors.New("robot is already in a room") // 409 ROBOT_BUSY
	ErrNotHost          = errors.New("only the host can start")    // 409 NOT_HOST
	ErrNotEnoughPlayers = errors.New("at least 2 players needed")  // 409 NOT_ENOUGH_PLAYERS
	ErrRobotOffline     = errors.New("robot offline")              // 409 ROBOT_OFFLINE
)

const (
	// CountdownDuration is COUNTDOWN → LIVE.
	CountdownDuration = 3 * time.Second
	// FireCooldownMs is the match fire cooldown (rules.fire_cooldown_ms,
	// never below the 250 ms M33 hardware cooldown).
	FireCooldownMs = 500
	// TickInterval is how often Run advances the lifecycle.
	TickInterval = 100 * time.Millisecond
	// endedRetention: ENDED rooms are forgotten after this long (players
	// that did not leave get their rules cleared then).
	endedRetention = 30 * time.Minute
)

// Colours are assigned in join order (first free one).
var Colours = []string{"#e53935", "#1e88e5", "#43a047", "#fdd835"}

// Defaults of POST /rooms (openapi.yaml).
const (
	DefaultName       = "Arena"
	DefaultMaxPlayers = 4
	DefaultHPStart    = 3
	DefaultAmmoStart  = 20
	DefaultDurationS  = 180
)

// Authority is what the game needs from the robot authority
// (*turrets.Service).
type Authority interface {
	Get(ctx context.Context, userID, robotID string) (db.Turret, error)
	SetRules(ctx context.Context, robotID string, u turrets.RulesUpdate) (int64, error)
}

// Player is one entry of Room.players (openapi.yaml).
type Player struct {
	UserID  string `json:"user_id"`
	Email   string `json:"email,omitempty"`
	RobotID string `json:"robot_id"`
	Colour  string `json:"colour"`
	HP      int    `json:"hp"`
	Score   int    `json:"score"`
	Alive   bool   `json:"alive"`
}

// Room is openapi.yaml#/components/schemas/Room.
type Room struct {
	RoomID       string   `json:"room_id"`
	Name         string   `json:"name"`
	HostUserID   string   `json:"host_user_id"`
	Phase        string   `json:"phase"`
	MaxPlayers   int      `json:"max_players"`
	HPStart      int      `json:"hp_start"`
	AmmoStart    int      `json:"ammo_start"`
	DurationS    int      `json:"duration_s"`
	StartsAtMs   *int64   `json:"starts_at_ms,omitempty"`
	EndsAtMs     *int64   `json:"ends_at_ms,omitempty"`
	WinnerUserID *string  `json:"winner_user_id"`
	Players      []Player `json:"players"`
}

// CreateParams is the body of POST /rooms (zero = default).
type CreateParams struct {
	Name       string
	MaxPlayers int
	HPStart    int
	AmmoStart  int
	DurationS  int
}

type player struct {
	Player
	// left: the player left during COUNTDOWN / LIVE (forfeit) or after
	// ENDED; the robot is no longer bound to this room.
	left bool
	// released: the robot's rules have been cleared (or handed to another
	// room); nothing more is written for it from this room.
	released bool
}

type shotKey struct {
	shooter string
	seq     int64
}

type room struct {
	id, name, host string
	phase          string
	maxPlayers     int
	hpStart        int
	ammoStart      int
	duration       time.Duration
	startsAt       time.Time
	endsAt         time.Time
	endedAt        time.Time
	winner         *string
	players        []*player
	shots          map[shotKey]struct{}
}

// effect is one desired-state write for a robot.
type effect struct {
	robotID string
	update  turrets.RulesUpdate
}

// Service owns the rooms. All state is guarded by mu; desired writes happen
// outside mu but in the order they were decided (applyMu is taken before mu
// is released).
type Service struct {
	auth  Authority
	users db.Users // optional: fills Player.email
	ref   RefereeSource
	log   *zap.Logger
	now   func() time.Time

	mu    sync.Mutex
	rooms map[string]*room
	order []string // room ids, creation order

	applyMu sync.Mutex
	dirty   map[string]turrets.RulesUpdate // failed writes, retried by tick

	match matchPub // arena/match scoreboard (optional)
}

// New returns the service. users and ref may be nil.
func New(auth Authority, users db.Users, ref RefereeSource, log *zap.Logger) *Service {
	return &Service{
		auth: auth, users: users, ref: ref, log: log, now: time.Now,
		rooms: map[string]*room{},
		dirty: map[string]turrets.RulesUpdate{},
	}
}

// Run advances the lifecycle every TickInterval and consumes referee hits
// until ctx is cancelled.
func (s *Service) Run(ctx context.Context) {
	t := time.NewTicker(TickInterval)
	defer t.Stop()
	var hits <-chan RefereeHit
	if s.ref != nil {
		hits = s.ref.Hits()
	}
	for {
		select {
		case <-ctx.Done():
			return
		case <-t.C:
			s.Tick(ctx)
		case h := <-hits:
			s.Hit(ctx, h)
		}
	}
}

// ---- queries ---------------------------------------------------------------

// List returns every room, oldest first.
func (s *Service) List() []Room {
	s.mu.Lock()
	defer s.mu.Unlock()
	out := make([]Room, 0, len(s.order))
	for _, id := range s.order {
		out = append(out, s.rooms[id].view())
	}
	return out
}

// Get returns one room.
func (s *Service) Get(roomID string) (Room, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	r, ok := s.rooms[roomID]
	if !ok {
		return Room{}, ErrRoomNotFound
	}
	return r.view(), nil
}

// MatchController reports the player who controls robotID while it is in
// a COUNTDOWN / LIVE match (rtc gating). ok=false outside a match.
func (s *Service) MatchController(robotID string) (userID string, ok bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	r, p := s.activeRoomOf(robotID)
	if r == nil || (r.phase != payload.PhaseCountdown && r.phase != payload.PhaseLive) {
		return "", false
	}
	return p.UserID, true
}

// ---- commands --------------------------------------------------------------

// Create makes a LOBBY room hosted by hostUserID (the host is not a player
// until they join with a robot). Params are validated by the HTTP layer.
func (s *Service) Create(hostUserID string, p CreateParams) Room {
	r := &room{
		id:         uuid.NewString(),
		name:       cmp.Or(p.Name, DefaultName),
		host:       hostUserID,
		phase:      payload.PhaseLobby,
		maxPlayers: cmp.Or(p.MaxPlayers, DefaultMaxPlayers),
		hpStart:    cmp.Or(p.HPStart, DefaultHPStart),
		ammoStart:  cmp.Or(p.AmmoStart, DefaultAmmoStart),
		duration:   time.Duration(cmp.Or(p.DurationS, DefaultDurationS)) * time.Second,
		shots:      map[shotKey]struct{}{},
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	s.rooms[r.id] = r
	s.order = append(s.order, r.id)
	s.log.Info("room created", zap.String("room_id", r.id), zap.String("host", hostUserID))
	return r.view()
}

// Join adds userID with robotID (owned by userID and ONLINE) to a LOBBY
// room. One robot per player: joining again with another robot swaps it;
// joining again with the same robot is a no-op. One room per robot: a robot
// in another room that has not ENDED → ErrRobotBusy.
func (s *Service) Join(ctx context.Context, userID, roomID, robotID string) (Room, error) {
	t, err := s.auth.Get(ctx, userID, robotID) // turrets.ErrNotFound → 404
	if err != nil {
		return Room{}, err
	}
	if t.Status != payload.StatusOnline {
		return Room{}, ErrRobotOffline
	}
	email := s.email(ctx, userID)

	s.mu.Lock()
	r, ok := s.rooms[roomID]
	if !ok {
		s.mu.Unlock()
		return Room{}, ErrRoomNotFound
	}
	if r.phase != payload.PhaseLobby {
		s.mu.Unlock()
		return Room{}, ErrRoomNotJoinable
	}
	if other, _ := s.activeRoomOf(robotID); other != nil && other != r {
		s.mu.Unlock()
		return Room{}, ErrRobotBusy
	}
	if p := r.playerByUser(userID); p != nil {
		if p.RobotID != robotID {
			if other := r.playerByRobot(robotID); other != nil {
				s.mu.Unlock()
				return Room{}, ErrRobotBusy
			}
			p.RobotID = robotID
		}
		view := r.view()
		effs := s.releaseEnded(robotID, r)
		s.commit(ctx, effs)
		return view, nil
	}
	if r.playerByRobot(robotID) != nil { // same robot, another user (ownership moved)
		s.mu.Unlock()
		return Room{}, ErrRobotBusy
	}
	if len(r.players) >= r.maxPlayers {
		s.mu.Unlock()
		return Room{}, ErrRoomFull
	}
	r.players = append(r.players, &player{Player: Player{
		UserID: userID, Email: email, RobotID: robotID, Colour: r.freeColour(),
		HP: r.hpStart, Alive: true,
	}})
	view := r.view()
	effs := s.releaseEnded(robotID, r)
	s.commit(ctx, effs)
	s.log.Info("room joined", zap.String("room_id", roomID), zap.String("user", userID), zap.String("robot_id", robotID))
	return view, nil
}

// Leave removes userID from the room. LOBBY: the player is removed.
// COUNTDOWN / LIVE: forfeit — the player stays listed with hp 0, alive
// false, and the robot is disarmed. ENDED: the robot's rules are cleared
// (standalone use again). Not a player: no-op.
func (s *Service) Leave(ctx context.Context, userID, roomID string) (Room, error) {
	s.mu.Lock()
	r, ok := s.rooms[roomID]
	if !ok {
		s.mu.Unlock()
		return Room{}, ErrRoomNotFound
	}
	var effs []effect
	if p := r.playerByUser(userID); p != nil && !p.left {
		switch r.phase {
		case payload.PhaseLobby:
			r.players = slices.DeleteFunc(r.players, func(q *player) bool { return q == p })
		case payload.PhaseCountdown, payload.PhaseLive:
			p.left = true
			wasAlive := p.Alive
			p.HP, p.Alive = 0, false
			if wasAlive {
				effs = append(effs, s.matchRules(r, p))
			}
			effs = append(effs, s.checkEnd(r)...)
		case payload.PhaseEnded:
			p.left = true
			effs = append(effs, s.release(r, p)...)
		}
		s.log.Info("room left", zap.String("room_id", roomID), zap.String("user", userID), zap.String("phase", r.phase))
	}
	view := r.view()
	s.commit(ctx, effs)
	return view, nil
}

// Start moves a LOBBY room with ≥ 2 players to COUNTDOWN (host only):
// LIVE begins at starts_at_ms = now + 3 s and ends at the latest at
// ends_at_ms = starts_at_ms + duration. Every robot gets the match rules,
// armed and MANUAL.
func (s *Service) Start(ctx context.Context, userID, roomID string) (Room, error) {
	s.mu.Lock()
	r, ok := s.rooms[roomID]
	if !ok {
		s.mu.Unlock()
		return Room{}, ErrRoomNotFound
	}
	if r.host != userID {
		s.mu.Unlock()
		return Room{}, ErrNotHost
	}
	if r.phase != payload.PhaseLobby {
		s.mu.Unlock()
		return Room{}, ErrRoomNotJoinable
	}
	if len(r.players) < 2 {
		s.mu.Unlock()
		return Room{}, ErrNotEnoughPlayers
	}
	now := s.now()
	r.phase = payload.PhaseCountdown
	r.startsAt = now.Add(CountdownDuration)
	r.endsAt = r.startsAt.Add(r.duration)
	var effs []effect
	for _, p := range r.players {
		p.HP, p.Score, p.Alive = r.hpStart, 0, true
		effs = append(effs, s.matchRules(r, p))
	}
	view := r.view()
	s.log.Info("match countdown", zap.String("room_id", roomID), zap.Int("players", len(r.players)))
	s.commit(ctx, effs)
	return view, nil
}

// Tick advances COUNTDOWN → LIVE and LIVE → ENDED, forgets old ENDED rooms
// and retries failed desired writes. Run calls it every TickInterval.
func (s *Service) Tick(ctx context.Context) {
	s.mu.Lock()
	now := s.now()
	var effs []effect
	for _, id := range slices.Clone(s.order) {
		r := s.rooms[id]
		switch r.phase {
		case payload.PhaseCountdown:
			if now.Before(r.startsAt) {
				continue
			}
			r.phase = payload.PhaseLive
			s.log.Info("match live", zap.String("room_id", id))
			for _, p := range r.players {
				if !p.left {
					effs = append(effs, s.matchRules(r, p))
				}
			}
			effs = append(effs, s.checkEnd(r)...)
		case payload.PhaseLive:
			effs = append(effs, s.checkEnd(r)...)
		case payload.PhaseEnded:
			if now.Sub(r.endedAt) < endedRetention {
				continue
			}
			for _, p := range r.players {
				effs = append(effs, s.release(r, p)...)
			}
			delete(s.rooms, id)
			s.order = slices.DeleteFunc(s.order, func(x string) bool { return x == id })
		}
	}
	s.applyMu.Lock()
	s.mu.Unlock()
	retry := make([]effect, 0, len(s.dirty))
	for id, u := range s.dirty {
		retry = append(retry, effect{robotID: id, update: u})
	}
	s.apply(ctx, append(retry, effs...))
	s.applyMu.Unlock()
	s.publishMatch(ctx)
}

// Hit applies one referee hit. It counts only in LIVE, with shooter and
// target alive players of the same room, target ≠ shooter, once per
// (shooter, shot_seq): target hp − 1 (out at 0), shooter score + 1.
func (s *Service) Hit(ctx context.Context, h RefereeHit) {
	s.mu.Lock()
	r, shooter := s.activeRoomOf(h.ShooterRobotID)
	if r == nil || r.phase != payload.PhaseLive || h.TargetRobotID == h.ShooterRobotID {
		s.mu.Unlock()
		s.log.Debug("referee hit ignored", zap.String("shooter", h.ShooterRobotID), zap.String("target", h.TargetRobotID))
		return
	}
	target := r.playerByRobot(h.TargetRobotID)
	if target == nil || !shooter.Alive || !target.Alive {
		s.mu.Unlock()
		return
	}
	k := shotKey{h.ShooterRobotID, h.ShotSeq}
	if _, dup := r.shots[k]; dup {
		s.mu.Unlock()
		return
	}
	r.shots[k] = struct{}{}
	target.HP--
	shooter.Score++
	if target.HP <= 0 {
		target.HP, target.Alive = 0, false
	}
	s.log.Info("hit",
		zap.String("room_id", r.id),
		zap.String("shooter", h.ShooterRobotID), zap.String("target", h.TargetRobotID),
		zap.Int64("shot_seq", h.ShotSeq), zap.Int("target_hp", target.HP))
	effs := []effect{s.matchRules(r, target)}
	effs = append(effs, s.checkEnd(r)...)
	s.commit(ctx, effs)
}

// ---- internals (s.mu held) -------------------------------------------------

// commit releases s.mu and applies effs in decision order. Called with s.mu
// held; returns with it released.
func (s *Service) commit(ctx context.Context, effs []effect) {
	s.applyMu.Lock()
	s.mu.Unlock()
	defer s.applyMu.Unlock()
	s.apply(ctx, effs)
}

// apply writes each effect (s.applyMu held). A failed write is kept in
// dirty and retried by Tick until a newer write for that robot succeeds.
func (s *Service) apply(ctx context.Context, effs []effect) {
	for _, e := range effs {
		if _, err := s.auth.SetRules(ctx, e.robotID, e.update); err != nil {
			s.log.Warn("rules write failed (will retry)", zap.String("robot_id", e.robotID), zap.Error(err))
			s.dirty[e.robotID] = e.update
			continue
		}
		delete(s.dirty, e.robotID)
	}
}

// activeRoomOf returns the room (not ENDED) whose player p has robotID and
// has not left, or nil.
func (s *Service) activeRoomOf(robotID string) (*room, *player) {
	for _, id := range s.order {
		r := s.rooms[id]
		if r.phase == payload.PhaseEnded {
			continue
		}
		if p := r.playerByRobot(robotID); p != nil && !p.left {
			return r, p
		}
	}
	return nil, nil
}

// matchRules is the robot's desired write for p's current state in r.
//
//	COUNTDOWN: {COUNTDOWN, hp, ammo_left = ammo_start, cooldown}, armed, MANUAL
//	LIVE:      {LIVE, hp, ammo_left = ammo_start, cooldown}; out → armed false
//	ENDED:     {ENDED, hp, ammo_left 0, cooldown}, armed false
//
// ammo_left stays ammo_start through the match (a refill only happens when
// the value changes); ENDED sets 0 so the next match's ammo_start is a
// change again.
func (s *Service) matchRules(r *room, p *player) effect {
	phase := r.phase
	hp := int64(p.HP)
	ammo := int64(r.ammoStart)
	cd := int64(FireCooldownMs)
	u := turrets.RulesUpdate{Rules: payload.Rules{FireCooldownMs: &cd, MatchPhase: &phase, HP: &hp, AmmoLeft: &ammo}}
	switch {
	case phase == payload.PhaseEnded:
		zero := int64(0)
		u.Rules.AmmoLeft = &zero
		u.Armed = ptr(false)
	case !p.Alive:
		u.Armed = ptr(false)
	case phase == payload.PhaseCountdown:
		u.Armed = ptr(true)
		u.Mode = ptr(payload.ModeManual)
	}
	return effect{robotID: p.RobotID, update: u}
}

// clearRules is the standalone desired rules (match over, robot free).
func clearRules(robotID string) effect {
	return effect{robotID: robotID, update: turrets.RulesUpdate{Rules: payload.Rules{}}}
}

// checkEnd ends a LIVE room when at most one player is alive or time is up.
func (s *Service) checkEnd(r *room) []effect {
	if r.phase != payload.PhaseLive {
		return nil
	}
	alive := 0
	for _, p := range r.players {
		if p.Alive {
			alive++
		}
	}
	if alive > 1 && s.now().Before(r.endsAt) {
		return nil
	}
	r.phase = payload.PhaseEnded
	r.endedAt = s.now()
	r.winner = winner(r.players)
	s.log.Info("match ended", zap.String("room_id", r.id), zap.Stringp("winner", r.winner))
	var effs []effect
	for _, p := range r.players {
		if p.left {
			effs = append(effs, s.release(r, p)...)
		} else {
			effs = append(effs, s.matchRules(r, p))
		}
	}
	return effs
}

// release clears p's robot rules once, unless the robot is already bound
// to another active room (that room owns its rules now).
func (s *Service) release(r *room, p *player) []effect {
	if p.released {
		return nil
	}
	p.released = true
	if other, _ := s.activeRoomOf(p.RobotID); other != nil && other != r {
		return nil
	}
	return []effect{clearRules(p.RobotID)}
}

// releaseEnded releases robotID from ENDED rooms other than r it never
// left (it is joining r now). Then commit's caller owns the rules.
func (s *Service) releaseEnded(robotID string, joining *room) []effect {
	var effs []effect
	for _, id := range s.order {
		r := s.rooms[id]
		if r == joining || r.phase != payload.PhaseEnded {
			continue
		}
		if p := r.playerByRobot(robotID); p != nil && !p.released {
			p.left, p.released = true, true
			effs = append(effs, clearRules(robotID))
		}
	}
	return effs
}

// winner: most hp, then most score; a tie on both → nil.
func winner(ps []*player) *string {
	if len(ps) == 0 {
		return nil
	}
	sorted := slices.Clone(ps)
	slices.SortStableFunc(sorted, func(a, b *player) int {
		if c := cmp.Compare(b.HP, a.HP); c != 0 {
			return c
		}
		return cmp.Compare(b.Score, a.Score)
	})
	if len(sorted) > 1 && sorted[0].HP == sorted[1].HP && sorted[0].Score == sorted[1].Score {
		return nil
	}
	id := sorted[0].UserID
	return &id
}

func (s *Service) email(ctx context.Context, userID string) string {
	if s.users == nil {
		return ""
	}
	u, err := s.users.GetUser(ctx, userID)
	if err != nil {
		return ""
	}
	return u.Email
}

func (r *room) playerByUser(userID string) *player {
	for _, p := range r.players {
		if p.UserID == userID {
			return p
		}
	}
	return nil
}

func (r *room) playerByRobot(robotID string) *player {
	for _, p := range r.players {
		if p.RobotID == robotID {
			return p
		}
	}
	return nil
}

func (r *room) freeColour() string {
	for _, c := range Colours {
		if !slices.ContainsFunc(r.players, func(p *player) bool { return p.Colour == c }) {
			return c
		}
	}
	return Colours[0]
}

func (r *room) view() Room {
	v := Room{
		RoomID: r.id, Name: r.name, HostUserID: r.host, Phase: r.phase,
		MaxPlayers: r.maxPlayers, HPStart: r.hpStart, AmmoStart: r.ammoStart,
		DurationS: int(r.duration / time.Second),
		Players:   make([]Player, 0, len(r.players)),
	}
	if !r.startsAt.IsZero() {
		v.StartsAtMs = ptr(r.startsAt.UnixMilli())
		v.EndsAtMs = ptr(r.endsAt.UnixMilli())
	}
	if r.winner != nil {
		v.WinnerUserID = ptr(*r.winner)
	}
	for _, p := range r.players {
		v.Players = append(v.Players, p.Player)
	}
	return v
}

func ptr[T any](v T) *T { return &v }
