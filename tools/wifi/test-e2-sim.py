#!/usr/bin/env python3
"""G136 MS-MICE E2 yerel simülasyon sınaması (mDNS + TCP 7250 + RTSP M1-M7 + RTP + Kural 22)."""
import os
import signal
import socket
import struct
import subprocess
import sys
import threading
import time


def dns_label(name: str) -> bytes:
    out = bytearray()
    for part in name.split("."):
        b = part.encode("ascii")
        out.append(len(b))
        out.extend(b)
    out.append(0)
    return bytes(out)


def dns_query(qname: str, qtype: int) -> bytes:
    hdr = struct.pack("!HHHHHH", 0, 0x0000, 1, 0, 0, 0)
    return hdr + dns_label(qname) + struct.pack("!HH", qtype, 1)


class RtspReader:
    def __init__(self, conn: socket.socket):
        self.conn = conn
        self.buf = b""

    def read_msg(self) -> tuple[str, str]:
        while b"\r\n\r\n" not in self.buf:
            chunk = self.conn.recv(4096)
            if not chunk:
                raise RuntimeError("RTSP EOF header")
            self.buf += chunk
        sep = self.buf.index(b"\r\n\r\n") + 4
        hdr = self.buf[:sep].decode("ascii")
        self.buf = self.buf[sep:]
        cl = 0
        for line in hdr.split("\r\n"):
            if line.lower().startswith("content-length:"):
                cl = int(line.split(":", 1)[1].strip())
        while len(self.buf) < cl:
            chunk = self.conn.recv(4096)
            if not chunk:
                raise RuntimeError("RTSP EOF body")
            self.buf += chunk
        body = self.buf[:cl].decode("ascii")
        self.buf = self.buf[cl:]
        return hdr, body


