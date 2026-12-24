#!/usr/bin/env python3
"""Kara Kutu G154-C: Android Miracast (standart WFD TCP 7236 RTSP -> RTP -> H.264) uctan uca sim testi."""
import os, socket, subprocess, sys, tempfile, time

BIN = sys.argv[1]
TS = sys.argv[2] if len(sys.argv) > 2 else os.environ.get("KK_TEST_TS", "t720p60.ts")
assert os.path.exists(TS), "test ts yok"

with tempfile.TemporaryDirectory() as td:
    fb = os.path.join(td, "fb.raw")
    env = os.environ.copy()
    env["KK_FB_SINAMA"] = "1"
    env["KK_FB"] = fb
    wfd_port = 17236
    rtp_port = 29000
    cmd = [BIN, "--sim-mdns", "25353", "--sim-ip", "127.0.0.1",
           "--mice-port", "17250", "--wfd-rtsp-port", str(wfd_port),
           "--rtp-port", str(rtp_port), "--mod", "720p60", "--olcek", "uzat",
           "--sure", "8"]
    p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=env)
    try:
        time.sleep(0.5)
        s = socket.create_connection(("127.0.0.1", wfd_port), timeout=3)
        s.settimeout(3)

        rx_buf = [b""]
        def rx_msg():
            while b"\r\n\r\n" not in rx_buf[0]:
                c = s.recv(4096)
                if not c: break
                rx_buf[0] += c
            hdr, rest = rx_buf[0].split(b"\r\n\r\n", 1)
            cl = 0
            for ln in hdr.decode().split("\r\n"):
                if ln.lower().startswith("content-length:"):
                    cl = int(ln.split(":", 1)[1].strip())
            while len(rest) < cl:
                c = s.recv(4096)
                if not c: break
                rest += c
            rx_buf[0] = rest[cl:]
            return hdr.decode(), rest[:cl].decode()

        # M1 Source -> Sink OPTIONS
        s.sendall(b"OPTIONS * RTSP/1.0\r\nCSeq: 1\r\nRequire: org.wfa.wfd1.0\r\n\r\n")
        h1, _ = rx_msg()
        assert "200 OK" in h1, h1
        # Sink -> Source M2 OPTIONS
        h2, _ = rx_msg()
        assert "OPTIONS *" in h2, h2
        s.sendall(b"RTSP/1.0 200 OK\r\nCSeq: 1\r\nPublic: org.wfa.wfd1.0, SETUP, TEARDOWN, PLAY, PAUSE, GET_PARAMETER, SET_PARAMETER\r\n\r\n")
        # M3 GET_PARAMETER
        b3 = b"wfd_video_formats\r\nwfd_client_rtp_ports\r\n"
        s.sendall(f"GET_PARAMETER rtsp://localhost/wfd1.0 RTSP/1.0\r\nCSeq: 2\r\nContent-Type: text/parameters\r\nContent-Length: {len(b3)}\r\n\r\n".encode() + b3)
        h3, r3 = rx_msg()
        assert "200 OK" in h3 and f"unicast {rtp_port}" in r3, (h3, r3)
        # M4 + M5
        b4 = f"wfd_video_formats: 00 00 01 04 00000040 00000000 00000000 00 0000 0000 00 none none\r\nwfd_presentation_URL: rtsp://127.0.0.1/wfd1.0/streamid=0 none\r\nwfd_client_rtp_ports: RTP/AVP/UDP;unicast {rtp_port} 0 mode=play\r\nwfd_trigger_method: SETUP\r\n".encode()
        s.sendall(f"SET_PARAMETER rtsp://localhost/wfd1.0 RTSP/1.0\r\nCSeq: 3\r\nContent-Type: text/parameters\r\nContent-Length: {len(b4)}\r\n\r\n".encode() + b4)
        h4, _ = rx_msg()
        assert "200 OK" in h4, h4
        # Sink -> Source M6 SETUP
        h6, _ = rx_msg()
        assert "SETUP " in h6, h6
        s.sendall(b"RTSP/1.0 200 OK\r\nCSeq: 2\r\nSession: 12345678\r\nTransport: RTP/AVP/UDP;unicast;client_port=29000;server_port=29002\r\n\r\n")
        # Sink -> Source M7 PLAY
        h7, _ = rx_msg()
        assert "PLAY " in h7, h7
        s.sendall(b"RTSP/1.0 200 OK\r\nCSeq: 3\r\nSession: 12345678\r\n\r\n")

        # Send first 30 TS chunks over RTP/UDP
        us = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        data = open(TS, "rb").read(188 * 7 * 40)
        seq = 1
        for off in range(0, len(data), 188 * 7):
            chunk = data[off:off + 188 * 7]
            rtp = bytes([0x80, 33, (seq >> 8) & 0xff, seq & 0xff, 0, 0, 0, seq & 0xff, 0x11, 0x22, 0x33, 0x44]) + chunk
            us.sendto(rtp, ("127.0.0.1", rtp_port))
            seq += 1
            time.sleep(0.01)
        us.close()
        time.sleep(0.5)
        s.close()
    finally:
        p.terminate()
        out, _ = p.communicate(timeout=5)
    assert "WFD_RTSP_OLAY kabul port=17236" in out, out
    assert "RTSP_DURUM=AKIS" in out, out
    assert "kare_coz=" in out and "kare_coz=0 " not in out, out
    assert "coz_hata=0" in out, out
    for ln in out.splitlines():
        if ln.startswith(("WFD_RTSP_OLAY", "RTSP_DURUM", "E3_OZET")):
            print(" ", ln[:140])
    print("test-wfd-p2p-sim: GECTI (Android Miracast TCP 7236 -> RTP -> H.264 OK)")
