#!/usr/bin/env python3
"""G138 MS-MICE E3 uctan uca masa sinamasi:
1) ffmpeg ile gercek 1280x720@30 H.264 CBP L3.2 MPEG-TS (4 renk kadranli) uretir.
2) Cevrimdisi --ts-girdi: yatay (90° CW -> 1080x1920) ve dikey (1080x607) piksel/renk/kenar dogrulamasi + PNG.
3) Canli kk-kabuk + kk-mice-e3 ayni fb0 dosyasinda: mDNS -> TCP 7250 SOURCE_READY -> RTSP M1-M7 ->
   RFC 3550 RTP/MP2T (7x188 B) akis -> kabuk fb0'i devreder ve bozmaz -> uyanik-tut yenilenir ->
   STOP_PROJECTION -> kabuk ekrani otomatik geri alir.
4) Cokme guvenligi: stale PID (SIGKILL) sonrasi kabuk ekrani otomatik geri alir.
5) Kural 22 sizinti denetimi.
"""
import os, sys, time, struct, socket, signal, zlib, tempfile, shutil, subprocess, threading

ROOT = os.path.dirname(os.path.abspath(__file__))
BIN_E3 = os.environ.get("KK_E3_BIN", os.path.join(ROOT, "build-host", "kk-mice-e3-host"))
BIN_KABUK = os.environ.get("KK_KABUK_BIN", os.path.join(ROOT, "..", "kabuk", "build-host", "kk-kabuk"))
GOR_DIR = os.environ.get("KK_E3_GOR_DIR", os.path.join(tempfile.gettempdir(), "kk-e3-sim-out"))
FB_W, FB_H = 1080, 2312

os.makedirs(GOR_DIR, exist_ok=True)


