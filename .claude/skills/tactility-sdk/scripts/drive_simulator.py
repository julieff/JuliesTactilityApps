#!/usr/bin/env python3
"""Drives a running simulator through its development server: starts apps, sends input, takes screenshots.

Usage: HOME=<scratch folder> drive_simulator.py <sdk version> <simulator copy> <command> [<command> ...]

  run <app id>          tap <x> <y>          swipe <x0> <y0> <x1> <y1>
  type <text>           key <name>           shot <file.png>          sleep <seconds>

Key names are those of CODEPOINTS in the SDK's _remote_viewer.py, such as "Enter".
Only the simulator of <simulator copy> is driven: the answering server must have its certificate.
The scratch HOME keeps the client certificate and known hosts apart from the user's own.
"""
import argparse
import hashlib
import os
import queue
import ssl
import sys
import time

HOST, PORT = "127.0.0.1", 6667

if len(sys.argv) < 4:
    sys.exit(__doc__)
version = sys.argv[1]
real_home = os.path.expanduser(f"~{os.environ.get('USER', '')}")
sys.path.insert(0, os.path.join(real_home, ".tactility", "sdk", version, "tools"))
import shell
import _remote_viewer as viewer

session = None


def remote():
    global session
    if session is None:
        connection = shell.open_session(HOST, PORT, "remote")
        connection.read_frame(10)
        session = viewer.RemoteSession(connection)
        session.start()
        session.set_inputs(viewer.DEFAULT_INPUTS)
        time.sleep(0.3)
    return session


def check_session():
    """Exits when the remote session ended, because input sent to it is dropped"""
    while session is not None:
        try:
            kind, value = session.events.get_nowait()
        except queue.Empty:
            return
        if kind == "closed":
            sys.exit(f"The remote session ended: {value}")


def certificate_fingerprint(simulator):
    path = os.path.join(simulator, "data", "tactility", "service", "development-server", "server.crt")
    try:
        with open(path, "rb") as file:
            certificate = file.read()
    except OSError as error:
        sys.exit(f"Cannot read the certificate of the simulator copy: {error}")
    if certificate.startswith(b"-----BEGIN"):
        certificate = ssl.PEM_cert_to_DER_cert(certificate.decode("ascii"))
    return hashlib.sha256(certificate).hexdigest()


def touch(points, hold):
    remote().send_touch(points)
    time.sleep(hold)


def press(code):
    remote().send_key(code, True)
    time.sleep(0.03)
    remote().send_key(code, False)
    time.sleep(0.03)


def screenshot(path):
    code, output = shell.run_command(HOST, PORT, "screenshot", 30)
    if code != 0:
        sys.exit(output)
    remote_path = output.strip().splitlines()[-1]
    shell.run_pull(argparse.Namespace(host=HOST, port=PORT, remote_path=remote_path, local_path=path))
    shell.run_command(HOST, PORT, f"rm {remote_path}")


expected = certificate_fingerprint(sys.argv[2])
probe = shell.Connection(HOST, PORT)
answered = probe.fingerprint
probe.close()
if answered != expected:
    sys.exit(f"{HOST}:{PORT} is not the simulator of {sys.argv[2]}: another server answers there")
shell.write_known_host(f"{HOST}:{PORT}", expected)
# A later change of the certificate then fails instead of asking to accept it
sys.stdin = open(os.devnull)

arguments = sys.argv[3:]
while arguments:
    command = arguments.pop(0)
    if command == "run":
        shell.run(HOST, PORT, arguments.pop(0))
        time.sleep(2)
    elif command == "tap":
        x, y = int(arguments.pop(0)), int(arguments.pop(0))
        touch([(x, y)], 0.15)
        touch([], 0.8)
    elif command == "swipe":
        x0, y0, x1, y1 = (int(arguments.pop(0)) for _ in range(4))
        for step in range(11):
            touch([(x0 + (x1 - x0) * step // 10, y0 + (y1 - y0) * step // 10)], 0.04)
        touch([], 1.2)
    elif command == "type":
        for character in arguments.pop(0):
            press(ord(character))
        time.sleep(0.6)
    elif command == "key":
        press(viewer.CODEPOINTS[arguments.pop(0)])
        time.sleep(0.6)
    elif command == "shot":
        screenshot(arguments.pop(0))
    elif command == "sleep":
        time.sleep(float(arguments.pop(0)))
    else:
        sys.exit(f"Unknown command: {command}")
    check_session()

if session:
    session.close()
    time.sleep(0.3)
