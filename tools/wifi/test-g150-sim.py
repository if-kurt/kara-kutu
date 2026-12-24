#!/usr/bin/env python3
"""G150 Win+K B1-B5 + E (UIBC) uctan uca masa benzetici sinamalari:
  1) B1: --pref-mod + --edid-oran akici (1536x720@60) ve keskin (2304x1080@30),
         EDID DTD/checksum dogrulama, M4 wfd_preferred_display_mode, 1536x720 -> 1080x2304 (4 px kenar).
  2) B2: --bicim-degis + --mod hepsi (1080p60 dahil), oturum ici 1080p -> M4 -> 720p gecisi
         + PAUSE 200 OK, baglanti kopmadan cozucu yenileme.
  3) B3: --imlec (MS-WDHCE): M3 4-hex port, 2-parcali (0x02+0x03) ARGB PNG imlec cozme,
         video olmadan 0x01 konum guncelleme + eski bolge onarimi (izsiz) + 0x01 tip gizleme.
  4) B4: --idr: M3 wfd_idr_request_capability: 1, RTP kaybinda M13 wfd_idr_request <= 1/sn siniri.
  5) B5: --edid-olcek (~190 ppi): 16x9 (257x144 mm), akici (205x96 mm), keskin (308x144 mm) EDID kontrol.
  6) E : --uibc: M3/M4 pazarlik + sahte evdev (Down/Move/Up + siyah kenar reddi) -> TCP UIBC dogrulama.
"""
import os, sys, time, struct, socket, signal, zlib, tempfile, shutil, subprocess, threading

ROOT = os.path.dirname(os.path.abspath(__file__))
BIN_E3 = os.environ.get("KK_E3_BIN", os.path.join(ROOT, "build-host", "kk-mice-e3-host"))
GOR_DIR = os.environ.get("KK_E3_GOR_DIR", os.path.join(tempfile.gettempdir(), "kk-g150-sim-out"))
FB_W, FB_H = 1080, 2312
os.makedirs(GOR_DIR, exist_ok=True)


def png_olustur_rgba(w, h, rgba_bytes):
    rows = bytearray()
    for y in range(h):
        rows.append(0)
        rows.extend(rgba_bytes[y * w * 4 : (y + 1) * w * 4])

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xffffffff)

    ihdr = struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)
    idat = zlib.compress(bytes(rows), 6)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", idat) + chunk(b"IEND", b"")


def png_kaydet_fb(fb_path, png_path, w=FB_W, h=FB_H):
    raw = open(fb_path, "rb").read(w * h * 4)
    rows = bytearray()
    for y in range(h):
        rows.append(0)
        r = raw[y * w * 4 : (y + 1) * w * 4]
        rgb = bytearray(w * 3)
        rgb[0::3] = r[2::4]
        rgb[1::3] = r[1::4]
        rgb[2::3] = r[0::4]
        rows.extend(rgb)

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xffffffff)

    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    idat = zlib.compress(bytes(rows), 4)
    open(png_path, "wb").write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", idat) + chunk(b"IEND", b""))


