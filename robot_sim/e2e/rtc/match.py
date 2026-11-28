"""Full-match e2e on the arena stack (dev-stack.sh, PLAYERS=2): two aiortc
clients play p1 and p2. p1 creates a room, both join, p1 starts; at LIVE p1
lobs darts over the centre block at p2 until p2 is out → room ENDED, p1 wins.

Usage: python match.py <api> <robot1_id> <robot2_id>
"""
import asyncio, json, sys, time
import requests
from aiortc import RTCPeerConnection, RTCSessionDescription
from aiortc.sdp import candidate_from_sdp

API, R1, R2 = sys.argv[1], sys.argv[2], sys.argv[3]
PASS = FAIL = 0
def ok(c, what):
    global PASS, FAIL
    print(("PASS  " if c else "FAIL  ") + what, flush=True)
    PASS, FAIL = PASS + (1 if c else 0), FAIL + (0 if c else 1)

def login(email):
    t = requests.post(API + "/auth/login", json={"email": email, "password": "password123"}, timeout=5).json()["token"]
    return {"Authorization": "Bearer " + t}

class Player:
    def __init__(self, name, h, rid):
        self.name, self.h, self.rid = name, h, rid
        self.inbox = {"control": [], "fire": []}
        self.chans = {}
        self.yaw_goal = 0; self.pitch_goal = 0
        self.seq = 0; self.fseq = 0
    def call(self, m, path, body=None):
        return requests.request(m, API + path, json=body, headers=self.h, timeout=5)
    def status(self):
        st = [m for m in self.inbox["control"] if m["type"] == "status"]
        return st[-1] if st else None
    async def connect(self):
        s = self.call("POST", f"/turrets/{self.rid}/rtc-session", {}).json()
        self.sid, self.lease, sig = s["session_id"], s["lease"], s["signaling"]["url"]
        self.pc = pc = RTCPeerConnection()
        opened = asyncio.Event()
        @pc.on("datachannel")
        def on_dc(dc):
            self.chans[dc.label] = dc
            @dc.on("message")
            def on_msg(m): self.inbox[dc.label].append(json.loads(m))
            if dc.label == "fire":
                dc.send(json.dumps({"v": 1, "type": "lease", "lease": self.lease})); opened.set()
        @pc.on("track")
        def on_track(t):
            async def drain():
                try:
                    while True: await t.recv()
                except Exception: pass
            asyncio.ensure_future(drain())
        self.call("POST", sig, {"v": 1, "type": "hello"})
        since, t0, got = 0, time.time(), False
        while time.time() - t0 < 10 and not opened.is_set():
            out = self.call("GET", f"{sig}?since={since}").json(); since = out["next"]
            for it in out["items"]:
                m = it["msg"]
                if m["type"] == "offer" and not got:
                    got = True
                    await pc.setRemoteDescription(RTCSessionDescription(m["sdp"], "offer"))
                    await pc.setLocalDescription(await pc.createAnswer())
                    self.call("POST", sig, {"v": 1, "type": "answer", "sdp": pc.localDescription.sdp})
                elif m["type"] == "candidate" and m["candidate"].get("candidate"):
                    c = candidate_from_sdp(m["candidate"]["candidate"].split(":", 1)[1]); c.sdpMid = m["candidate"].get("sdp_mid") or "0"
                    await pc.addIceCandidate(c)
            await asyncio.sleep(0.2)
        return opened.is_set()
    async def loops(self):
        async def aim():
            while True:
                st = self.status()
                y = p = 0.0
                if st:
                    y = max(-1, min(1, (self.yaw_goal - st["yaw_cdeg"]) / 600))
                    p = max(-1, min(1, (self.pitch_goal - st["pitch_cdeg"]) / 600))
                self.seq += 1
                if "control" in self.chans:
                    self.chans["control"].send(json.dumps({"v": 1, "type": "aim", "seq": self.seq, "ts_ms": int(time.time()*1000),
                                                           "yaw": y, "pitch": p, "throttle": 0, "turn": 0}))
                await asyncio.sleep(0.05)
        async def renew():
            while True:
                await asyncio.sleep(2)
                g = self.call("POST", f"/turrets/{self.rid}/lease", {"session_id": self.sid})
                if g.status_code == 200:
                    self.chans["fire"].send(json.dumps({"v": 1, "type": "lease", "lease": g.json()["lease"]}))
        return [asyncio.ensure_future(aim()), asyncio.ensure_future(renew())]
    async def settle(self, timeout=3):
        t0 = time.time()
        while time.time() - t0 < timeout:
            st = self.status()
            if st and abs(st["yaw_cdeg"] - self.yaw_goal) < 40 and abs(st["pitch_cdeg"] - self.pitch_goal) < 40: return True
            await asyncio.sleep(0.05)
        return False
    async def fire(self):
        self.fseq += 1; n = self.fseq
        self.chans["fire"].send(json.dumps({"v": 1, "type": "fire", "seq": n, "ts_ms": int(time.time()*1000)}))
        for _ in range(40):
            await asyncio.sleep(0.05)
            r = [m for m in self.inbox["fire"] if m["type"] == "fire_result" and m["seq"] == n]
            if r: return r[0]
        return None