def png_kaydet(fb_path, png_path, w=FB_W, h=FB_H):
    with open(fb_path, "rb") as f:
        raw = f.read(w * h * 4)
    rows = bytearray()
    for y in range(h):
        rows.append(0)  # filter None
        r = raw[y * w * 4 : (y + 1) * w * 4]
        # XRGB8888 LE -> bytes [B, G, R, X] -> RGB
        rgb = bytearray(w * 3)
        rgb[0::3] = r[2::4]
        rgb[1::3] = r[1::4]
        rgb[2::3] = r[0::4]
        rows.extend(rgb)

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xffffffff)

    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    idat = zlib.compress(bytes(rows), 4)
    with open(png_path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", idat) + chunk(b"IEND", b""))


def fb_piksel(fb_path, x, y, w=FB_W):
    with open(fb_path, "rb") as f:
        f.seek((y * w + x) * 4)
        b, g, r, _ = f.read(4)
    return (r, g, b)


def fb_bolge_ort(fb_path, x0, y0, x1, y1, w=FB_W):
    rs = gs = bs = n = 0
    with open(fb_path, "rb") as f:
        for y in range(y0, y1, 8):
            f.seek((y * w + x0) * 4)
            row = f.read((x1 - x0) * 4)
            for x in range(0, (x1 - x0), 8):
                b, g, r, _ = row[x * 4 : x * 4 + 4]
                rs += r; gs += g; bs += b; n += 1
    return (rs // n, gs // n, bs // n)


def ts_uret(ts_path):
    # 1280x720 30fps, 3 sn (90 kare): TL=Red, TR=Green, BL=Blue, BR=Yellow
    fc = (
        "color=c=0xE02020:s=640x360:r=30:d=3[tl];"
        "color=c=0x20D020:s=640x360:r=30:d=3[tr];"
        "color=c=0x2040E8:s=640x360:r=30:d=3[bl];"
        "color=c=0xE8E020:s=640x360:r=30:d=3[br];"
        "[tl][tr]hstack=inputs=2[top];"
        "[bl][br]hstack=inputs=2[bot];"
        "[top][bot]vstack=inputs=2,format=yuv420p[v]"
    )
    cmd = [
        "ffmpeg", "-y", "-hide_banner", "-loglevel", "error",
        "-filter_complex", fc, "-map", "[v]",
        "-c:v", "libx264", "-profile:v", "baseline", "-level", "3.2",
        "-pix_fmt", "yuv420p", "-g", "30", "-bf", "0", "-tune", "zerolatency",
        "-colorspace", "bt709", "-color_primaries", "bt709", "-color_trc", "bt709",
        "-color_range", "tv", "-mpegts_service_id", "1", "-f", "mpegts", ts_path,
    ]
    subprocess.run(cmd, check=True)
    assert os.path.getsize(ts_path) > 10000 and os.path.getsize(ts_path) % 188 == 0


def dns_q_build(name, qtype):
    out = bytearray(struct.pack(">HHHHHH", 0, 0, 1, 0, 0, 0))
    for lbl in name.split("."):
        b = lbl.encode()
        out.append(len(b))
        out.extend(b)
    out.append(0)
    out.extend(struct.pack(">HH", qtype, 1))
    return bytes(out)


def mice_msg(cmd, tlvs):
    body = bytearray([0x01, cmd])
    for t, val in tlvs:
        body.append(t)
        body.extend(struct.pack(">H", len(val)))
        body.extend(val)
    return struct.pack(">H", 2 + len(body)) + bytes(body)


class RtspReader:
    def __init__(self, conn):
        self.conn = conn
        self.buf = b""

    def read_msg(self):
        while b"\r\n\r\n" not in self.buf:
            ch = self.conn.recv(4096)
            if not ch:
                return "", ""
            self.buf += ch
        h, rest = self.buf.split(b"\r\n\r\n", 1)
        cl = 0
        for line in h.decode().split("\r\n"):
            if line.lower().startswith("content-length:"):
                cl = int(line.split(":", 1)[1].strip())
        while len(rest) < cl:
            ch = self.conn.recv(4096)
            if not ch:
                break
            rest += ch
        body = rest[:cl]
        self.buf = rest[cl:]
        return h.decode(), body.decode()


def ozet_coz(out):
    for line in out.splitlines():
        if line.startswith("E3_OZET "):
            d = {}
            for kv in line.split()[1:]:
                k, v = kv.split("=", 1)
                d[k] = v
            return d
    raise AssertionError(f"E3_OZET bulunamadi:\n{out}")


def test_yatay_renkler(fb_path):
    # Ust/alt siyah kenar (0..195 ve 2116..2311)
    assert fb_bolge_ort(fb_path, 100, 30, 980, 170) == (0, 0, 0), "ust kenar siyah degil"
    assert fb_bolge_ort(fb_path, 100, 2140, 980, 2280) == (0, 0, 0), "alt kenar siyah degil"
    # 90° CW: TL(Red)->ust-sag, TR(Green)->alt-sag, BL(Blue)->ust-sol, BR(Yellow)->alt-sol
    us_sag = fb_bolge_ort(fb_path, 650, 300, 980, 1000)
    al_sag = fb_bolge_ort(fb_path, 650, 1300, 980, 2000)
    us_sol = fb_bolge_ort(fb_path, 100, 300, 430, 1000)
    al_sol = fb_bolge_ort(fb_path, 100, 1300, 430, 2000)
    assert us_sag[0] > 180 and us_sag[1] < 60 and us_sag[2] < 60, f"ust-sag kirmizi degil: {us_sag}"
    assert al_sag[1] > 170 and al_sag[0] < 60 and al_sag[2] < 60, f"alt-sag yesil degil: {al_sag}"
    assert us_sol[2] > 180 and us_sol[0] < 60 and us_sol[1] < 90, f"ust-sol mavi degil: {us_sol}"
    assert al_sol[0] > 180 and al_sol[1] > 180 and al_sol[2] < 70, f"alt-sol sari degil: {al_sol}"
    return us_sag, al_sag, us_sol, al_sol


def test_dikey_renkler(fb_path):
    assert fb_bolge_ort(fb_path, 100, 100, 980, 700) == (0, 0, 0), "dikey ust siyah degil"
    assert fb_bolge_ort(fb_path, 100, 1600, 980, 2200) == (0, 0, 0), "dikey alt siyah degil"
    # 1080x607 -> oy = (2312 - 607)//2 = 852
    tl = fb_bolge_ort(fb_path, 100, 900, 450, 1100)
    tr = fb_bolge_ort(fb_path, 630, 900, 980, 1100)
    bl = fb_bolge_ort(fb_path, 100, 1200, 450, 1400)
    br = fb_bolge_ort(fb_path, 630, 1200, 980, 1400)
    assert tl[0] > 180 and tl[1] < 60 and tl[2] < 60, f"dikey TL kirmizi degil: {tl}"
    assert tr[1] > 170 and tr[0] < 60 and tr[2] < 60, f"dikey TR yesil degil: {tr}"
    assert bl[2] > 180 and bl[0] < 60 and bl[1] < 90, f"dikey BL mavi degil: {bl}"
    assert br[0] > 180 and br[1] > 180 and br[2] < 70, f"dikey BR sari degil: {br}"


def free_port(tcp=True):
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM if tcp else socket.SOCK_DGRAM)
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def main():
    tmp = tempfile.mkdtemp(prefix="kk-g138-")
    try:
        ts_path = f"{tmp}/test-720p30.ts"
        ts_uret(ts_path)
        ts_data = open(ts_path, "rb").read()
        print(f"[1/5] 720p30 H.264 MPEG-TS uretildi: {len(ts_data)} B ({len(ts_data)//188} TS paketi)")

        # --- Test 1: cevrimdisi yatay ve dikey cozme + fb0 cizim ---
        fb_y = f"{tmp}/fb-yatay.raw"
        env_y = os.environ.copy()
        env_y.update({"KK_FB": fb_y, "KK_FB_SINAMA": "1", "KK_MICE_EKRAN_DOSYA": f"{tmp}/ekran-y"})
        r = subprocess.run([BIN_E3, "--ts-girdi", ts_path, "--yon", "yatay", "--threads", "4"],
                           env=env_y, capture_output=True, text=True, check=True)
        oz_y = ozet_coz(r.stdout)
        assert int(oz_y["kare_coz"]) == 90, f"yatay kare_coz={oz_y['kare_coz']}"
        assert int(oz_y["kare_ciz"]) >= 1 and oz_y["son_w"] == "1280" and oz_y["son_h"] == "720"
        assert not os.path.exists(f"{tmp}/ekran-y"), "ekran-aktif cikista silinmedi"
        renk_y = test_yatay_renkler(fb_y)
        png_kaydet(fb_y, f"{GOR_DIR}/e3-yatay.png")
        print(f"[2/5] YATAY 90° CW GECTI: cozucu={oz_y['cozucu']} kare={oz_y['kare_coz']}/{oz_y['kare_ciz']} coz={oz_y['coz_ms']}ms ciz={oz_y['ciz_ms']}ms renk={renk_y}")

        fb_d = f"{tmp}/fb-dikey.raw"
        env_d = os.environ.copy()
        env_d.update({"KK_FB": fb_d, "KK_FB_SINAMA": "1", "KK_MICE_EKRAN_DOSYA": f"{tmp}/ekran-d"})
        r = subprocess.run([BIN_E3, "--ts-girdi", ts_path, "--yon", "dikey", "--threads", "4"],
                           env=env_d, capture_output=True, text=True, check=True)
        oz_d = ozet_coz(r.stdout)
        assert int(oz_d["kare_coz"]) == 90
        test_dikey_renkler(fb_d)
        png_kaydet(fb_d, f"{GOR_DIR}/e3-dikey.png")
        print(f"[3/5] DIKEY GECTI: kare={oz_d['kare_coz']}/{oz_d['kare_ciz']} coz={oz_d['coz_ms']}ms ciz={oz_d['ciz_ms']}ms")

        # --- Test 2: Canli kk-kabuk + kk-mice-e3 uctan uca RTP + ekran devretme & geri alma ---
        fb_c = f"{tmp}/fb-canli.raw"
        open(fb_c, "wb").close()
        ekran_f = f"{tmp}/ekran-aktif"
        idle_d = f"{tmp}/idle"
        os.makedirs(idle_d, exist_ok=True)
        # Kabuk icin parlaklik > 0 sahte sysfs
        bl_f = f"{tmp}/brightness"
        open(bl_f, "w").write("800\n")
        drm_f = f"{tmp}/drm_durum"
        open(drm_f, "w").write("askida=0\n")
        env_k = os.environ.copy()
        env_k.update({
            "KK_FB": fb_c, "KK_FB_SINAMA": "1",
            "KK_PARLAK": bl_f, "KK_DRM_DURUM": drm_f,
            "KK_RUN": idle_d, "KK_MICE_EKRAN_DOSYA": ekran_f,
            "KK_KILIT_DOSYA": f"{tmp}/kilit-yok",
            "KK_TEMA": f"{tmp}/tema-yok",
        })
        kabuk_p = subprocess.Popen([BIN_KABUK, "--konsol-yok"], env=env_k,
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        time.sleep(1.5)
        assert kabuk_p.poll() is None, "kk-kabuk erken kapandi"
        # Kabuk cizdi mi? Ust bolge (0..180) tamamen siyah olmamali
        k_ust_once = fb_bolge_ort(fb_c, 100, 20, 980, 170)
        assert k_ust_once != (0, 0, 0), f"kk-kabuk cizmedi: {k_ust_once}"

        mdns_p = free_port(tcp=False)
        mice_p = free_port(tcp=True)
        rtp_p = free_port(tcp=False)
        rtsp_p = free_port(tcp=True)

        env_e3 = os.environ.copy()
        env_e3.update({
            "KK_FB": fb_c, "KK_FB_SINAMA": "1",
            "KK_MICE_EKRAN_DOSYA": ekran_f, "KK_IDLE_RUN": idle_d,
        })
        e3_p = subprocess.Popen(
            [BIN_E3, "--sim-mdns", str(mdns_p), "--sim-ip", "127.0.0.1",
             "--mice-port", str(mice_p), "--rtp-port", str(rtp_p),
             "--yon", "yatay", "--threads", "4", "--sure", "30"],
            env=env_e3, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        )
        time.sleep(0.5)

        # Sahte Windows RTSP sunucusu + RTP/MP2T akis gonderici
        rtsp_ok = threading.Event()
        rtp_gonderildi = threading.Event()
        rtp_hedef = [rtp_p]

        def rtsp_srv():
            ls = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            ls.bind(("127.0.0.1", rtsp_p))
            ls.listen(1)
            ls.settimeout(10)
            c, _ = ls.accept()
            c.settimeout(10)
            rd = RtspReader(c)
            # M1
            c.sendall(b"OPTIONS * RTSP/1.0\r\nCSeq: 1\r\nRequire: org.wfa.wfd1.0\r\n\r\n")
            h, _ = rd.read_msg(); assert "200 OK" in h
            # M2
            h, _ = rd.read_msg(); assert h.startswith("OPTIONS ")
            c.sendall(b"RTSP/1.0 200 OK\r\nCSeq: 1\r\nPublic: org.wfa.wfd1.0, SETUP, TEARDOWN, PLAY, GET_PARAMETER, SET_PARAMETER\r\n\r\n")
            # M3
            body_m3 = b"wfd_video_formats\r\nwfd_client_rtp_ports\r\nwfd_audio_codecs\r\n"
            c.sendall(f"GET_PARAMETER rtsp://127.0.0.1/wfd1.0 RTSP/1.0\r\nCSeq: 2\r\nContent-Type: text/parameters\r\nContent-Length: {len(body_m3)}\r\n\r\n".encode() + body_m3)
            h, b = rd.read_msg(); assert "200 OK" in h and "wfd_client_rtp_ports" in b
            assert "wfd_video_formats: 28 00 01 02 00000020 00000000 00000000" in b, f"M3 vfmt beklenmeyen: {b}"
            # M4
            body_m4 = (
                b"wfd_video_formats: 28 00 01 02 00000020 00000000 00000000 00 0000 0000 00 none none\r\n"
                b"wfd_presentation_URL: rtsp://127.0.0.1/wfd1.0/streamid=0 none\r\n"
            )
            c.sendall(f"SET_PARAMETER rtsp://127.0.0.1/wfd1.0 RTSP/1.0\r\nCSeq: 3\r\nContent-Type: text/parameters\r\nContent-Length: {len(body_m4)}\r\n\r\n".encode() + body_m4)
            h, _ = rd.read_msg(); assert "200 OK" in h
            # M5
            body_m5 = b"wfd_trigger_method: SETUP\r\n"
            c.sendall(f"SET_PARAMETER rtsp://127.0.0.1/wfd1.0 RTSP/1.0\r\nCSeq: 4\r\nContent-Type: text/parameters\r\nContent-Length: {len(body_m5)}\r\n\r\n".encode() + body_m5)
            h, _ = rd.read_msg(); assert "200 OK" in h
            # M6
            h, _ = rd.read_msg(); assert h.startswith("SETUP ")
            c.sendall(b"RTSP/1.0 200 OK\r\nCSeq: 2\r\nSession: E3SESS01\r\nTransport: RTP/AVP/UDP;unicast;client_port=%d\r\n\r\n" % rtp_p)
            # M7
            h, _ = rd.read_msg(); assert h.startswith("PLAY ")
            c.sendall(b"RTSP/1.0 200 OK\r\nCSeq: 3\r\nSession: E3SESS01\r\n\r\n")
            rtsp_ok.set()

            # RFC 3550 RTP/MP2T (PT=33, 7x188 B) uzerinden tum TS'i gonder
            us = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            seq = 1
            ts_clk = 90000
            chunk_sz = 7 * 188
            for off in range(0, len(ts_data), chunk_sz):
                pay = ts_data[off : off + chunk_sz]
                rtp_hdr = struct.pack(">BBHII", 0x80, 33, seq & 0xffff, ts_clk & 0xffffffff, 0x11223344)
                us.sendto(rtp_hdr + pay, ("127.0.0.1", rtp_hedef[0]))
                seq += 1
                ts_clk += 3000
                if seq % 4 == 0:
                    time.sleep(0.004)
            us.close()
            rtp_gonderildi.set()

            # Teardown bekle
            try:
                h, _ = rd.read_msg()
            except Exception:
                pass
            c.close(); ls.close()

        th = threading.Thread(target=rtsp_srv, daemon=True)
        th.start()

        # mDNS sorgu
        ms = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        ms.settimeout(3)
        ms.sendto(dns_q_build("_display._tcp.local", 12), ("127.0.0.1", mdns_p))
        m_resp, _ = ms.recvfrom(1500)
        assert m_resp[2] == 0x84 and b"Kara Kutu" in m_resp
        ms.close()

        # TCP 7250 SOURCE_READY
        mc = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        mc.connect(("127.0.0.1", mice_p))
        mc.sendall(mice_msg(0x01, [
            (0x00, "TEST-PC-GIZLI".encode("utf-16le")),
            (0x02, struct.pack(">H", rtsp_p)),
            (0x03, bytes(range(16))),
        ]))
        assert rtsp_ok.wait(5), "RTSP M1-M7 zaman asimi"
        assert rtp_gonderildi.wait(10), "RTP akis zaman asimi"

        # 1.5 sn bekle: kk-kabuk tik_cb (1 sn) donmesine karsin fb0 bozulmamali!
        time.sleep(1.5)
        if not os.path.exists(ekran_f):
            e3_p.send_signal(signal.SIGTERM)
            eo, ee = e3_p.communicate(timeout=5)
            kabuk_p.send_signal(signal.SIGTERM)
            ko, ke = kabuk_p.communicate(timeout=5)
            raise AssertionError(f"ekran-aktif olusmadi\nE3 OUT:\n{eo}\nE3 ERR:\n{ee}\nKABUK ERR:\n{ke}")
        assert os.path.exists(f"{idle_d}/uyanik-tut"), "uyanik-tut yazilmadi"
        test_yatay_renkler(fb_c)
        png_kaydet(fb_c, f"{GOR_DIR}/e3-canli-akis.png")

        # STOP_PROJECTION -> kabuk ekrani otomatik geri almali!
        mc.sendall(mice_msg(0x02, []))
        mc.close()
        time.sleep(1.8)
        assert not os.path.exists(ekran_f), "STOP_PROJECTION sonrasi ekran-aktif kaldi"
        # Kabuk ust kenari tekrar kendi arayuzuyle boyamis olmali (artik saf siyah degil!)
        k_ust_sonra = fb_bolge_ort(fb_c, 100, 20, 980, 170)
        assert k_ust_sonra != (0, 0, 0), f"STOP sonrasi kk-kabuk ekrani geri almadi: {k_ust_sonra}"

        e3_p.send_signal(signal.SIGTERM)
        e3_out, _ = e3_p.communicate(timeout=5)
        th.join(timeout=3)
        oz_c = ozet_coz(e3_out)
        assert "M4_VIDEO native=0x28 pref=0x00 prof=0x01(CBP) lvl=0x02(L3.2) cea=0x00000020 vesa=0x00000000 hh=0x00000000 secilen=CEA[5]=1280x720p30" in e3_out, f"M4_VIDEO yok:\n{e3_out}"
        assert int(oz_c["kare_coz"]) >= 85, f"canli kare_coz dusuk: {oz_c['kare_coz']}"
        assert int(oz_c["kare_ciz"]) >= 1 and int(oz_c["rtp_kayip"]) == 0 and int(oz_c["coz_hata"]) == 0
        # Kural 22 denetimi
        for yasak in ("TEST-PC-GIZLI", "127.0.0.1", "00010203"):
            assert yasak not in e3_out, f"Kural 22 sizintisi: {yasak}"
        print(f"[4/5] CANLI E3 + KABUK DEVRETME GECTI: rtp={oz_c['rtp_pkt']} kare={oz_c['kare_coz']}/{oz_c['kare_ciz']} coz={oz_c['coz_ms']}ms ciz={oz_c['ciz_ms']}ms kabuk_geri={k_ust_sonra}")

        # --- Test 3: Cokme guvenligi (olu PID -> kabuk ekrani geri alir) ---
        # Once fb0'i siyaha boya, canli bir sleep PID'i ile kabugu sustur, sonra SIGKILL ile oldur
        slp = subprocess.Popen(["sleep", "30"])
        open(ekran_f, "w").write(f"{slp.pid}\n")
        time.sleep(1.4)
        open(fb_c, "r+b").write(b"\x00" * (FB_W * FB_H * 4))
        time.sleep(1.2)
        assert fb_bolge_ort(fb_c, 100, 20, 980, 170) == (0, 0, 0), "kabuk devretmisken cizdi!"
        slp.kill(); slp.wait()
        time.sleep(1.6)
        k_ust_kurtar = fb_bolge_ort(fb_c, 100, 20, 980, 170)
        assert k_ust_kurtar != (0, 0, 0), f"SIGKILL sonrasi kabuk ekrani geri almadi: {k_ust_kurtar}"
        kabuk_p.send_signal(signal.SIGTERM)
        _, kabuk_err = kabuk_p.communicate(timeout=5)
        assert "devredildi" in kabuk_err and "geri alindi" in kabuk_err, f"kabuk log eksik:\n{kabuk_err}"
        print(f"[5/5] COKME GUVENLIGI (SIGKILL -> KABUK GERI ALMA) + KURAL 22 GECTI")
        print("E3_SIM_TUMU: 5/5 GECTI")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