def fb_bolge_ort(fb_path, x0, y0, x1, y1, step=4, w=FB_W):
    rs = gs = bs = n = 0
    with open(fb_path, "rb") as f:
        for y in range(y0, y1, step):
            f.seek((y * w + x0) * 4)
            row = f.read((x1 - x0) * 4)
            for x in range(0, (x1 - x0), step):
                b, g, r, _ = row[x * 4 : x * 4 + 4]
                rs += r; gs += g; bs += b; n += 1
    return (rs // n, gs // n, bs // n)


def ts_uret(ts_path, w, h, fps=30, dur=1, renkler=("0xE02020", "0x20D020", "0x2040E8", "0xE8E020")):
    hw, hh = w // 2, h // 2
    fc = (
        f"color=c={renkler[0]}:s={hw}x{hh}:r={fps}:d={dur}[tl];"
        f"color=c={renkler[1]}:s={hw}x{hh}:r={fps}:d={dur}[tr];"
        f"color=c={renkler[2]}:s={hw}x{hh}:r={fps}:d={dur}[bl];"
        f"color=c={renkler[3]}:s={hw}x{hh}:r={fps}:d={dur}[br];"
        "[tl][tr]hstack=inputs=2[top];"
        "[bl][br]hstack=inputs=2[bot];"
        "[top][bot]vstack=inputs=2,format=yuv420p[v]"
    )
    subprocess.run([
        "ffmpeg", "-y", "-hide_banner", "-loglevel", "error",
        "-filter_complex", fc, "-map", "[v]",
        "-c:v", "libx264", "-profile:v", "baseline", "-level", "4.2",
        "-pix_fmt", "yuv420p", "-g", str(fps), "-bf", "0", "-tune", "zerolatency",
        "-colorspace", "bt709", "-color_primaries", "bt709", "-color_trc", "bt709",
        "-color_range", "tv", "-mpegts_service_id", "1", "-f", "mpegts", ts_path,
    ], check=True)
    return open(ts_path, "rb").read()


def free_port(tcp=True):
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM if tcp else socket.SOCK_DGRAM)
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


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


def edid_coz(hex_str):
    raw = bytes.fromhex(hex_str)
    assert len(raw) == 128, f"edid boy={len(raw)}"
    assert raw[:8] == b"\x00\xff\xff\xff\xff\xff\xff\x00", "edid hdr"
    assert sum(raw) % 256 == 0, "edid checksum hata"
    hcm, vcm = raw[21], raw[22]
    d = raw[54:72]
    pclk = d[0] | (d[1] << 8)
    hact = d[2] | ((d[4] >> 4) << 8)
    hblk = d[3] | ((d[4] & 0x0f) << 8)
    vact = d[5] | ((d[7] >> 4) << 8)
    vblk = d[6] | ((d[7] & 0x0f) << 8)
    hmm = d[12] | ((d[14] >> 4) << 8)
    vmm = d[13] | ((d[14] & 0x0f) << 8)
    hz = (pclk * 10000.0) / ((hact + hblk) * (vact + vblk))
    return dict(w=hact, h=vact, hz=hz, hmm=hmm, vmm=vmm, hcm=hcm, vcm=vcm)


def ozet_coz(out):
    for line in out.splitlines():
        if line.startswith("E3_OZET "):
            return dict(kv.split("=", 1) for kv in line.split()[1:])
    raise AssertionError(f"E3_OZET yok:\n{out}")


def m3_satirlar(body):
    d = {}
    for ln in body.splitlines():
        if ":" in ln:
            k, v = ln.split(":", 1)
            d[k.strip()] = v.strip()
    return d


def rtp_gonder(sock, rtp_port, ts_data, seq_bas=1, atla_paket=None):
    seq = seq_bas
    ts_clk = 90000
    chunk_sz = 7 * 188
    idx = 0
    for off in range(0, len(ts_data), chunk_sz):
        if atla_paket and idx in atla_paket:
            seq += 4  # kasti RTP sira atlamasi
        pay = ts_data[off : off + chunk_sz]
        hdr = struct.pack(">BBHII", 0x80, 33, seq & 0xffff, ts_clk & 0xffffffff, 0x22334455)
        sock.sendto(hdr + pay, ("127.0.0.1", rtp_port))
        seq += 1
        ts_clk += 3000
        idx += 1
        if idx % 6 == 0:
            time.sleep(0.003)
    return seq