async def main():
    p1, p2 = Player("p1", login("p1@example.com"), R1), Player("p2", login("p2@example.com"), R2)
    room = p1.call("POST", "/rooms", {"name": "e2e", "max_players": 2, "hp_start": 3, "duration_s": 120}).json()
    rid = room["room_id"]
    ok(p1.call("POST", f"/rooms/{rid}/join", {"robot_id": R1}).status_code == 200, "p1 joins")
    ok(p2.call("POST", f"/rooms/{rid}/join", {"robot_id": R2}).status_code == 200, "p2 joins")
    r = p2.call("POST", f"/rooms/{rid}/start")
    ok(r.status_code == 409 and r.json()["error"]["code"] == "NOT_HOST", "p2 cannot start (NOT_HOST)")
    ok(await p1.connect() and await p2.connect(), "both tanks connected over WebRTC")
    tasks = await p1.loops() + await p2.loops()
    await asyncio.sleep(0.5)
    st = p1.status()
    ok(st and "pose" in st, f"p1 status has arena pose {st and st.get('pose')}")
    ok(p1.call("POST", f"/rooms/{rid}/start").json()["phase"] == "COUNTDOWN", "p1 starts → COUNTDOWN")
    await asyncio.sleep(1.0)
    fr = await p1.fire()
    ok(fr and fr["result"] == "REFUSED", f"fire during COUNTDOWN refused: {fr}")
    t0 = time.time()
    while p1.call("GET", f"/rooms/{rid}").json()["phase"] != "LIVE" and time.time() - t0 < 6: await asyncio.sleep(0.2)
    ok(p1.call("GET", f"/rooms/{rid}").json()["phase"] == "LIVE", "room LIVE")
    await asyncio.sleep(0.5)
    st = p1.status()
    ok(st.get("match_phase") == "LIVE" and st.get("hp") == 3 and st["armed"] and st["mode"] == "MANUAL",
       f"robot rules: LIVE hp 3 armed MANUAL ({st.get('match_phase')}, {st.get('hp')}, {st['armed']}, {st['mode']})")
    # Lost connection mid-match: the lease expires → robot SAFE; reconnecting
    # must re-arm it without the player unlocking by hand.
    for t in tasks[:2]: t.cancel()
    await p1.pc.close()
    t0 = time.time()
    while time.time() - t0 < 15:
        rep = p1.call("GET", f"/turrets/{R1}").json().get("reported", {})
        if rep.get("mode") == "SAFE": break
        await asyncio.sleep(0.5)
    ok(rep.get("mode") == "SAFE" and not rep.get("armed"), f"lease lost mid-match → robot SAFE ({rep.get('mode')}, armed {rep.get('armed')})")
    p1.inbox = {"control": [], "fire": []}; p1.chans = {}
    ok(await p1.connect(), "p1 reconnects")
    tasks[:2] = await p1.loops()
    await asyncio.sleep(1.5)
    st = p1.status()
    ok(st and st["mode"] == "MANUAL" and st["armed"] and st.get("hp") == 3,
       f"re-armed on reconnect without unlocking ({st and st['mode']}, armed {st and st['armed']})")
    # p2 sits behind the centre block on the diagonal: lob over it.
    hits, shots, pitch = 0, 0, 2000
    pitches = [2300, 2500, 2400, 2600, 2200, 2700, 2100, 2800, 2000, 2900]
    i = 0
    while hits < 3 and shots < 18:
        p1.pitch_goal = pitches[i % len(pitches)]; await p1.settle()
        hp_before = {pl["robot_id"]: pl["hp"] for pl in p1.call("GET", f"/rooms/{rid}").json()["players"]}[R2]
        fr = await p1.fire(); shots += 1
        await asyncio.sleep(1.3)
        room = p1.call("GET", f"/rooms/{rid}").json()
        hp = {pl["robot_id"]: pl["hp"] for pl in room["players"]}[R2]
        if hp < hp_before:
            hits += 1; print(f"  hit at pitch {p1.pitch_goal/100:.0f}° → p2 hp {hp}", flush=True)
        else:
            i += 1
        await asyncio.sleep(max(0, 0.6 - 1.3))
        if room["phase"] == "ENDED": break
    room = p1.call("GET", f"/rooms/{rid}").json()
    ok(hits >= 1, f"referee hit counted (hits {hits} in {shots} shots)")
    s = {pl["robot_id"]: pl for pl in room["players"]}
    ok(s[R1]["score"] == hits, f"p1 score = hits ({s[R1]['score']})")
    ok(room["phase"] == "ENDED" and room["winner_user_id"] == s[R1]["user_id"], f"match ENDED, p1 wins (phase {room['phase']})")
    await asyncio.sleep(0.6)
    st2 = p2.status()
    ok(st2.get("hp") == 0 and not st2["armed"], f"p2 robot out: hp {st2.get('hp')} armed {st2['armed']}")
    p1.call("POST", f"/rooms/{rid}/leave"); p2.call("POST", f"/rooms/{rid}/leave")
    for t in tasks: t.cancel()
    await p1.pc.close(); await p2.pc.close()

asyncio.run(main())
print(f"\n{PASS} passed, {FAIL} failed"); sys.exit(1 if FAIL else 0)
