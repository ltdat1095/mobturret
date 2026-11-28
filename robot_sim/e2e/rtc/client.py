"""Real-time plane e2e client: plays the app against server + robot_sim.

Signaling type `relay` (contracts/rtc/README.md): hello → robot offer →
answer; lease first on `fire`; aim at 20 Hz on `control`; fire → fire_result;
renew via POST /lease; stop renewing → robot drops to SAFE. Video: the
offer carries a sendonly H.264 track; >= 20 frames must decode (640x360).

Usage: python client.py <api> <email> <password> <claim_qr_json>
"""
import asyncio
import json
import sys
import time

import requests
from aiortc import RTCPeerConnection, RTCSessionDescription
from aiortc.sdp import candidate_from_sdp

API, EMAIL, PW, CLAIM = sys.argv[1], sys.argv[2], sys.argv[3], json.loads(sys.argv[4])
RID = CLAIM["robot_id"]
H = {}
PASS = FAIL = 0


def ok(cond, what):
    global PASS, FAIL
    print(("PASS  " if cond else "FAIL  ") + what, flush=True)
    if cond:
        PASS += 1
    else:
        FAIL += 1


def call(method, path, body=None, expect=None):
    r = requests.request(method, API + path, json=body, headers=H, timeout=5)
    if expect is not None and r.status_code != expect:
        print(f"  {method} {path} -> {r.status_code} {r.text}", flush=True)
    return r