def oturum_kos(tmp, ekstra_args, m3_keys, on_akis, env_ek=None):
    fb_p = f"{tmp}/fb-{int(time.time()*1000000)}.raw"
    mdns_p = free_port(tcp=False)
    mice_p = free_port(tcp=True)
    rtp_p = free_port(tcp=False)
    rtsp_p = free_port(tcp=True)
    env = os.environ.copy()
    env.update({"KK_FB": fb_p, "KK_FB_SINAMA": "1", "KK_MICE_EKRAN_DOSYA": f"{tmp}/ekran"})
    if env_ek:
        env.update(env_ek)
    p = subprocess.Popen(
        [BIN_E3, "--sim-mdns", str(mdns_p), "--sim-ip", "127.0.0.1",
         "--mice-port", str(mice_p), "--rtp-port", str(rtp_p),
         "--yon", "yatay", "--threads", "2", "--sure", "25"] + ekstra_args,
        env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
    )
    time.sleep(0.35)
    sonuc = {}
    hata = []

    def srv():
        try:
            ls = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            ls.bind(("127.0.0.1", rtsp_p))
            ls.listen(1)
            ls.settimeout(8)
            c, _ = ls.accept()
            c.settimeout(8)
            rd = RtspReader(c)
            # M1
            c.sendall(b"OPTIONS * RTSP/1.0\r\nCSeq: 1\r\nRequire: org.wfa.wfd1.0\r\n\r\n")
            h, _ = rd.read_msg(); assert "200 OK" in h
            # M2
            h, _ = rd.read_msg(); assert h.startswith("OPTIONS ")
            c.sendall(b"RTSP/1.0 200 OK\r\nCSeq: 1\r\nPublic: org.wfa.wfd1.0, SETUP, TEARDOWN, PLAY, PAUSE, GET_PARAMETER, SET_PARAMETER\r\n\r\n")
            # M3
            bm3 = ("\r\n".join(m3_keys) + "\r\n").encode()
            c.sendall(f"GET_PARAMETER rtsp://127.0.0.1/wfd1.0 RTSP/1.0\r\nCSeq: 2\r\nContent-Type: text/parameters\r\nContent-Length: {len(bm3)}\r\n\r\n".encode() + bm3)
            h, b = rd.read_msg(); assert "200 OK" in h
            sonuc["m3"] = m3_satirlar(b)
            # M4 + M5 + M6 + M7 + akis callback
            on_akis(c, rd, rtp_p, fb_p, sonuc)
            c.close(); ls.close()
        except Exception as e:
            hata.append(e)

    th = threading.Thread(target=srv, daemon=True)
    th.start()

    mc = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    mc.connect(("127.0.0.1", mice_p))
    mc.sendall(mice_msg(0x01, [
        (0x00, "SIM-PC".encode("utf-16le")),
        (0x02, struct.pack(">H", rtsp_p)),
        (0x03, bytes(16)),
    ]))
    th.join(timeout=18)
    try:
        mc.sendall(mice_msg(0x02, []))
    except Exception:
        pass
    mc.close()
    time.sleep(0.25)
    p.send_signal(signal.SIGTERM)
    out, err = p.communicate(timeout=5)
    if hata:
        raise AssertionError(f"sunucu hatasi: {hata[0]}\nOUT:\n{out}\nERR:\n{err}")
    return out, fb_p, sonuc


def standart_m4_m7(c, rd, rtp_p, m4_body, cseq_bas=3):
    b4 = m4_body.encode()
    c.sendall(f"SET_PARAMETER rtsp://127.0.0.1/wfd1.0 RTSP/1.0\r\nCSeq: {cseq_bas}\r\nContent-Type: text/parameters\r\nContent-Length: {len(b4)}\r\n\r\n".encode() + b4)
    h, _ = rd.read_msg(); assert "200 OK" in h
    b5 = b"wfd_trigger_method: SETUP\r\n"
    c.sendall(f"SET_PARAMETER rtsp://127.0.0.1/wfd1.0 RTSP/1.0\r\nCSeq: {cseq_bas+1}\r\nContent-Type: text/parameters\r\nContent-Length: {len(b5)}\r\n\r\n".encode() + b5)
    h, _ = rd.read_msg(); assert "200 OK" in h
    h, _ = rd.read_msg(); assert h.startswith("SETUP ")
    c.sendall(f"RTSP/1.0 200 OK\r\nCSeq: 2\r\nSession: G150SESS\r\nTransport: RTP/AVP/UDP;unicast;client_port={rtp_p}\r\n\r\n".encode())
    h, _ = rd.read_msg(); assert h.startswith("PLAY ")
    c.sendall(b"RTSP/1.0 200 OK\r\nCSeq: 3\r\nSession: G150SESS\r\n\r\n")


