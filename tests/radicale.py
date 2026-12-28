"""Run with python3 tests/radicale.py /path/to/test-dav-pim."""

import base64
from contextlib import ExitStack, contextmanager
import http.client
import os
from pathlib import Path
import select
import socket
import subprocess
import sys
import tempfile
import time


def request(port, method, path, body="", mime="application/xml"):
    connection = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
    try:
        connection.request(method, "/lab/" + path, body, {
            "Content-Type": mime,
            "Authorization": "Basic " + base64.b64encode(b"lab:example").decode(),
        })
        response = connection.getresponse()
        data = response.read()
        if response.status not in (200, 201, 207):
            raise RuntimeError((method, path, response.status, data))
        return data
    finally:
        connection.close()


def seed(port):
    request(port, "PROPFIND", "")
    for path, tag in [("people/", '<addressbook xmlns="urn:ietf:params:xml:ns:carddav"/>'),
                      ("notes/", '<calendar xmlns="urn:ietf:params:xml:ns:caldav"/>')]:
        request(port, "MKCOL", path, '<mkcol xmlns="DAV:"><set><prop><resourcetype>'
                '<collection/>' + tag + '</resourcetype></prop></set></mkcol>')
    request(port, "PUT", "people/test.vcf",
            "BEGIN:VCARD\r\nVERSION:3.0\r\nUID:contact\r\nFN:Lab One\r\nN:One;Lab;;;\r\n"
            "NOTE:From desktop\r\nEND:VCARD\r\n", "text/vcard")
    request(port, "PUT", "notes/test.ics",
            "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Frondly//Lab//EN\r\nBEGIN:VJOURNAL\r\n"
            "UID:journal\r\nDTSTAMP:20261228T120000Z\r\nSUMMARY:From desktop\r\n"
            "DESCRIPTION:From desktop\r\nEND:VJOURNAL\r\nEND:VCALENDAR\r\n", "text/calendar")


@contextmanager
def running(root, config, port):
    with subprocess.Popen(["/usr/bin/radicale", "-C", str(config)], cwd=root,
                          env={"PATH": os.defpath, "HOME": root}) as server:
        try:
            for _ in range(100):
                if server.poll() is not None:
                    raise RuntimeError("Radicale exited")
                try:
                    with socket.create_connection(("127.0.0.1", port), timeout=1):
                        break
                except ConnectionRefusedError:
                    time.sleep(0.05)
            else:
                raise TimeoutError("Radicale did not start")
            yield
        finally:
            server.terminate()
            try:
                server.wait(5)
            except subprocess.TimeoutExpired:
                server.kill()


def advance(client, phase):
    if not select.select([client.stdout], [], [], 40)[0] or client.stdout.readline().strip() != phase:
        raise RuntimeError("Expected client phase " + phase)


def resume(client):
    client.stdin.write("\n")
    client.stdin.flush()


def main(binary):
    with tempfile.TemporaryDirectory() as root:
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]
        config = Path(root, "config")
        Path(root, "users").write_text("lab:example\n")
        config.write_text(f"""[server]
hosts = 127.0.0.1:{port}
[auth]
type = htpasswd
htpasswd_filename = {root}/users
htpasswd_encryption = plain
[rights]
type = owner_only
[storage]
filesystem_folder = {root}/data
[logging]
level = warning
""")
        normal = config.read_text()
        book = Path(root, "data/collection-root/lab/people")
        hidden = Path(root, "hidden")
        with ExitStack() as stack:
            with running(root, config, port):
                seed(port)
                client = stack.enter_context(subprocess.Popen(
                    [binary, "--radicale", str(port)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True))
                stack.callback(client.kill)
                advance(client, "offline")
                for path, key in [("people/test.vcf", b"NOTE"), ("notes/test.ics", b"DESCRIPTION")]:
                    if key + b":From Frondly" not in request(port, "GET", path):
                        raise RuntimeError("Missing change in " + path)
            resume(client)
            advance(client, "denied")
            Path(root, "rights").write_text("[deny]\nuser = .*\ncollection = .*\npermissions = \n")
            config.write_text(normal.replace("type = owner_only", f"type = from_file\nfile = {root}/rights"))
            with running(root, config, port):
                resume(client)
                advance(client, "missing")
            config.write_text(normal)
            book.rename(hidden)
            with running(root, config, port):
                resume(client)
                advance(client, "restored")
            hidden.rename(book)
            with running(root, config, port):
                resume(client)
                if client.wait(40) or b"NOTE:Pending" not in request(port, "GET", "people/test.vcf"):
                    raise RuntimeError("Pending edit failed after restart")


if __name__ == "__main__":
    main(sys.argv[1])
