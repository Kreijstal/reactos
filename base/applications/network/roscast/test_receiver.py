#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Loopback-only Wi-Fi Display peer for a ReactOS VM using QEMU user networking."""

import argparse
import re
import select
import socket
import struct
import subprocess
import tempfile
import time
from contextlib import ExitStack
from pathlib import Path


HOST = "127.0.0.1"


def negotiate(control, stream, port, audio):
    def receive():
        line = stream.readline(2048).decode("ascii").strip()
        assert line, "RTSP channel closed"
        headers = {}
        while field := stream.readline(2048).decode("ascii").strip():
            key, value = field.split(":", 1)
            headers[key.lower()] = value.strip()
        length = int(headers.get("content-length", 0))
        assert 0 <= length <= 16384
        return line, headers, stream.read(length).decode("ascii")

    def send(line, seq, headers="", body=""):
        message = (f"{line}\r\nCSeq: {seq}\r\n{headers}"
                   f"Content-Length: {len(body)}\r\n\r\n{body}").encode("ascii")
        control.sendall(message[:3])
        control.sendall(message[3:])

    def ok(seq, body=""):
        send("RTSP/1.0 200 OK", seq, body=body)

    assert receive()[0] == "OPTIONS * RTSP/1.0"
    ok(1)
    send("OPTIONS * RTSP/1.0", 12, "Require: org.wfa.wfd1.0\r\n")
    assert receive()[1]["cseq"] == "12"
    query = receive()[2]
    assert "wfd_video_formats" in query and ("wfd_audio_codecs" in query) == audio
    ok(2, "wfd_video_formats: 00 00 01 01 00000001 00000000 00000000 00 0000 0000 00 none none\r\n"
          "wfd_audio_codecs: AAC 00000001 00, LPCM 00000003 00\r\n"
          f"wfd_client_rtp_ports: RTP/AVP/UDP;unicast {port} 0 mode=play\r\n"
          "wfd_content_protection: none\r\n")
    config = receive()[2]
    assert ("wfd_audio_codecs: LPCM 00000002 00" in config) == audio
    url = re.search(r"wfd_presentation_URL: (\S+)", config)[1]
    ok(3)
    assert "wfd_trigger_method: SETUP" in receive()[2]
    ok(4)
    send(f"SETUP {url} RTSP/1.0", 13, f"Transport: RTP/AVP/UDP;unicast;client_port={port}\r\n")
    session = "Session: " + receive()[1]["session"].split(";")[0] + "\r\n"
    send(f"PLAY {url} RTSP/1.0", 14, session)
    assert receive()[1]["cseq"] == "14"

    def handle_control():
        line, headers, body = receive()
        ok(headers["cseq"])
        if line.startswith("GET_PARAMETER"):
            assert not body
            print("Received keepalive")
            return False
        assert "wfd_trigger_method: TEARDOWN" in body
        send(f"TEARDOWN {url} RTSP/1.0", 15, session)
        assert receive()[1]["cseq"] == "15"
        return True

    return handle_control


def run(args, output):
    with ExitStack() as stack:
        udp = stack.enter_context(socket.socket(socket.AF_INET, socket.SOCK_DGRAM))
        udp.bind((HOST, 0))
        udp.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1024 * 1024)
        if args.connected:
            time.sleep(2)  # let the guest open the RTSP listener
        else:
            server = stack.enter_context(socket.create_server((HOST, 7250)))
            server.settimeout(45)
            link = stack.enter_context(server.accept()[0])
            link.settimeout(5)
            source = stack.enter_context(link.makefile("rb"))
            ready = source.read(47)
            assert ready[:7] == bytes.fromhex("002f0101000010")
            assert ready[7:23].decode("utf-16") == "ReactOS"
            assert ready[23:31] == bytes.fromhex("0200021c44030010")
            stop = bytes([0, 42, 1, 2]) + ready[4:23] + ready[28:]

        control = stack.enter_context(socket.create_connection((HOST, args.port), timeout=10))
        stream = stack.enter_context(control.makefile("rb"))
        handle_control = negotiate(control, stream, udp.getsockname()[1], args.audio)
        seq = ssrc = None
        packets = frames = 0
        while True:
            readable, _, _ = select.select([control, udp], [], [], 10)
            assert readable, "stream timeout"
            if udp in readable:
                packet = udp.recv(2048)
                version, pt, number, _, sender = struct.unpack_from(">BBHII", packet)
                assert version == 128 and pt == 33 and 12 < len(packet) <= 1328
                assert seq is None or number == (seq + 1) & 65535
                assert ssrc is None or sender == ssrc
                assert (len(packet) - 12) % 188 == 0 and all(x == 71 for x in packet[12::188])
                if packet[13:15] == b"\x40\0":  # PAT begins each access unit
                    if args.receiver_stop and frames == 15:
                        link.sendall(stop[:2])
                        time.sleep(0.02)
                        link.sendall(stop[2:])
                        assert not source.read(1)
                        break
                    frames += 1
                packets += 1
                seq, ssrc = number, sender
                output.write(packet[12:])
            elif handle_control():
                assert not args.receiver_stop
                if not args.connected:
                    assert source.read(len(stop)) == stop
                break
        assert frames > 0
        print(f"Received {packets} consecutive RTP datagrams")
        return frames


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=29764, help="host port forwarded to guest TCP 7236")
    parser.add_argument("--audio", action="store_true", help="check for 48 kHz stereo LPCM")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--connected", action="store_true", help="start within two seconds of roscast wfd")
    mode.add_argument("--receiver-stop", action="store_true", help="send Stop Projection after 15 frames")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        path = Path(work) / "stream.ts"
        with path.open("wb") as output:
            frames = run(args, output)
        audio = bytearray()
        ts = path.read_bytes()
        block = bytearray()
        for i in range(0, len(ts), 188):
            p = ts[i:i+188]
            if (int.from_bytes(p[1:3], "big") & 8191) != 0x1100:
                continue
            start = 5 + p[4] if p[3] & 32 else 4
            if p[1] & 64:
                assert not block and p[start:start+4] == b"\x00\x00\x01\xbd"
                assert p[start+16:start+20] == b"\xa0\x06\x00\x11"
                start += 20
            block.extend(p[start:])
            if len(block) == 1920:
                audio.extend(block)
                block.clear()
        assert bool(audio) == args.audio
        if args.audio:
            print(f"Received {len(audio)//1920} stereo blocks, {sum(b != 0 for b in audio)} non-zero bytes")
        subprocess.run(["ffmpeg", "-v", "error", "-xerror", "-i", path, "-f", "null", "-"], check=True)
        result = subprocess.check_output([
            "ffprobe", "-v", "error", "-count_frames", "-select_streams", "v",
            "-show_entries", "stream=codec_name,width,height,nb_read_frames", "-of", "csv=p=0", path
        ], text=True)
        assert f"h264,640,480,{frames}" in result.splitlines()
        print(f"PASS decoded {frames} frames of 640x480 H.264")


if __name__ == "__main__":
    main()
