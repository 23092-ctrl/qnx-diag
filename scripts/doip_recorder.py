"""A recording relay for DoIP, so Wireshark can decode the traffic without capture rights.

Listens on 127.0.0.2:13400 (UDP and TCP), forwards every byte unchanged to the ECU at
127.0.0.1:13400 and back, and writes each chunk to a pcap file as an IPv4 packet between a
tester (10.0.0.1) and the ECU (10.0.0.2), with consistent TCP sequence numbers. Wireshark's
own DoIP and UDS dissectors then decode it: `tshark -r doip.pcap -Y doip`.

    python3 scripts/doip_recorder.py doip.pcap      (Ctrl+C to stop)
    ... then point the tester at 127.0.0.2
"""
import select
import socket
import struct
import sys
import time

LISTEN, ECU, PORT = "127.0.0.2", "127.0.0.1", 13400
TESTER_IP, ECU_IP = bytes([10, 0, 0, 1]), bytes([10, 0, 0, 2])


class Pcap:
    def __init__(self, path):
        self.f = open(path, "wb")
        self.f.write(struct.pack("<IHHiIII", 0xA1B2C3D4, 2, 4, 0, 0, 65535, 101))  # LINKTYPE_RAW
        self.ident = 0

    def packet(self, ip_payload, proto, src, dst):
        self.ident += 1
        total = 20 + len(ip_payload)
        ip = struct.pack(">BBHHHBBH4s4s", 0x45, 0, total, self.ident & 0xFFFF, 0, 64, proto, 0, src, dst)
        csum = 0
        for i in range(0, 20, 2):
            csum += (ip[i] << 8) | ip[i + 1]
        csum = (csum & 0xFFFF) + (csum >> 16)
        ip = ip[:10] + struct.pack(">H", ~csum & 0xFFFF) + ip[12:]
        t = time.time()
        self.f.write(struct.pack("<IIII", int(t), int((t % 1) * 1e6), total, total) + ip + ip_payload)
        self.f.flush()

    def udp(self, data, sport, dport, to_ecu):
        hdr = struct.pack(">HHHH", sport, dport, 8 + len(data), 0)
        self.packet(hdr + data, 17, *(TESTER_IP, ECU_IP) if to_ecu else (ECU_IP, TESTER_IP))


class TcpFlow:
    """One tester connection, written as a TCP stream with a handshake and sequence numbers."""

    def __init__(self, pcap, tester_port):
        self.p, self.tport = pcap, tester_port
        self.seq = {True: 1000, False: 5000}  # next sequence number, by direction (to ECU?)
        self.seg(b"", True, 0x02)
        self.seg(b"", False, 0x12)
        self.seg(b"", True, 0x10)

    def seg(self, data, to_ecu, flags=0x18):
        sport, dport = (self.tport, PORT) if to_ecu else (PORT, self.tport)
        ack = self.seq[not to_ecu] if flags != 0x02 else 0  # next byte expected from the peer
        seq = self.seq[to_ecu]
        hdr = struct.pack(">HHIIBBHHH", sport, dport, seq, ack, 5 << 4, flags,
                          65535, 0, 0)
        self.p.packet(hdr + data, 6, *(TESTER_IP, ECU_IP) if to_ecu else (ECU_IP, TESTER_IP))
        self.seq[to_ecu] += len(data) + (1 if flags in (0x02, 0x12) else 0)


def main():
    pcap = Pcap(sys.argv[1] if len(sys.argv) > 1 else "doip.pcap")
    udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    udp.bind((LISTEN, PORT))
    lst = socket.socket()
    lst.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    lst.bind((LISTEN, PORT))
    lst.listen(4)
    pairs = {}  # socket -> (peer socket, flow, is the tester side)
    udp_peers = {}  # ECU-side UDP socket -> tester address
    print(f"recording DoIP on {LISTEN}:{PORT} -> {ECU}:{PORT}", flush=True)
    while True:
        r, _, _ = select.select([udp, lst, *pairs, *udp_peers], [], [])
        for s in r:
            if s is lst:
                t, addr = lst.accept()
                e = socket.create_connection((ECU, PORT))
                flow = TcpFlow(pcap, addr[1])
                pairs[t] = (e, flow, True)
                pairs[e] = (t, flow, False)
            elif s is udp:
                data, addr = udp.recvfrom(4096)
                e = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
                e.sendto(data, (ECU, PORT))
                udp_peers[e] = addr
                pcap.udp(data, addr[1], PORT, True)
            elif s in udp_peers:
                data, _ = s.recvfrom(4096)
                addr = udp_peers[s]
                udp.sendto(data, addr)
                pcap.udp(data, PORT, addr[1], False)
            else:
                peer, flow, from_tester = pairs[s]
                data = s.recv(65536)
                if not data:
                    for x in (s, peer):
                        pairs.pop(x, None)
                        x.close()
                    continue
                peer.sendall(data)
                flow.seg(data, from_tester)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