def main():
    tmp = tempfile.mkdtemp(prefix="kk-g150-sim-")
    try:
        ts_720 = ts_uret(f"{tmp}/720.ts", 1280, 720, 30, 1)
        ts_1080 = ts_uret(f"{tmp}/1080.ts", 1920, 1080, 30, 1)
        ts_1536 = ts_uret(f"{tmp}/1536.ts", 1536, 720, 30, 1)

        # --- [1/6] B1 + B5: --pref-mod + --edid-oran akici/keskin + --edid-olcek ---
        def akis_b1(c, rd, rtp_p, fb_p, sonuc):
            vf = sonuc["m3"]["wfd_video_formats"].split()
            assert vf[1] == "01", f"pref!=01: {vf}"
            ed = edid_coz(sonuc["m3"]["wfd_display_edid"].split()[1])
            assert ed["w"] == 1536 and ed["h"] == 720 and abs(ed["hz"] - 60.0) < 0.05, ed
            assert ed["hmm"] == 205 and ed["vmm"] == 96 and ed["hcm"] == 21 and ed["vcm"] == 10, ed
            sonuc["edid_akici"] = ed
            # M4'te wfd_preferred_display_mode gonder (1536x720@60: 001d74 0600 00a0 ... 02d0 0015 ...)
            m4 = (
                "wfd_preferred_display_mode: 001d74 0600 00a0 8030 0020 02d0 0015 8003 0005 00 00 00 01 04 00000040 00000000 00000000 00 0000 0000 00 none none\r\n"
                "wfd_presentation_URL: rtsp://127.0.0.1/wfd1.0/streamid=0 none\r\n"
            )
            standart_m4_m7(c, rd, rtp_p, m4)
            us = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            rtp_gonder(us, rtp_p, ts_1536)
            us.close()
            time.sleep(0.4)
            # 1536x720 -> yatay 1080x2304, oy=4 -> ust 0..3 ve alt 2308..2311 siyah, y=10..2300 renkli!
            assert fb_bolge_ort(fb_p, 100, 0, 980, 4, step=1) == (0, 0, 0), "4px ust siyah degil"
            assert fb_bolge_ort(fb_p, 100, 2308, 980, 2312, step=1) == (0, 0, 0), "4px alt siyah degil"
            ust_sag = fb_bolge_ort(fb_p, 650, 20, 980, 1000)
            assert ust_sag[0] > 180 and ust_sag[1] < 60, f"1536x720 tam ekran renk hata: {ust_sag}"
            png_kaydet_fb(fb_p, f"{GOR_DIR}/g150-b1-1536x720.png")

        out, _, s1 = oturum_kos(
            tmp, ["--mod", "720p60", "--pref-mod", "--edid-oran", "akici", "--edid-olcek"],
            ["wfd_video_formats", "wfd_display_edid", "wfd_client_rtp_ports"], akis_b1,
        )
        oz1 = ozet_coz(out)
        assert "M4_PREF_MOD w=1536 h=720 hz=60.00" in out, out
        assert oz1["pref_rx"] == "1" and oz1["son_w"] == "1536" and oz1["son_h"] == "720"
        assert "out=1080x2304" in out, out
        print(f"[1/6] B1 (akici 1536x720@60, pref=01, 4px kenar) + B5 (205x96 mm, ~190 ppi) GECTI")

        # --- [2/6] B5 ek profiller: keskin (2304x1080@30, 308x144 mm) ve 16x9 (257x144 mm) ---
        for args, bek_w, bek_h, bek_hz, bek_hmm, bek_vmm in [
            (["--pref-mod", "--edid-oran", "keskin", "--edid-olcek"], 2304, 1080, 30.0, 308, 144),
            (["--edid-olcek"], 1920, 1080, 60.0, 257, 144),
        ]:
            def akis_ed(c, rd, rtp_p, fb_p, sonuc):
                ed = edid_coz(sonuc["m3"]["wfd_display_edid"].split()[1])
                assert ed["w"] == bek_w and ed["h"] == bek_h and abs(ed["hz"] - bek_hz) < 0.05, ed
                assert ed["hmm"] == bek_hmm and ed["vmm"] == bek_vmm, ed
                sonuc["ed"] = ed
            oturum_kos(tmp, args, ["wfd_video_formats", "wfd_display_edid", "wfd_client_rtp_ports"], akis_ed)
        print("[2/6] B5 EDID profilleri (keskin 2304x1080@30 308x144mm + 16x9 257x144mm) GECTI")

        # --- [3/6] B2: --bicim-degis (1080p -> PAUSE + mid-session M4 -> 720p, dusmeden) ---
        def akis_b2(c, rd, rtp_p, fb_p, sonuc):
            assert sonuc["m3"].get("microsoft_format_change_capability") == "supported", sonuc["m3"]
            assert "000001e0" in sonuc["m3"]["wfd_video_formats"], sonuc["m3"]
            m4_1 = (
                "wfd_video_formats: 00 00 01 08 00000080 00000000 00000000 00 0000 0000 00 none none\r\n"
                "wfd_presentation_URL: rtsp://127.0.0.1/wfd1.0/streamid=0 none\r\n"
            )
            standart_m4_m7(c, rd, rtp_p, m4_1)
            us = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            seq = rtp_gonder(us, rtp_p, ts_1080, seq_bas=1)
            time.sleep(0.3)
            # PAUSE gonder -> 200 OK donmeli, oturum dusmemeli
            c.sendall(b"PAUSE rtsp://127.0.0.1/wfd1.0/streamid=0 RTSP/1.0\r\nCSeq: 5\r\nSession: G150SESS\r\n\r\n")
            h, _ = rd.read_msg(); assert "200 OK" in h, h
            # Mid-session M4 -> 720p60
            m4_2 = b"wfd_video_formats: 00 00 01 04 00000040 00000000 00000000 00 0000 0000 00 none none\r\n"
            c.sendall(f"SET_PARAMETER rtsp://127.0.0.1/wfd1.0 RTSP/1.0\r\nCSeq: 6\r\nContent-Type: text/parameters\r\nContent-Length: {len(m4_2)}\r\n\r\n".encode() + m4_2)
            h, _ = rd.read_msg(); assert "200 OK" in h, h
            rtp_gonder(us, rtp_p, ts_720, seq_bas=seq)
            us.close()
            time.sleep(0.4)

        out2, _, _ = oturum_kos(
            tmp, ["--mod", "hepsi", "--bicim-degis"],
            ["wfd_video_formats", "microsoft_format_change_capability", "wfd_client_rtp_ports"], akis_b2,
        )
        oz2 = ozet_coz(out2)
        assert oz2["bicim_degis"] == "1" and oz2["son_w"] == "1280" and oz2["son_h"] == "720", oz2
        assert "E3_COZUNURLUK_DEGIS eski=1920x1080 yeni=1280x720" in out2, out2
        assert "RTSP_OLAY bicim_degis=#1 dec_rc=0" in out2 and oz2["coz_hata"] == "0", out2
        print(f"[3/6] B2 (--bicim-degis 1080p -> PAUSE -> M4 -> 720p dusmeden, coz_hata=0) GECTI")

        # --- [4/6] B3: --imlec (MS-WDHCE 2-parcali PNG 0x02+0x03 -> 0x01 tasima -> gizleme) ---
        im_port = free_port(tcp=False)
        # 32x32 saf beyaz (255,255,255,255) imlec PNG'si
        im_rgba = bytes([255, 255, 255, 255] * (32 * 32))
        im_png = png_olustur_rgba(32, 32, im_rgba)
        assert len(im_png) > 40
        p_bol = len(im_png) // 2

        def akis_b3(c, rd, rtp_p, fb_p, sonuc):
            mc_s = sonuc["m3"].get("microsoft_cursor", "")
            assert mc_s == f"none 0080 0080 {im_port:04x}", f"M3 cursor={mc_s}"
            m4 = (
                "wfd_video_formats: 28 00 01 02 00000020 00000000 00000000 00 0000 0000 00 none none\r\n"
                "wfd_presentation_URL: rtsp://127.0.0.1/wfd1.0/streamid=0 none\r\n"
            )
            standart_m4_m7(c, rd, rtp_p, m4)
            us = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            rtp_gonder(us, rtp_p, ts_720, seq_bas=1)
            time.sleep(0.45)

            # Video artik durdu! Imleci TL (kirmizi bolge, video x=160,y=120) icine 2 parca (0x02 + 0x03) gonder
            # 90° CW: video (160..192, 120..152) -> ekran dy=196+(160*1920//1280)=436..484, dx=(720-152)*1080//720=852..900
            rtp0 = struct.pack(">BBHII", 0x80, 0, 1, 0, 0xabcdef01)
            p1_chunk = im_png[:p_bol]
            msg2 = struct.pack(">BHIHhhBHH", 0x02, 18 + len(p1_chunk), len(im_png), 7, 160, 120, 0x03, 0, 0) + p1_chunk
            us.sendto(rtp0 + msg2, ("127.0.0.1", im_port))
            rtp1 = struct.pack(">BBHII", 0x80, 0, 2, 0, 0xabcdef01)
            p2_chunk = im_png[p_bol:]
            msg3 = struct.pack(">BHIHI", 0x03, 13 + len(p2_chunk), len(im_png), 7, p_bol) + p2_chunk
            us.sendto(rtp1 + msg3, ("127.0.0.1", im_port))
            time.sleep(0.25)

            # Eski konumda (x=860..892, y=444..476) beyaz imlec gorunmeli!
            c1 = fb_bolge_ort(fb_p, 860, 444, 892, 476, step=2)
            assert c1[0] > 235 and c1[1] > 235 and c1[2] > 235, f"imlec 1. konumda beyaz degil: {c1}"
            png_kaydet_fb(fb_p, f"{GOR_DIR}/g150-b3-imlec.png")

            # Video OLMADAN MsgType 0x01 ile BL (mavi bolge, video x=160, y=500) icine tasi!
            # dx=(720-532)*1080//720=282..330, dy=436..484
            rtp2 = struct.pack(">BBHII", 0x80, 0, 3, 0, 0xabcdef01)
            msg1 = struct.pack(">BHhh", 0x01, 7, 160, 500)
            us.sendto(rtp2 + msg1, ("127.0.0.1", im_port))
            time.sleep(0.25)

            # Eski konum (TL kirmizi) tamamen onarilmis (hayalet iz YOK), yeni konum beyaz!
            c1_eski = fb_bolge_ort(fb_p, 860, 444, 892, 476, step=2)
            c2_yeni = fb_bolge_ort(fb_p, 290, 444, 322, 476, step=2)
            assert c1_eski[0] > 180 and c1_eski[1] < 60 and c1_eski[2] < 60, f"eski konum onarilmadi: {c1_eski}"
            assert c2_yeni[0] > 235 and c2_yeni[1] > 235 and c2_yeni[2] > 235, f"yeni konum beyaz degil: {c2_yeni}"

            # CursorImageType=0x01 (Disabled) ile gizle -> yeni konum maviye donmeli
            rtp3 = struct.pack(">BBHII", 0x80, 0, 4, 0, 0xabcdef01)
            msg_gizle = struct.pack(">BHIHhhBHH", 0x02, 18, 0, 8, 160, 500, 0x01, 0, 0)
            us.sendto(rtp3 + msg_gizle, ("127.0.0.1", im_port))
            time.sleep(0.25)
            c2_gizli = fb_bolge_ort(fb_p, 290, 444, 322, 476, step=2)
            assert c2_gizli[2] > 180 and c2_gizli[0] < 60, f"imlec gizlenmedi: {c2_gizli}"
            us.close()

        out3, _, _ = oturum_kos(
            tmp, ["--imlec", "--imlec-port", str(im_port)],
            ["wfd_video_formats", "microsoft_cursor", "wfd_client_rtp_ports"], akis_b3,
        )
        oz3 = ozet_coz(out3)
        assert oz3["imlec_png_ok"] == "1" and oz3["imlec_devam"] == "1" and int(oz3["imlec_ciz"]) >= 3, oz3
        print(f"[4/6] B3 (--imlec MS-WDHCE 2-parca PNG + video olmadan tasima/onarim + gizle, imlec_ms={oz3['imlec_ms']}) GECTI")

        # --- [5/6] B4: --idr (M13 wfd_idr_request <= 1/sn hiz siniri) ---
        def akis_b4(c, rd, rtp_p, fb_p, sonuc):
            assert sonuc["m3"].get("wfd_idr_request_capability") == "1", sonuc["m3"]
            m4 = (
                "wfd_video_formats: 28 00 01 02 00000020 00000000 00000000 00 0000 0000 00 none none\r\n"
                "wfd_presentation_URL: rtsp://127.0.0.1/wfd1.0/streamid=0 none\r\n"
            )
            standart_m4_m7(c, rd, rtp_p, m4)
            us = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            # Ilk patlama: paket 2 ve 5'te kayip -> 100 ms icinde YALNIZ 1 adet M13 gelmeli!
            seq = rtp_gonder(us, rtp_p, ts_720[: 7 * 188 * 10], seq_bas=1, atla_paket={2, 5})
            h, b = rd.read_msg()
            assert h.startswith("SET_PARAMETER ") and "wfd_idr_request" in b, f"M13 #1 yok: {h} {b}"
            cs1 = [l.split(":")[1].strip() for l in h.splitlines() if l.lower().startswith("cseq:")][0]
            c.sendall(f"RTSP/1.0 200 OK\r\nCSeq: {cs1}\r\n\r\n".encode())
            # 1.15 sn bekle, ikinci kaybi tetikle -> 2. M13 gelmeli!
            time.sleep(1.15)
            rtp_gonder(us, rtp_p, ts_720[: 7 * 188 * 5], seq_bas=seq + 5)
            h, b = rd.read_msg()
            assert h.startswith("SET_PARAMETER ") and "wfd_idr_request" in b, f"M13 #2 yok: {h} {b}"
            cs2 = [l.split(":")[1].strip() for l in h.splitlines() if l.lower().startswith("cseq:")][0]
            c.sendall(f"RTSP/1.0 200 OK\r\nCSeq: {cs2}\r\n\r\n".encode())
            us.close()
            time.sleep(0.2)

        out4, _, _ = oturum_kos(
            tmp, ["--idr"],
            ["wfd_video_formats", "wfd_idr_request_capability", "wfd_client_rtp_ports"], akis_b4,
        )
        oz4 = ozet_coz(out4)
        assert oz4["idr_istek"] == "2" and oz4["idr_ok"] == "2", oz4
        print("[5/6] B4 (--idr M13 wfd_idr_request, <= 1/sn siniri, 2/2 200 OK) GECTI")

        # --- [6/6] E: --uibc (G146 dokunmatik geri kanali G150 ikilisinde) ---
        ev_fifo = f"{tmp}/ev-uibc"
        os.mkfifo(ev_fifo)
        uibc_p = free_port(tcp=True)
        uibc_pkts = []
        uibc_done = threading.Event()

        def uibc_srv():
            ls = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            ls.bind(("127.0.0.1", uibc_p))
            ls.listen(1)
            ls.settimeout(8)
            uc, _ = ls.accept()
            uc.settimeout(3)
            raw = b""
            while len(uibc_pkts) < 3:
                ch = uc.recv(256)
                if not ch:
                    break
                raw += ch
                while len(raw) >= 4:
                    ln = struct.unpack(">H", raw[2:4])[0]
                    if len(raw) < ln:
                        break
                    uibc_pkts.append(raw[:ln])
                    raw = raw[ln:]
            uc.close(); ls.close()
            uibc_done.set()

        uth = threading.Thread(target=uibc_srv, daemon=True)
        uth.start()

        def ev_yaz(f, evs):
            for t, code, val in evs:
                f.write(struct.pack("<qqHHi", 0, 0, t, code, val))
            f.flush()

        def akis_uibc(c, rd, rtp_p, fb_p, sonuc):
            assert "SingleTouch" in sonuc["m3"].get("wfd_uibc_capability", ""), sonuc["m3"]
            m4 = (
                "wfd_video_formats: 28 00 01 02 00000020 00000000 00000000 00 0000 0000 00 none none\r\n"
                "wfd_presentation_URL: rtsp://127.0.0.1/wfd1.0/streamid=0 none\r\n"
                f"wfd_uibc_capability: input_category_list=GENERIC; generic_cap_list=SingleTouch, MultiTouch; hidc_cap_list=none; port={uibc_p}\r\n"
                "wfd_uibc_setting: enable\r\n"
            )
            standart_m4_m7(c, rd, rtp_p, m4)
            time.sleep(0.25)
            with open(ev_fifo, "wb") as ef:
                # 1) Siyah kenar (y=50 < 196) -> reddedilmeli
                ev_yaz(ef, [(3, 47, 0), (3, 57, 1), (3, 53, 540), (3, 54, 50), (0, 0, 0)])
                ev_yaz(ef, [(3, 57, -1), (0, 0, 0)])
                # 2) Video ortasi (x=540, y=1156 -> 90° CW ortasi ~640,360): Down -> Move -> Up
                ev_yaz(ef, [(3, 57, 2), (3, 53, 540), (3, 54, 1156), (0, 0, 0)])
                ev_yaz(ef, [(3, 53, 540), (3, 54, 1256), (0, 0, 0)])
                ev_yaz(ef, [(3, 57, -1), (0, 0, 0)])
            assert uibc_done.wait(4), f"uibc paket eksik: {len(uibc_pkts)}"

        out5, _, _ = oturum_kos(
            tmp, ["--uibc", "--dokun-dev", ev_fifo],
            ["wfd_video_formats", "wfd_uibc_capability", "wfd_client_rtp_ports"], akis_uibc,
        )
        oz5 = ozet_coz(out5)
        assert oz5["uibc_down"] == "1" and oz5["uibc_move"] == "1" and oz5["uibc_up"] == "1" and int(oz5["uibc_kenar"]) >= 1, oz5
        assert [p[4] for p in uibc_pkts] == [0x00, 0x02, 0x01], [p[4] for p in uibc_pkts]
        vx0, vy0 = struct.unpack(">HH", uibc_pkts[0][9:13])
        assert abs(vx0 - 640) <= 2 and abs(vy0 - 360) <= 2, (vx0, vy0)
        print(f"[6/6] E (--uibc Down/Move/Up + kenar reddi, merkez=({vx0},{vy0})) GECTI")
        print("G150_SIM_TUMU: 6/6 GECTI")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
