#!/usr/bin/env python3
"""End-to-end tests for a local PennCloud cluster (standard library only).

Starts the cluster with start_all.sh from an empty data directory, then checks
accounts, drive, webmail, SMTP, worker failover/recovery and a full restart.

    python3 tests/e2e_test.py            # from the repository root
    python3 tests/e2e_test.py --keep     # leave the cluster running afterwards
"""

import argparse
import hashlib
import http.client
import json
import os
import random
import re
import shutil
import signal
import smtplib
import subprocess
import sys
import time
import urllib.parse
import uuid
from email.message import EmailMessage

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FRONTEND = ("127.0.0.1", 9001)
FRONTEND2 = ("127.0.0.1", 9002)
BALANCER = ("127.0.0.1", 9000)
COORDINATOR = ("127.0.0.1", 8000)
SMTP = ("127.0.0.1", 2500)
WORKERS = {1: 8001, 2: 8002, 3: 8003}

passed = 0
failed = []


def check(cond, name, detail=""):
    global passed
    if cond:
        passed += 1
        print(f"  ok    {name}")
    else:
        failed.append(name)
        print(f"  FAIL  {name} {detail}")
    return cond


def section(title):
    print(f"\n== {title}")


class Client:
    """Minimal HTTP client that keeps the session cookie and never follows redirects."""

    def __init__(self, addr=FRONTEND):
        self.addr = addr
        self.cookie = None

    def request(self, method, path, body=None, headers=None, timeout=60):
        conn = http.client.HTTPConnection(*self.addr, timeout=timeout)
        hdrs = dict(headers or {})
        if self.cookie:
            hdrs["Cookie"] = f"sid={self.cookie}"
        conn.request(method, path, body=body, headers=hdrs)
        resp = conn.getresponse()
        data = resp.read()
        for name, value in resp.getheaders():
            if name.lower() == "set-cookie" and value.startswith("sid="):
                self.cookie = value.split(";", 1)[0][4:] or None
        conn.close()
        return resp.status, dict((k.lower(), v) for k, v in resp.getheaders()), data

    def form(self, path, fields):
        body = urllib.parse.urlencode(fields)
        return self.request("POST", path, body, {"Content-Type": "application/x-www-form-urlencoded"})

    def json_post(self, path, obj):
        return self.request("POST", path, json.dumps(obj), {"Content-Type": "application/json"})

    def upload(self, folder, filename, content):
        boundary = uuid.uuid4().hex
        quoted = filename.replace('"', "%22")
        body = (
            f"--{boundary}\r\nContent-Disposition: form-data; name=\"path\"\r\n\r\n{folder}\r\n"
            f"--{boundary}\r\nContent-Disposition: form-data; name=\"file\"; filename=\"{quoted}\"\r\n"
            f"Content-Type: application/octet-stream\r\n\r\n"
        ).encode() + content + f"\r\n--{boundary}--\r\n".encode()
        return self.request("POST", "/upload", body, {"Content-Type": f"multipart/form-data; boundary={boundary}"})

    def download(self, folder, filename):
        q = urllib.parse.urlencode({"file": filename, "path": folder})
        return self.request("GET", f"/download?{q}")

    def files(self, folder):
        status, _, data = self.request("GET", "/api/files?" + urllib.parse.urlencode({"path": folder}))
        return json.loads(data) if status == 200 else None

    def mail(self, folder):
        status, _, data = self.request("GET", f"/api/{folder}")
        return json.loads(data) if status == 200 else None


def drive_error(headers):
    """Error message carried by a drive redirect, or None on success."""
    loc = headers.get("location", "")
    query = urllib.parse.parse_qs(urllib.parse.urlparse(loc).query)
    return query.get("error", [None])[0]


def signup_login(user, password):
    c = Client()
    c.form("/signup", {"username": user, "password": password, "confirm_password": password})
    status, headers, _ = c.form("/login", {"username": user, "password": password})
    assert status == 302 and c.cookie, f"login failed for {user}: {status}"
    return c