def main() -> int:
    exe = os.path.join(os.path.dirname(__file__), "kk-mice-e2-host")
    proc = subprocess.Popen(
        [exe, "--sim-mdns", "19353", "--sim-ip", "198.51.100.51", "--mice-port", "17250", "--rtp-port", "19100", "--sure", "30"],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
    )
    out_lines: list[str] = []

    def okuyucu():
        assert proc.stdout is not None
        for line in proc.stdout:
            out_lines.append(line.rstrip("\n"))

    t_out = threading.Thread(target=okuyucu, daemon=True)
    t_out.start()

    try:
        # E2_HAZIR bekle
        t0 = time.time()
        while time.time() - t0 < 5.0:
            if any(l.startswith("E2_HAZIR ") for l in out_lines):
                break
            time.sleep(0.05)
        assert any(l.startswith("E2_HAZIR ") for l in out_lines), f"E2_HAZIR yok: {out_lines}"

        # 1. mDNS PTR _display._tcp.local
        u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        u.settimeout(2.0)
        u.sendto(dns_query("_display._tcp.local", 12), ("127.0.0.1", 19353))
        rsp, _ = u.recvfrom(1024)
        _, flags, qd, an, ns, ar = struct.unpack("!HHHHHH", rsp[:12])
        assert flags == 0x8400 and qd == 0 and an == 4 and ns == 0 and ar == 0, f"mDNS PTR hdr: {flags:#x} an={an}"
        assert b"Kara Kutu" in rsp and b"kara-kutu" in rsp
        assert (b"container_id={4b617261-" + b"4b75-7475-4d49-434500000001}") in rsp
        assert bytes([198, 51, 100, 51]) in rsp
        assert struct.pack("!H", 7250) in rsp
        print("VAKA 1 mDNS PTR _display._tcp.local -> GECTI")

        # 2. mDNS A KARA-KUTU.LOCAL (buyuk/kucuk harf duyarsiz)
        time.sleep(1.1)
        u.sendto(dns_query("KARA-KUTU.LOCAL", 1), ("127.0.0.1", 19353))
        rsp2, _ = u.recvfrom(1024)
        _, flags2, qd2, an2, _, _ = struct.unpack("!HHHHHH", rsp2[:12])
        assert flags2 == 0x8400 and qd2 == 0 and an2 == 1 and rsp2[-4:] == bytes([198, 51, 100, 51])
        print("VAKA 2 mDNS A KARA-KUTU.LOCAL -> GECTI")

        # 3. mDNS yabanci ad -> yanit yok
        u.settimeout(0.35)
        u.sendto(dns_query("baska-cihaz.local", 1), ("127.0.0.1", 19353))
        try:
            u.recvfrom(1024)
            raise AssertionError("Yabanci mDNS sorgusuna yanit dondu!")
        except socket.timeout:
            print("VAKA 3 mDNS yabanci ad sessiz -> GECTI")
        u.close()

        # 4. MS-MICE SECURITY_HANDSHAKE (0x03) -> sifresiz E2'de RED
        s = socket.create_connection(("127.0.0.1", 17250), timeout=2.0)
        tlv = struct.pack("!BH", 0x04, 3) + b"abc"
        s.sendall(struct.pack("!HBB", 4 + len(tlv), 1, 0x03) + tlv)
        s.settimeout(2.0)
        assert s.recv(16) == b""
        s.close()
        print("VAKA 4 MS-MICE SECURITY_HANDSHAKE (0x03) red -> GECTI")

        # 5. MS-MICE negatifleri (yanlis surum, boy asimi, kesik TLV)
        for ad, payload in [
            ("yanlis surum 0x02", struct.pack("!HBB", 4, 2, 1)),
            ("boy > 1024", struct.pack("!HBB", 2000, 1, 1)),
            ("kesik TLV", struct.pack("!HBBBH", 7, 1, 1, 0x02, 10)),
        ]:
            s = socket.create_connection(("127.0.0.1", 17250), timeout=2.0)
            s.sendall(payload)
            s.settimeout(2.0)
            assert s.recv(16) == b"", f"Kapanmadi: {ad}"
            s.close()
        print("VAKA 5 MS-MICE bozuk paketler (3/3 red) -> GECTI")

        # 6. Tam MS-MICE SOURCE_READY + RTSP M1-M7 + RTP + M16 + STOP_PROJECTION + M8 TEARDOWN
        rtsp_srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        rtsp_srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        rtsp_srv.bind(("127.0.0.1", 17236))
        rtsp_srv.listen(2)
        rtsp_srv.settimeout(5.0)

        rtsp_sonuc: dict[str, object] = {}

        def rtsp_kaynak():
            try:
                conn, _ = rtsp_srv.accept()
                conn.settimeout(5.0)
                rr = RtspReader(conn)
                # M1 Source -> Sink OPTIONS
                conn.sendall(b"OPTIONS * RTSP/1.0\r\nCSeq: 1\r\nRequire: org.wfa.wfd1.0\r\n\r\n")
                h1, _ = rr.read_msg()
                assert "200 OK" in h1 and "org.wfa.wfd1.0" in h1, h1
                # M2 Sink -> Source OPTIONS
                h2, _ = rr.read_msg()
                assert h2.startswith("OPTIONS * RTSP/1.0") and "org.wfa.wfd1.0" in h2, h2
                c2 = [l.split(":", 1)[1].strip() for l in h2.split("\r\n") if l.lower().startswith("cseq:")][0]
                conn.sendall(f"RTSP/1.0 200 OK\r\nCSeq: {c2}\r\nPublic: org.wfa.wfd1.0, GET_PARAMETER, SET_PARAMETER\r\n\r\n".encode())
                # M3 Source -> Sink GET_PARAMETER
                m3b = (
                    "wfd_video_formats\r\n"
                    "wfd_audio_codecs\r\n"
                    "wfd_client_rtp_ports\r\n"
                    "wfd_content_protection\r\n"
                    "wfd_uibc_capability\r\n"
                    "wfd_display_edid\r\n"
                    "wfd_connector_type\r\n"
                )
                conn.sendall(f"GET_PARAMETER rtsp://localhost/wfd1.0 RTSP/1.0\r\nCSeq: 2\r\nContent-Type: text/parameters\r\nContent-Length: {len(m3b)}\r\n\r\n{m3b}".encode())
                h3, b3 = rr.read_msg()
                assert "200 OK" in h3, h3
                assert "wfd_video_formats: 28 00 01 02 00000021" in b3, b3
                assert "wfd_audio_codecs: none" in b3, b3
                assert "wfd_client_rtp_ports: RTP/AVP/UDP;unicast 19100 0 mode=play" in b3, b3
                assert "wfd_connector_type: 05" in b3, b3
                # M4 Source -> Sink SET_PARAMETER
                m4b = (
                    "wfd_video_formats: 28 00 01 02 00000020 00000000 00000000 00 0000 0000 00 none none\r\n"
                    "wfd_presentation_URL: rtsp://127.0.0.1/wfd1.0/streamid=0 none\r\n"
                    "wfd_client_rtp_ports: RTP/AVP/UDP;unicast 19100 0 mode=play\r\n"
                )
                conn.sendall(f"SET_PARAMETER rtsp://localhost/wfd1.0 RTSP/1.0\r\nCSeq: 3\r\nContent-Type: text/parameters\r\nContent-Length: {len(m4b)}\r\n\r\n{m4b}".encode())
                h4, _ = rr.read_msg()
                assert "200 OK" in h4, h4
                # M5 Source -> Sink trigger SETUP
                m5b = "wfd_trigger_method: SETUP\r\n"
                conn.sendall(f"SET_PARAMETER rtsp://localhost/wfd1.0 RTSP/1.0\r\nCSeq: 4\r\nContent-Type: text/parameters\r\nContent-Length: {len(m5b)}\r\n\r\n{m5b}".encode())
                h5, _ = rr.read_msg()
                assert "200 OK" in h5, h5
                # M6 Sink -> Source SETUP
                h6, _ = rr.read_msg()
                assert h6.startswith("SETUP rtsp://127.0.0.1/wfd1.0/streamid=0 RTSP/1.0") and "client_port=19100" in h6, h6
                c6 = [l.split(":", 1)[1].strip() for l in h6.split("\r\n") if l.lower().startswith("cseq:")][0]
                conn.sendall(f"RTSP/1.0 200 OK\r\nCSeq: {c6}\r\nSession: 12345678;timeout=60\r\nTransport: RTP/AVP/UDP;unicast;client_port=19100;server_port=19500\r\n\r\n".encode())
                # M7 Sink -> Source PLAY
                h7, _ = rr.read_msg()
                assert h7.startswith("PLAY rtsp://127.0.0.1/wfd1.0/streamid=0 RTSP/1.0") and "Session: 12345678" in h7, h7
                c7 = [l.split(":", 1)[1].strip() for l in h7.split("\r\n") if l.lower().startswith("cseq:")][0]
                conn.sendall(f"RTSP/1.0 200 OK\r\nCSeq: {c7}\r\n\r\n".encode())
                # 5 sahte RTP/TS paketi gonder
                rtp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
                for seq in range(5):
                    rtp.sendto(b"\x80\x21" + struct.pack("!H", seq) + b"\x00" * 1324, ("127.0.0.1", 19100))
                rtp.close()
                # M16 keepalive
                conn.sendall(b"GET_PARAMETER rtsp://localhost/wfd1.0 RTSP/1.0\r\nCSeq: 5\r\nSession: 12345678\r\n\r\n")
                h16, _ = rr.read_msg()
                assert "200 OK" in h16, h16
                rtsp_sonuc["akis_ok"] = True
                # M8 TEARDOWN bekle (STOP_PROJECTION tetikleyecek)
                h8, _ = rr.read_msg()
                assert h8.startswith("TEARDOWN rtsp://127.0.0.1/wfd1.0/streamid=0 RTSP/1.0") and "Session: 12345678" in h8, h8
                c8 = [l.split(":", 1)[1].strip() for l in h8.split("\r\n") if l.lower().startswith("cseq:")][0]
                conn.sendall(f"RTSP/1.0 200 OK\r\nCSeq: {c8}\r\n\r\n".encode())
                conn.close()
                rtsp_sonuc["td_ok"] = True
            except Exception as e:
                rtsp_sonuc["err"] = repr(e)
            finally:
                rtsp_srv.close()

        t_rtsp = threading.Thread(target=rtsp_kaynak, daemon=True)
        t_rtsp.start()

        s = socket.create_connection(("127.0.0.1", 17250), timeout=2.0)
        fn = "MSI-GIZLI-AD".encode("utf-16-le")
        sid = bytes([0xde, 0xad, 0xbe, 0xef]) + bytes(range(1, 13))
        tlvs = (
            struct.pack("!BH", 0x00, len(fn)) + fn
            + struct.pack("!BHH", 0x02, 2, 17236)
            + struct.pack("!BH", 0x03, 16) + sid
        )
        pkt = struct.pack("!HBB", 4 + len(tlvs), 1, 0x01) + tlvs
        # Bolunmus TCP parcalariyla gonder
        s.sendall(pkt[:7])
        time.sleep(0.05)
        s.sendall(pkt[7:])

        t1 = time.time()
        while time.time() - t1 < 5.0 and not rtsp_sonuc.get("akis_ok") and "err" not in rtsp_sonuc:
            time.sleep(0.05)
        assert rtsp_sonuc.get("akis_ok"), f"RTSP akis hatasi: {rtsp_sonuc} / {out_lines}"

        # STOP_PROJECTION (0x02) gonder
        stop_pkt = struct.pack("!HBB", 4, 1, 0x02)
        s.sendall(stop_pkt)
        t_rtsp.join(timeout=3.0)
        s.close()
        assert rtsp_sonuc.get("td_ok"), f"TEARDOWN hatasi: {rtsp_sonuc}"
        print("VAKA 6 MS-MICE SOURCE_READY + RTSP M1..M7 + RTP(5) + M16 + STOP/TEARDOWN -> GECTI")

        # Temiz cikis + E2_OZET + Kural 22 denetimi
        proc.send_signal(signal.SIGTERM)
        proc.wait(timeout=3.0)
        t_out.join(timeout=2.0)
        tum = "\n".join(out_lines)
        for yasak in ["MSI-GIZLI-AD", "198.51.100.51", "127.0.0.1", "deadbeef", "DEADBEEF"]:
            assert yasak not in tum, f"KURAL 22 IHLALI: '{yasak}' ciktida!"
        ozet = [l for l in out_lines if l.startswith("E2_OZET ")]
        assert len(ozet) == 1, f"E2_OZET yok: {out_lines}"
        bek = "E2_OZET mdns_sorgu=2 mdns_duyuru=0 mdns_yanit=2 mdns_veda=0 mice_kabul=5 src_ready=1 stop=1 sec_red=1 mice_err=3 rtsp_m1=1 m2=1 m3=1 m4=1 m5=1 m6=1 m7=1 m16=1 td=1 rtp_pkt=5 rtp_bayt=6640"
        assert ozet[0] == bek, f"E2_OZET uyusmadi:\n  al:  {ozet[0]}\n  bek: {bek}"
        print("VAKA 7 E2_OZET birebir + Kural 22 (0 sizinti) -> GECTI")
        print(ozet[0])
        return 0
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()


if __name__ == "__main__":
    sys.exit(main())