async def main():
    requests.post(API + "/auth/signup", json={"email": EMAIL, "password": PW}, timeout=5)
    tok = requests.post(API + "/auth/login", json={"email": EMAIL, "password": PW}, timeout=5).json()["token"]
    H["Authorization"] = "Bearer " + tok
    ok(call("POST", "/turrets/claim", CLAIM, 200).status_code == 200, "claim")
    ok(call("PATCH", f"/turrets/{RID}/desired", {"mode": "MANUAL", "armed": True}, 202).status_code == 202,
       "PATCH MANUAL + armed")
    await asyncio.sleep(1.0)

    s = call("POST", f"/turrets/{RID}/rtc-session", {}, 200).json()
    ok(s["signaling"]["type"] == "relay" and s["session_id"] and s["lease_exp_ms"] > time.time() * 1000,
       f"rtc-session: relay, session_id, lease_exp_ms (ttl {(s['lease_exp_ms'] - time.time()*1000)/1000:.1f}s)")
    sig = s["signaling"]["url"]
    lease = s["lease"]

    pc = RTCPeerConnection()
    chans, inbox = {}, {"control": [], "fire": []}
    opened = asyncio.Event()
    video = {"track": None, "frames": [], "sizes": set(), "first": None}

    async def consume(track):
        while True:
            try:
                f = await track.recv()
            except Exception:
                return
            now = time.time()
            if video["first"] is None:
                video["first"] = now
            video["frames"].append(now)
            video["sizes"].add((f.width, f.height))

    @pc.on("track")
    def on_track(track):
        if track.kind == "video":
            video["track"] = track
            asyncio.ensure_future(consume(track))

    @pc.on("datachannel")
    def on_dc(dc):
        chans[dc.label] = dc

        @dc.on("message")
        def on_msg(m):
            inbox[dc.label].append(json.loads(m))

        if dc.label == "fire":
            # Lease is the FIRST message on `fire`.
            dc.send(json.dumps({"v": 1, "type": "lease", "lease": lease}))
            opened.set()

    call("POST", sig, {"v": 1, "type": "hello"}, 202)
    since, got_offer, t0 = 0, False, time.time()
    while time.time() - t0 < 10 and not opened.is_set():
        out = call("GET", f"{sig}?since={since}", None, 200).json()
        since = out["next"]
        for it in out["items"]:
            m = it["msg"]
            if m["type"] == "offer" and not got_offer:
                got_offer = True
                ok(m.get("v") == 1, "robot offer carries v=1")
                sdp = m["sdp"]
                ok("m=video" in sdp and "H264/90000" in sdp and "a=sendonly" in sdp
                   and "packetization-mode=1" in sdp, "offer has a sendonly H.264 video m-line")
                await pc.setRemoteDescription(RTCSessionDescription(m["sdp"], "offer"))
                await pc.setLocalDescription(await pc.createAnswer())
                call("POST", sig, {"v": 1, "type": "answer", "sdp": pc.localDescription.sdp}, 202)
            elif m["type"] == "candidate":
                c = m["candidate"]
                ok(isinstance(c, dict) and "sdp_mid" in c, "robot candidate is nested (sdp_mid)") if not hasattr(main, "_c") else None
                main._c = True
                if c.get("candidate"):
                    cand = candidate_from_sdp(c["candidate"].split(":", 1)[1])
                    cand.sdpMid = c.get("sdp_mid") or "0"
                    await pc.addIceCandidate(cand)
        await asyncio.sleep(0.2)
    ok(got_offer, "offer received via relay")
    ok(opened.is_set(), f"data channels open ({sorted(chans)}) in {time.time()-t0:.1f}s")
    if not opened.is_set():
        return

    await asyncio.sleep(0.5)
    acks = [m for m in inbox["fire"] if m["type"] == "lease_ack"]
    ok(acks and acks[0]["ok"] is True, f"lease_ack ok: {acks[:1]}")

    # Video: >= 20 decoded frames within a few seconds of the track opening.
    ok(video["track"] is not None, "remote video track arrived")
    t_v = time.time()
    while time.time() - t_v < 6 and len(video["frames"]) < 20:
        await asyncio.sleep(0.1)
    fr_t = video["frames"]
    ok(len(fr_t) >= 20, f"decoded {len(fr_t)} video frames (>= 20), first after {((video['first'] or t_v) - t0):.1f}s")
    ok(video["sizes"] == {(640, 360)}, f"video frame size {sorted(video['sizes'])}")

    # aim full right for 1.5 s at 20 Hz.
    def status():
        st = [m for m in inbox["control"] if m["type"] == "status"]
        return st[-1] if st else None

    seq = 0
    y0 = status()["yaw_cdeg"]
    ok(status()["controller"].startswith("user:") and status()["lease_exp_ms"] > 0, "status shows our lease")
    for _ in range(30):
        seq += 1
        chans["control"].send(json.dumps({"v": 1, "type": "aim", "seq": seq, "ts_ms": int(time.time()*1000),
                                          "yaw": 1.0, "pitch": 0.0}))
        await asyncio.sleep(0.05)
    y1 = status()["yaw_cdeg"]
    ok(y1 - y0 > 2500, f"aim yaw=+1 for 1.5 s moved {y1 - y0} cdeg (cap 3000/s)")
    n_status = len([m for m in inbox["control"] if m["type"] == "status"])
    ok(n_status >= 15, f"status messages received: {n_status}")

    # Dead-man: stop sending; turret stops.
    await asyncio.sleep(0.6)
    y2 = status()["yaw_cdeg"]
    await asyncio.sleep(0.6)
    ok(status()["yaw_cdeg"] == y2, f"dead-man: no aim → turret holds at {y2}")

    chans["fire"].send(json.dumps({"v": 1, "type": "fire", "seq": 1, "ts_ms": int(time.time()*1000)}))
    await asyncio.sleep(0.5)
    fr = [m for m in inbox["fire"] if m["type"] == "fire_result"]
    ok(fr and fr[0]["seq"] == 1 and fr[0]["result"] == "FIRED", f"fire_result: {fr[:1]}")

    g = call("POST", f"/turrets/{RID}/lease", {"session_id": s["session_id"]}, 200).json()
    chans["fire"].send(json.dumps({"v": 1, "type": "lease", "lease": g["lease"]}))
    await asyncio.sleep(0.4)
    acks = [m for m in inbox["fire"] if m["type"] == "lease_ack"]
    ok(len(acks) >= 2 and acks[-1]["ok"] and acks[-1]["lease_exp_ms"] == g["lease_exp_ms"], "renewed lease accepted")

    r = call("POST", f"/turrets/{RID}/lease", {"session_id": "00000000-0000-4000-8000-000000000000"})
    ok(r.status_code == 409 and r.json()["error"]["code"] == "LEASE_HELD", "renew with a wrong session → 409 LEASE_HELD")

    # Stop renewing: lease expires → robot SAFE + disarmed.
    exp = g["lease_exp_ms"] / 1000
    await asyncio.sleep(max(0, exp - time.time()) + 1.5)
    t = call("GET", f"/turrets/{RID}", None, 200).json()
    rep = t.get("reported", {})
    ok(rep.get("mode") == "SAFE" and rep.get("armed") is False, f"lease expired → reported SAFE/disarmed ({rep.get('mode')}, armed={rep.get('armed')})")
    st = status()
    ok(st["lease_exp_ms"] == 0 and st["controller"] == "none", "status: lease gone")

    # Receive fps over the whole session (steady-state, excludes startup).
    fr_t = video["frames"]
    if len(fr_t) > 30:
        tail = fr_t[10:]
        fps = (len(tail) - 1) / (tail[-1] - tail[0])
        ok(fps >= 20, f"video receive rate {fps:.1f} fps over {len(fr_t)} frames")

    call("DELETE", f"/turrets/{RID}/lease?session_id={s['session_id']}", None, 204)
    await pc.close()


asyncio.run(main())
print(f"\n{PASS} passed, {FAIL} failed")
sys.exit(1 if FAIL else 0)
