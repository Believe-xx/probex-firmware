#!/usr/bin/env python3
"""Zero-dependency mDNS discovery tool for ProbeX Wi-Fi probes (_probex._tcp.local).

Works directly on Windows PowerShell, macOS, and Linux using only Python stdlib.
Usage:
    python discover_probes.py                  # Multicast scan LAN (2s)
    python discover_probes.py --timeout 3      # Longer scan window
    python discover_probes.py --host 192.168.100.143  # Direct unicast query (e.g. inside WSL2)
"""
import argparse
import socket
import struct
import time


MCAST_GRP = "224.0.0.251"
MCAST_PORT = 5353
SERVICE = "_probex._tcp.local"


def encode_qname(name: str) -> bytes:
    out = bytearray()
    for label in name.strip(".").split("."):
        b = label.encode("utf-8")
        out.append(len(b))
        out.extend(b)
    out.append(0)
    return bytes(out)


def decode_name(pkt: bytes, off: int):
    labels = []
    jumped = False
    orig_off = off
    seen = set()
    while off < len(pkt):
        if off in seen:
            break
        seen.add(off)
        length = pkt[off]
        if length == 0:
            off += 1
            break
        if (length & 0xC0) == 0xC0:
            if off + 1 >= len(pkt):
                break
            ptr = ((length & 0x3F) << 8) | pkt[off + 1]
            if not jumped:
                orig_off = off + 2
                jumped = True
            off = ptr
        else:
            off += 1
            labels.append(pkt[off:off + length].decode("utf-8", "replace"))
            off += length
    return ".".join(labels), (orig_off if jumped else off)


def parse_mdns(pkt: bytes):
    if len(pkt) < 12:
        return []
    _, _, qd, an, ns, ar = struct.unpack("!HHHHHH", pkt[:12])
    off = 12
    for _ in range(qd):
        _, off = decode_name(pkt, off)
        off += 4
    records = []
    for _ in range(an + ns + ar):
        if off + 10 > len(pkt):
            break
        name, off = decode_name(pkt, off)
        if off + 10 > len(pkt):
            break
        rtype, _, _, rdlen = struct.unpack("!HHIH", pkt[off:off + 10])
        off += 10
        rdata = pkt[off:off + rdlen]
        if rtype == 1 and rdlen == 4:
            val = ".".join(str(b) for b in rdata)
        elif rtype == 12:
            val, _ = decode_name(pkt, off)
        elif rtype == 33 and rdlen >= 6:
            _, _, port = struct.unpack("!HHH", rdata[:6])
            tgt, _ = decode_name(pkt, off + 6)
            val = (tgt, port)
        elif rtype == 16:
            txt = {}
            p = 0
            while p < rdlen:
                ln = rdata[p]
                p += 1
                item = rdata[p:p + ln].decode("utf-8", "replace")
                p += ln
                if "=" in item:
                    k, v = item.split("=", 1)
                    txt[k] = v
            val = txt
        else:
            val = None
        records.append((name, rtype, val))
        off += rdlen
    return records


def build_query(qname: str, qtype: int = 12, unicast_reply: bool = True) -> bytes:
    qclass = 0x8001 if unicast_reply else 0x0001
    return struct.pack("!HHHHHH", 0, 0, 1, 0, 0, 0) + encode_qname(qname) + struct.pack("!HH", qtype, qclass)


def local_ipv4_addrs():
    addrs = set()
    try:
        for info in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET):
            ip = info[4][0]
            if not ip.startswith("127."):
                addrs.add(ip)
    except OSError:
        pass
    try:
        tmp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        tmp.connect(("192.0.2.1", 80))
        ip = tmp.getsockname()[0]
        tmp.close()
        if not ip.startswith("127."):
            addrs.add(ip)
    except OSError:
        pass
    return sorted(addrs)


def discover(timeout: float = 2.0, host: str = None):
    query = build_query(SERVICE, 12, unicast_reply=True)
    socks = []
    if host:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        s.settimeout(0.1)
        s.bind(("", 0))
        socks.append((s, (host, MCAST_PORT)))
    else:
        ifaces = local_ipv4_addrs() or ["0.0.0.0"]
        for ip in ifaces:
            try:
                s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
                s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, 2)
                s.settimeout(0.05)
                s.bind((ip, 0))
                if ip != "0.0.0.0":
                    s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF, socket.inet_aton(ip))
                socks.append((s, (MCAST_GRP, MCAST_PORT)))
            except OSError:
                pass

    for s, tgt in socks:
        try:
            s.sendto(query, tgt)
        except OSError:
            pass
    sent_second = False

    instances = {}   # instance_name -> {host, port, txt, ip}
    host_ips = {}    # hostname_lower -> ip

    t0 = time.monotonic()
    while True:
        elapsed = time.monotonic() - t0
        if elapsed >= timeout:
            break
        if not sent_second and elapsed >= 0.4:
            for s, tgt in socks:
                try:
                    s.sendto(query, tgt)
                except OSError:
                    pass
            sent_second = True
        for s, _ in socks:
            try:
                data, (src_ip, _) = s.recvfrom(4096)
            except (socket.timeout, OSError):
                continue
            for name, rtype, val in parse_mdns(data):
                lname = name.lower()
                if rtype == 1 and val:
                    host_ips[lname] = val
                elif rtype == 33 and val:
                    tgt, port = val
                    entry = instances.setdefault(name, {"txt": {}, "src_ip": src_ip})
                    entry["host"] = tgt
                    entry["port"] = port
                elif rtype == 16 and isinstance(val, dict):
                    if lname.endswith("." + SERVICE):
                        entry = instances.setdefault(name, {"txt": {}, "src_ip": src_ip})
                        entry["txt"].update(val)

    for s, _ in socks:
        s.close()

    results = []
    for inst, info in sorted(instances.items()):
        h = info.get("host", "")
        ip = host_ips.get(h.lower(), info.get("src_ip", ""))
        port = info.get("port", 7799)
        txt = info.get("txt", {})
        results.append({
            "serial": txt.get("serial", inst.split(".")[0]),
            "alias": txt.get("alias", ""),
            "board": txt.get("board", ""),
            "hostname": h,
            "ip": ip,
            "port": port,
            "busy": txt.get("busy", "0") == "1",
            "uri": f"tcp://{ip}:{port}" if ip else f"tcp://{h}:{port}",
            "mdns_uri": f"tcp://{h}:{port}" if h else "",
            "web": f"http://{ip}/" if ip else f"http://{h}/",
        })
    return results


def main():
    ap = argparse.ArgumentParser(description="Discover ProbeX Wi-Fi probes via mDNS (_probex._tcp.local)")
    ap.add_argument("--timeout", type=float, default=2.0, help="Discovery window in seconds (default: 2.0)")
    ap.add_argument("--host", type=str, default=None, help="Optional direct IP for unicast query (useful in WSL2)")
    args = ap.parse_args()

    probes = discover(timeout=args.timeout, host=args.host)
    if not probes:
        print("No ProbeX devices found via mDNS (_probex._tcp.local).")
        return

    print(f"{'SERIAL':14s} {'ALIAS':14s} {'STATE':6s} {'IP':16s} {'MDNS HOST':22s} {'PROBE URI'}")
    print("-" * 102)
    for p in probes:
        state = "BUSY" if p["busy"] else "FREE"
        print(f"{p['serial']:14s} {(p['alias'] or '-'):14s} {state:6s} {p['ip']:16s} {p['hostname']:22s} {p['uri']}")


if __name__ == "__main__":
    main()
