#!/usr/bin/env python3
"""Sahte PTY + sahte VHCI socketpair ile kk-bt-kopru birim ve protokol testi."""
import os, pty, select, signal, socket, struct, subprocess, sys, time

BIN = sys.argv[1]


def ps_frame(tur: int, yuk: bytes) -> bytes:
    top = 4 + len(yuk) + 1
    return bytes([0x7E, tur, top & 0xFF, (top >> 8) & 0xFF]) + yuk + bytes([0x7E])


def ps_read(fd: int, timeout: float = 3.0):
    buf = bytearray()
    son = time.monotonic() + timeout
    while time.monotonic() < son:
        r, _, _ = select.select([fd], [], [], 0.2)
        if not r:
            continue
        c = os.read(fd, 4096)
        if not c:
            break
        buf.extend(c)
        while buf and buf[0] != 0x7E:
            buf.pop(0)
        if len(buf) >= 4:
            top = buf[2] | (buf[3] << 8)
            if len(buf) >= top and buf[top - 1] == 0x7E:
                tur = buf[1]
                yuk = bytes(buf[4:top - 1])
                return tur, yuk, bytes(buf[top:])
    raise TimeoutError(f"ps_read timeout; elde {len(buf)} B: {buf.hex()}")


def test_only_init():
    m, s = pty.openpty()
    sname = os.ttyname(s)
    p = subprocess.Popen(
        [BIN, "--tty", sname, "--baud", "5000000", "--crtscts", "0", "--bcpu-path", "none", "--only-init"],
        stderr=subprocess.PIPE,
    )
    time.sleep(0.1)
    os.write(m, ps_frame(0x00, b"\x00"))  # SYS_INF_PF_INIT
    gelen = []
    kalan = b""
    while len(gelen) < 3:
        if kalan:
            buf = bytearray(kalan)
            kalan = b""
            while len(buf) >= 4:
                top = buf[2] | (buf[3] << 8)
                if len(buf) >= top:
                    gelen.append((buf[1], bytes(buf[4:top - 1])))
                    del buf[:top]
                else:
                    break
            kalan = bytes(buf)
            if len(gelen) >= 3:
                break
        t, y, rem = ps_read(m)
        gelen.append((t, y))
        kalan = rem
    assert gelen == [(0, b"\x12"), (0, b"\x14"), (0, b"\x00")], f"U1-U3 yanlis: {gelen}"
    os.write(m, ps_frame(0x00, b"\x01"))  # SYS_INF_BT_INIT
    t, y, _ = ps_read(m)
    assert t == 1 and y == b"\x01\x03\x0c\x00", f"HCI_Reset yanlis: {t} {y.hex()}"
    os.write(m, ps_frame(0x01, b"\x04\x0e\x04\x01\x03\x0c\x00"))
    t, y, _ = ps_read(m)
    assert t == 1 and y == b"\x01\x01\x10\x00", f"HCI_Ver yanlis: {t} {y.hex()}"
    os.write(m, ps_frame(0x01, b"\x04\x0e\x0c\x01\x01\x10\x00\x08\x01\x00\x08\x0f\x01\x02\x00"))
    # Kapanis: U5 + U6
    t, y, rem = ps_read(m)
    assert t == 0 and y == b"\x01", f"U5 yanlis: {t} {y.hex()}"
    os.write(m, ps_frame(0x00, b"\x07"))  # SYS_INF_BT_EXIT
    if rem:
        assert rem == ps_frame(0x00, b"\x10")
    else:
        t, y, _ = ps_read(m)
        assert t == 0 and y == b"\x10", f"U6 yanlis: {t} {y.hex()}"
    err = p.stderr.read().decode()
    rc = p.wait(timeout=3)
    os.close(m); os.close(s)
    assert rc == 0, f"only-init rc={rc}\n{err}"
    assert "HCI_Version status=0x00 hci=0x08 lmp=0x08 manf=0x010f" in err, err
    print("  [OK] test_only_init (PF_INIT -> U1/U2/U3 -> BT_INIT -> HCI_Reset/Ver -> U5 -> BT_EXIT -> U6)")


def test_vhci_ogf3f_ve_kopru():
    m, s = pty.openpty()
    sname = os.ttyname(s)
    v_host, v_child = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
    os.set_inheritable(v_child.fileno(), True)
    p = subprocess.Popen(
        [BIN, "--tty", sname, "--baud", "5000000", "--crtscts", "0", "--bcpu-path", "none",
         "--vhci-fd", str(v_child.fileno())],
        pass_fds=(v_child.fileno(),),
        stderr=subprocess.PIPE,
    )
    v_child.close()
    time.sleep(0.1)
    os.write(m, ps_frame(0x00, b"\x00"))
    # U1+U2+U3 oku
    rx = b""
    while len(rx) < 18:
        rx += os.read(m, 64)
    assert rx == ps_frame(0, b"\x12") + ps_frame(0, b"\x14") + ps_frame(0, b"\x00")
    os.write(m, ps_frame(0x00, b"\x01"))
    time.sleep(0.1)

    # 1) OGF 0x3F vendor komutu (0xFC01) -> ENGELLENMELI, BCPU'ya GITMEMELI, VHCI'ye status=0x01 donmeli!
    v_host.send(b"\x01\x01\xfc\x02\xaa\xbb")
    v_host.settimeout(2.0)
    ev = v_host.recv(256)
    assert ev == b"\x04\x0e\x04\x01\x01\xfc\x01", f"OGF3F yaniti yanlis: {ev.hex()}"
    r, _, _ = select.select([m], [], [], 0.2)
    assert not r, "HATA: OGF 0x3F komutu BCPU'ya sizdi!"

    # 2) Standart HCI_Reset -> BCPU'ya gitmeli, donus VHCI'ye ulasmali
    v_host.send(b"\x01\x03\x0c\x00")
    t, y, _ = ps_read(m)
    assert t == 1 and y == b"\x01\x03\x0c\x00"
    # Araya bir FM paketi (func_type=0x03) sıkıştır: dusurulmeli!
    os.write(m, ps_frame(0x03, b"\xde\xad\xbe\xef") + ps_frame(0x01, b"\x04\x0e\x04\x01\x03\x0c\x00"))
    ev = v_host.recv(256)
    assert ev == b"\x04\x0e\x04\x01\x03\x0c\x00", f"VHCI RX yanlis: {ev.hex()}"

    # 3) SIGTERM -> U5 + BT_EXIT + U6
    p.send_signal(signal.SIGTERM)
    t, y, rem = ps_read(m)
    assert t == 0 and y == b"\x01"
    os.write(m, ps_frame(0x00, b"\x07"))
    if not rem:
        t, y, _ = ps_read(m)
        assert t == 0 and y == b"\x10"
    err = p.stderr.read().decode()
    rc = p.wait(timeout=3)
    v_host.close(); os.close(m); os.close(s)
    assert rc == 0, f"vhci rc={rc}\n{err}"
    assert "ogf3f_engel=1" in err and "diger_dus=1" in err and "bt_tx=1" in err and "vhci_tx=1" in err, err
    print("  [OK] test_vhci_ogf3f_ve_kopru (OGF 0x3F engel=1, FM dus=1, HCI kopru=1, temiz kapanis)")


if __name__ == "__main__":
    test_only_init()
    test_vhci_ogf3f_ve_kopru()
    print("test_bt_kopru: TUM TESTLER GECTI (0 hata)")
