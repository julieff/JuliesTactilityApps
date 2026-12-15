#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Builds ssh-keygen for the host and checks its files against OpenSSH's ssh-keygen."""
import os, subprocess, sys, tempfile
from hostbuild import build

tmp = tempfile.mkdtemp()
binary = build("ssh-keygen", tmp)
home = os.path.join(tmp, "home", "nested")
env = {**os.environ, "SSH_TEST_HOME": home}
failures = 0

def run(args=(), stdin=b""):
    return subprocess.run([binary, *args], input=stdin, env=env, capture_output=True, timeout=20)

def check(name, ok, detail=""):
    global failures
    failures += not ok
    print(("ok   " if ok else "FAIL ") + name + ("" if ok else f"  {detail}"))

key = os.path.join(home, "id_ed25519")
r = run()
check("creates the default key", r.returncode == 0 and os.path.isfile(key), r)
pub = open(key + ".pub", "rb").read() if os.path.isfile(key + ".pub") else b""
check("prints the public key", pub != b"" and pub in r.stdout, r)
if os.path.isfile(key):
    os.chmod(key, 0o600)
    o = subprocess.run(["ssh-keygen", "-y", "-f", key], capture_output=True)
    check("OpenSSH reads the private key", o.returncode == 0 and o.stdout == pub, o)
before = open(key, "rb").read() if os.path.isfile(key) else b""
r = run(stdin=b"n\r")
check("declining keeps the existing key", r.returncode != 0 and open(key, "rb").read() == before, r)
r = run(stdin=b"")
check("closed stdin keeps the existing key", r.returncode != 0 and open(key, "rb").read() == before, r)
r = run(stdin=b"y\r")
check("confirming replaces the key", r.returncode == 0 and open(key, "rb").read() != before, r)

other = os.path.join(tmp, "openssh_made")
subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-C", "x", "-f", other], check=True)
r = run(["-y", "-f", other])
want = open(other + ".pub", "rb").read().split()[:2]
check("-y reads a key made by OpenSSH", r.returncode == 0 and r.stdout.split()[:2] == want, r)

locked = os.path.join(tmp, "locked")
subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "secret123", "-f", locked], check=True)
r = run(["-y", "-f", locked])
check("-y explains a passphrase-protected key", r.returncode != 0 and b"passphrase" in r.stderr, r)
r = run(["-y", "-f", os.path.join(tmp, "missing")])
check("-y reports a missing file", r.returncode != 0 and r.stderr != b"", r)
sys.exit(bool(failures))