def wait_for(predicate, timeout, interval=0.5):
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            if predicate():
                return True
        except Exception:
            pass
        time.sleep(interval)
    return False


def worker_status(port):
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=2)
    conn.request("GET", "/status")
    data = json.loads(conn.getresponse().read())
    conn.close()
    return data


def worker_pid(n):
    with open(os.path.join(ROOT, "KVS", "data", f"worker{n}", "pid")) as f:
        return int(f.read().strip())


def kill_worker(n):
    os.kill(worker_pid(n), signal.SIGKILL)


def start_worker(n):
    subprocess.run(["./run_worker.sh", str(WORKERS[n]), "127.0.0.1:8000", f"data/worker{n}", "--verbose"],
                   cwd=os.path.join(ROOT, "KVS"), check=True, stdout=subprocess.DEVNULL)


def wait_worker_synced(n, timeout=30):
    return wait_for(lambda: (lambda s: s["in_ring"] and s["synced"])(worker_status(WORKERS[n])), timeout)


def wait_members(n, expected, timeout=30):
    return wait_for(lambda: worker_status(WORKERS[n])["members"] == expected, timeout)


def start_cluster(clean):
    subprocess.run(["bash", "kill_all.sh"], cwd=ROOT, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    if clean:
        shutil.rmtree(os.path.join(ROOT, "KVS", "data"), ignore_errors=True)
    subprocess.run(["bash", "start_all.sh"], cwd=ROOT, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)
    ok = all(wait_worker_synced(n) for n in WORKERS)
    ok = ok and wait_for(lambda: Client().request("GET", "/login")[0] == 200, 30)
    ok = ok and wait_for(lambda: Client(FRONTEND2).request("GET", "/login")[0] == 200, 30)
    return ok


# ---------------------------------------------------------------------------

def test_accounts():
    section("accounts")
    c = Client()
    status, headers, _ = c.form("/signup", {"username": "alice", "password": "pw-1", "confirm_password": "pw-1"})
    check(status == 302 and headers.get("location") == "/login", "signup redirects to login")
    status, _, body = c.form("/signup", {"username": "alice", "password": "x", "confirm_password": "x"})
    check(b"already exists" in body, "duplicate username rejected")
    status, _, body = c.form("/signup", {"username": "bad:name", "password": "x", "confirm_password": "x"})
    check(b"letters, digits" in body, "username with ':' rejected")

    status, _, body = c.form("/login", {"username": "alice", "password": "wrong"})
    check(status == 200 and c.cookie is None and b"Invalid" in body, "wrong password rejected")
    status, _, _ = c.form("/login", {"username": "nobody", "password": "anything"})
    check(c.cookie is None, "login to a missing account does not create it")

    status, headers, _ = c.form("/login", {"username": "alice", "password": "pw-1"})
    check(status == 302 and c.cookie, "login succeeds")
    status, headers, _ = Client().form("/login", {"username": "alice", "password": "pw-1"})
    cookie = headers.get("set-cookie", "")
    check("HttpOnly" in cookie and "SameSite=Lax" in cookie, "session cookie is HttpOnly and SameSite", cookie)

    status, _, body = c.request("GET", "/dashboard")
    check(status == 200 and b"alice" in body and b"$storage" not in body and b"0 B / 1.0 GB" in body,
          "dashboard renders usage")

    status, _, body = c.form("/settings/password", {"current_password": "wrong", "new_password": "a", "confirm_password": "a"})
    check(b"Current password is incorrect." in body, "password change checks the current password")
    status, headers, _ = c.form("/settings/password", {"current_password": "pw-1", "new_password": "pw-2", "confirm_password": "pw-2"})
    check(status == 302 and "saved=password" in headers.get("location", ""), "password change succeeds")
    status, _, body = c.request("GET", "/settings?saved=password")
    check(b"Your password has been changed." in body, "settings page shows the success message")
    check(Client().form("/login", {"username": "alice", "password": "pw-2"})[0] == 302, "new password works")
    check(Client().form("/login", {"username": "alice", "password": "pw-1"})[0] == 200, "old password no longer works")

    status, _, _ = c.request("GET", "/account/delete")
    check(status == 405, "account deletion refuses GET")

    t1 = signup_login("temp", "pw")
    t2 = Client()
    t2.form("/login", {"username": "temp", "password": "pw"})
    t1.upload("/", "t.txt", b"temp data")
    status, _, body = t1.request("POST", "/account/delete")
    check(status == 200 and b"Account Deleted" in body, "account deletion")
    signup_login("temp", "other")
    status, headers, _ = t2.request("GET", "/dashboard")
    check(status == 302 and headers.get("location") == "/login",
          "other sessions of a deleted account do not reach a new account with the same name")
    t3 = signup_login("temp2", "pw")
    check(Client().form("/login", {"username": "temp", "password": "pw"})[0] == 200, "deleted password is gone")

    status, _, _ = c.request("GET", "/../../../../etc/passwd")
    check(status == 404, "static handler blocks path traversal")

    d = Client()
    d.cookie = c.cookie
    d.request("GET", "/logout")
    status, headers, _ = d.request("GET", "/dashboard")
    check(status == 302 and headers.get("location") == "/login", "logout ends the session")


def test_drive():
    section("drive")
    c = signup_login("drive", "pw")
    text = b"hello world\n"
    status, headers, _ = c.upload("/", "my notes.txt", text)
    check(status == 302 and drive_error(headers) is None, "upload file with a space in its name")
    status, headers, body = c.download("/", "my notes.txt")
    check(status == 200 and body == text, "download returns the same bytes")
    check("filename*=UTF-8''my%20notes.txt" in headers.get("content-disposition", ""), "Content-Disposition keeps the name")

    uni = "报告 v2 (final).txt".encode()
    c.upload("/", "报告 v2 (final).txt", uni)
    check(c.download("/", "报告 v2 (final).txt")[2] == uni, "non-ASCII file name round trip")

    blob = os.urandom(3 * 1024 * 1024 + 12345)   # four 1 MB chunks
    status, headers, _ = c.upload("/", "random.bin", blob)
    check(drive_error(headers) is None, "upload 3 MB binary")
    status, _, body = c.download("/", "random.bin")
    check(hashlib.sha256(body).digest() == hashlib.sha256(blob).digest(), "binary file intact")

    c.upload("/", "empty.txt", b"")
    check(c.download("/", "empty.txt")[:3:2] == (200, b""), "empty file round trip")

    status, headers, _ = c.upload("/", "bad,name.txt", b"x")
    check(drive_error(headers) is not None, "name with ',' rejected")

    # Rename, then re-upload under the old name: the renamed file must keep its content
    c.upload("/", "a.txt", b"original")
    status, headers, _ = c.form("/rename-file", {"old_name": "a.txt", "new_name": "b.txt", "current_path": "/"})
    check(drive_error(headers) is None, "rename file")
    c.upload("/", "a.txt", b"NEW CONTENT")
    check(c.download("/", "b.txt")[2] == b"original", "renamed file keeps its content after re-upload of old name")
    check(c.download("/", "a.txt")[2] == b"NEW CONTENT", "new file under the old name")
    status, headers, _ = c.form("/rename-file", {"old_name": "a.txt", "new_name": "b.txt", "current_path": "/"})
    check(drive_error(headers) is not None, "rename onto an existing name rejected")

    # Folders: create, upload, rename, move, then read back
    for name in ("d1", "dst"):
        c.form("/create-folder", {"folder_name": name, "current_path": "/"})
    status, headers, _ = c.form("/create-folder", {"folder_name": "d1", "current_path": "/"})
    check(drive_error(headers) is not None, "duplicate folder rejected")
    c.form("/create-folder", {"folder_name": "sub", "current_path": "/d1"})
    c.upload("/d1", "in-d1.txt", b"d1 file")
    c.upload("/d1/sub", "deep.txt", b"deep file")
    c.form("/rename-file", {"old_name": "in-d1.txt", "new_name": "renamed.txt", "current_path": "/d1"})
    status, headers, _ = c.form("/rename-folder", {"old_name": "d1", "new_name": "d2", "current_path": "/"})
    check(drive_error(headers) is None, "rename folder")
    status, headers, _ = c.form("/move-folder", {"folder_name": "d2", "source_path": "/", "dest_path": "/dst"})
    check(drive_error(headers) is None, "move folder")
    check(c.download("/dst/d2", "renamed.txt")[2] == b"d1 file", "file survives rename + folder rename + move")
    check(c.download("/dst/d2/sub", "deep.txt")[2] == b"deep file", "nested file survives folder move")
    check(c.files("/d1") is None and c.files("/d2") is None, "old folder paths are gone")
    status, headers, _ = c.form("/move-folder", {"folder_name": "d2", "source_path": "/dst", "dest_path": "/dst/d2/sub"})
    check(drive_error(headers) is not None, "moving a folder into itself rejected")
    c.form("/create-folder", {"folder_name": "dst2", "current_path": "/"})
    status, headers, _ = c.form("/move-folder", {"folder_name": "dst", "source_path": "/", "dest_path": "/dst2"})
    check(drive_error(headers) is None, "folder can move into a sibling sharing its name prefix")
    status, headers, _ = c.form("/move-file", {"file_name": "b.txt", "source_path": "/", "dest_path": "/nope"})
    check(drive_error(headers) is not None, "move to a missing folder rejected")
    status, headers, _ = c.form("/move-file", {"file_name": "b.txt", "source_path": "/", "dest_path": "/dst2"})
    check(drive_error(headers) is None and c.download("/dst2", "b.txt")[2] == b"original", "move file")

    # Overwrite and usage accounting
    c.upload("/", "size.txt", b"x" * 1000)
    c.upload("/", "size.txt", b"x" * 10)
    names = [f["name"] for f in c.files("/")["files"]]
    check(names.count("size.txt") == 1, "overwrite keeps one entry")
    status, _, body = c.request("GET", "/dashboard")
    used = re.search(rb'storage-text">([^<]+)', body).group(1).decode()
    check(used.startswith("3.0 MB"), "usage counts each byte once", used)

    status, headers, _ = c.form("/delete-folder", {"folder": "dst2", "path": "/"})
    check(drive_error(headers) is None and c.files("/dst2") is None, "delete folder recursively")
    status, _, _ = c.request("GET", "/delete?" + urllib.parse.urlencode({"file": "size.txt", "path": "/"}))
    check(status == 405, "delete refuses GET")
    c.form("/delete", {"file": "random.bin", "path": "/"})
    c.form("/delete", {"file": "size.txt", "path": "/"})
    status, _, body = c.request("GET", "/dashboard")
    used = re.search(rb'storage-text">([^<]+)', body).group(1).decode()
    remaining = len(text) + len(uni) + len(b"NEW CONTENT")   # my notes, 报告, a.txt, empty.txt
    check(used.startswith(f"{remaining} B"), "usage drops after deletes", used)

    # Escaping: '<' and '>' are not allowed in names, '&' and quotes are
    status, headers, _ = c.upload("/", '<img src=x onerror=alert(1)>.txt', b"x")
    check(drive_error(headers) is not None, "name with '<' rejected")
    c.upload("/", "Tom & Jerry's.txt", b"x")
    status, _, body = c.request("GET", "/drive?path=/")
    check(b"Tom &amp; Jerry&#39;s.txt" in body and b"Jerry's.txt\"" not in body, "file names are HTML-escaped")
    status, _, body = c.request("GET", "/drive?path=" + urllib.parse.quote('/"><script>alert(1)</script>'))
    check(b"<script>alert(1)" not in body, "path parameter is not reflected unescaped")
    status, _, body = c.request("GET", "/api/files?path=/")
    check(status == 200 and json.loads(body)["files"], "/api/files returns valid JSON")


def test_mail():
    section("webmail")
    a = signup_login("mia", "pw")
    b = signup_login("ben", "pw")
    message = 'Line with "quotes" and \\backslash\n.\n..two dots\nUnicode: 你好 café 😀'
    status, _, body = a.json_post("/api/sendemail", {"to": "ben", "subject": "Hi \"Ben\" 你好", "message": message})
    check(status == 200, "send internal mail", body)
    inbox = b.mail("inbox")
    check(inbox and inbox[-1]["subject"] == 'Hi "Ben" 你好', "subject arrives intact", inbox and inbox[-1]["subject"])
    check(inbox and inbox[-1]["content"] == message, "body arrives intact (dots, quotes, UTF-8)",
          repr(inbox[-1]["content"]) if inbox else "")
    check(inbox and inbox[-1]["sender"] == "mia@penncloud", "sender recorded")
    sent = a.mail("sent")
    check(sent and sent[-1]["content"] == message and sent[-1]["recipient"] == "ben@penncloud", "copy in sender's Sent")

    status, _, body = a.json_post("/api/sendemail", {"to": "ghost", "subject": "x", "message": "y"})
    check(status == 502 and b"No such user" in body, "unknown recipient reported to the sender", body)
    status, _, body = a.json_post("/api/sendemail", {"to": "not an address", "subject": "x", "message": "y"})
    check(status == 400, "malformed recipient rejected")

    signup_login("cara", "pw")
    status, _, _ = a.json_post("/api/sendemail", {"to": "ben, cara@penncloud", "subject": "group", "message": "both"})
    c = Client()
    c.form("/login", {"username": "cara", "password": "pw"})
    check(status == 200 and b.mail("inbox")[-1]["subject"] == "group" and c.mail("inbox")[-1]["subject"] == "group",
          "multiple recipients")

    first = b.mail("inbox")[0]["id"]
    b.json_post("/api/delete-email", {"id": first})
    check(first not in [m["id"] for m in b.mail("inbox")] and first in [m["id"] for m in b.mail("trash")],
          "delete moves mail to trash")
    status, _, body = b.json_post("/api/restore-email", {"id": first})
    check(status == 200 and first in [m["id"] for m in b.mail("inbox")] and not b.mail("trash"), "restore from trash")
    b.json_post("/api/delete-email", {"id": first})
    b.json_post("/api/delete-permanently", {"id": first})
    check(not b.mail("trash") and first not in [m["id"] for m in b.mail("inbox")], "delete permanently")

    sent_id = a.mail("sent")[0]["id"]
    a.json_post("/api/delete-email", {"id": sent_id, "folder": "sent"})
    a.json_post("/api/restore-email", {"id": sent_id})
    check(sent_id in [m["id"] for m in a.mail("sent")], "sent mail restores to Sent")

    # Raw SMTP: EHLO, two messages in one session, unknown user
    with smtplib.SMTP(*SMTP, timeout=10) as s:
        code, _ = s.ehlo("tester")
        check(code == 250, "SMTP EHLO supported")
        m1 = EmailMessage()
        m1["From"], m1["To"], m1["Subject"] = "ext@example.com", "ben@penncloud", "first"
        m1.set_content("one")
        s.send_message(m1)
        m2 = EmailMessage()
        m2["From"], m2["To"], m2["Subject"] = "ext@example.com", "cara@penncloud", "second"
        m2.set_content("two")
        s.send_message(m2)
        try:
            s.sendmail("ext@example.com", ["ghost@penncloud"], "Subject: x\r\n\r\ny")
            refused = False
        except smtplib.SMTPRecipientsRefused:
            refused = True
        check(refused, "SMTP rejects unknown local user")
    ben_subjects = [m["subject"] for m in b.mail("inbox")]
    cara_subjects = [m["subject"] for m in c.mail("inbox")]
    check("first" in ben_subjects and "second" not in ben_subjects and "second" in cara_subjects,
          "second message in a session goes only to its own recipient", (ben_subjects, cara_subjects))


def test_balancer():
    section("load balancer")
    seen = set()
    for _ in range(4):
        status, headers, _ = Client(BALANCER).request("GET", "/login", headers={"Host": "localhost:9000"})
        seen.add(headers.get("location", ""))
    check(seen == {"http://localhost:9001/login", "http://localhost:9002/login"},
          "round-robin redirects keep the client's host name", seen)


def test_failover():
    section("worker failure and recovery")
    c = signup_login("ft", "pw")
    files = {}

    def put(name):
        data = os.urandom(random.randint(1, 2_500_000))
        status, headers, _ = c.upload("/", name, data)
        files[name] = data
        return status == 302 and drive_error(headers) is None

    def all_readable():
        bad = [n for n, d in files.items() if c.download("/", n)[2] != d]
        return not bad, bad

    check(all(put(f"before-{i}.bin") for i in range(4)), "uploads with all workers up")

    kill_worker(1)
    t0 = time.time()
    ok, bad = all_readable()
    check(ok, "reads keep working right after a worker dies", bad)
    check(put("during-1.bin"), "write succeeds while worker1 is down (waits for failover)",
          f"{time.time() - t0:.1f}s")
    check(wait_members(2, 2), "coordinator removes the dead worker")
    check(all(put(f"down1-{i}.bin") for i in range(3)), "more writes with worker1 down")

    start_worker(1)
    check(wait_worker_synced(1) and wait_members(1, 3), "worker1 rejoins and syncs")

    # Only worker1 left: everything, including what was written while it was
    # down, must have been recovered onto it.
    kill_worker(2)
    kill_worker(3)
    check(wait_members(1, 1), "worker2 and worker3 gone")
    ok, bad = all_readable()
    check(ok, "worker1 alone serves every file (recovery copied the missed writes)", bad)
    check(put("only-w1.bin"), "write with a single live worker")

    start_worker(2)
    start_worker(3)
    check(wait_worker_synced(2) and wait_worker_synced(3) and wait_members(1, 3), "worker2 and worker3 rejoin")
    kill_worker(1)
    check(wait_members(2, 2), "worker1 gone")
    ok, bad = all_readable()
    check(ok, "worker2+3 serve every file after recovering from worker1", bad)
    start_worker(1)
    check(wait_worker_synced(1) and wait_members(1, 3), "cluster back to three workers")
    return files


def test_restart(files):
    section("full restart")
    check(start_cluster(clean=False), "cluster restarts on existing data")
    c = Client()
    c.form("/login", {"username": "drive", "password": "pw"})
    check(c.download("/", "my notes.txt")[2] == b"hello world\n", "data with spaces in keys survives restart")
    c.form("/login", {"username": "ft", "password": "pw"})
    bad = [n for n, d in files.items() if c.download("/", n)[2] != d]
    check(not bad, "all failover files survive restart", bad)
    b = Client()
    b.form("/login", {"username": "ben", "password": "pw"})
    check(b.mail("inbox") and any(m["subject"] == "group" for m in b.mail("inbox")), "mail survives restart")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--keep", action="store_true", help="leave the cluster running")
    args = parser.parse_args()
    os.chdir(ROOT)

    section("start cluster")
    if not check(start_cluster(clean=True), "cluster starts"):
        sys.exit(1)
    try:
        test_accounts()
        test_drive()
        test_mail()
        test_balancer()
        files = test_failover()
        test_restart(files)
    finally:
        if not args.keep:
            subprocess.run(["bash", "kill_all.sh"], cwd=ROOT, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    print(f"\n{passed} passed, {len(failed)} failed")
    for name in failed:
        print(f"  FAIL  {name}")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
