# Headless camera/WebRTC check (real Chrome as the viewer)

Proves the board's video track end to end: login -> rtc-session -> relay
signaling -> decoded frames, using the same browser WebRTC stack as the app.
Do NOT use aiortc for this: its DTLS handshake with the board's libdatachannel
never completed (2026-12-05), Chrome's does.

    cd gun_bot_controller/tools/camera_check && python3 collect.py &    # writes result.json
    google-chrome --headless=new --no-sandbox --user-data-dir=/tmp/chk \
      --disable-features=WebRtcHideLocalIpsWithMdns --autoplay-policy=no-user-gesture-required \
      "http://127.0.0.1:18099/index.html?api=http://localhost:18088&email=<user>&pw=<pw>&rid=<robot>&res=http://127.0.0.1:18099/r"

`result.json`: `frames`, `w`x`h`, `dataChannelOpen`. Close the app's Control
screen first: a second session for the same robot supersedes the first (409
LEASE_HELD). `RTC_LOG=debug` on the robot prints libdatachannel's ICE/DTLS log.
