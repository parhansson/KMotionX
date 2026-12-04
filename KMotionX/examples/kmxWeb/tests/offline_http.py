"""Run against the built backend with an isolated HOME; no hardware access."""
import http.client
import json
import os
from pathlib import Path
import select
import shutil
import socket
import subprocess
import tempfile
import time

repo = Path(__file__).resolve().parents[4]
with tempfile.TemporaryDirectory(prefix="kmx-http-", dir=os.environ.get("TMPDIR")) as tmp:
    home = Path(tmp)
    machine = home / "laser machine"
    shutil.copytree(repo / "KMotionX/default-machine", machine)
    (machine / "settings/fonts").mkdir(parents=True)
    (machine / "settings/textures").mkdir()
    (machine / "gcode").mkdir()
    (machine / "settings/machine.json").write_text(json.dumps({
        "name": "preview", "axes": [{"name": axis} for axis in "XYZABC"],
        "tplanner": {}, "actions": [], "userActions": [],
        "specialActions": [], "extendedActions": []
    }))
    (machine / "settings/importcnf.json").write_text('{"svg": {}}')
    (machine / "settings/fonts/font.ttf").write_bytes(b"font fixture")
    (machine / "settings/textures/texture.png").write_bytes(b"texture fixture")
    (machine / "gcode/zeta.ngc").write_text("M2\n")
    (machine / "gcode/Beta.ngc").write_text("M2\n")
    (machine / "gcode/alpha.ngc").write_text("M2\n")
    (machine / "gcode/example.ngc").write_text("M2\n")
    (machine / "gcode/subB").mkdir()
    (machine / "gcode/subA").mkdir()
    (machine / "escape").symlink_to(home, target_is_directory=True)
    (home / ".kmxrc").write_text(f"machineDataPath={machine}\n")
    webroot = home / "web assets"
    webroot.mkdir()
    (webroot / "index.html").write_text("<html>frontend fixture</html>")
    (webroot / "app.js").write_text("// static asset")
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    env = dict(os.environ, HOME=str(home), KMX_WEB_OFFLINE="1")
    process = subprocess.Popen([
        str(repo / "bin/kmxWeb"), "-document_root", str(webroot),
        "-listening_port", f"127.0.0.1:{port}"
    ], cwd=home, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    try:
        # Wait for the explicit startup line, not for hardware or arbitrary sleeps.
        log = b""
        deadline = time.monotonic() + 15
        while b" serving [" not in log:
            remaining = deadline - time.monotonic()
            assert remaining > 0, log.decode(errors="replace")
            readable, _, _ = select.select([process.stdout], [], [], remaining)
            assert readable, log.decode(errors="replace")
            chunk = os.read(process.stdout.fileno(), 65536)
            assert chunk, log.decode(errors="replace")
            log += chunk
        assert b"Launching KMotionServer" not in log, log.decode(errors="replace")

        def request(path, body=None, headers=None, method=None):
            connection = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
            req_method = method or ("GET" if body is None else "POST")
            connection.request(req_method, path, body, headers or {})
            response = connection.getresponse()
            resp_headers = {k.lower(): v for k, v in response.getheaders()}
            result = response.status, response.read(), resp_headers
            connection.close()
            return result

        def api(name, value, headers=None):
            req_headers = {"Content-Type": "application/json"}
            if headers:
                req_headers.update(headers)
            return request("/api/kmx/" + name, json.dumps({"params": value}), req_headers)

        for route in ["/", "/gcode", "/settings"]:
            status, content, _ = request(route)
            assert status == 200 and b"frontend fixture" in content, (route, status, content)
        assert request("/app.js")[:2] == (200, b"// static asset")
        assert request("/settings/fonts/font.ttf")[:2] == (200, b"font fixture")
        assert request("/settings/textures/texture.png")[:2] == (200, b"texture fixture")
        assert request("/settings/machine.json")[0] == 404

        # Capabilities (GET and POST) work in offline mode
        status, content, _ = request("/api/kmx/capabilities")
        assert status == 200, (status, content)
        caps = json.loads(content)
        assert caps["apiVersion"] == 1 and caps["offline"] is True and caps["maxAxes"] == 8, caps
        assert caps["features"]["deadmanJog"] is True and caps["features"]["mdi"] is True, caps
        assert caps["features"]["fixtures"] is True and caps["features"]["capabilities"] is True, caps
        status, content, _ = api("onGetCapabilities", None)
        assert status == 200 and json.loads(content) == caps, (status, content)

        # Default CORS (unset KMX_ALLOWED_ORIGINS): deny cross-origin, allow same-origin
        status, _, hdrs = request("/api/kmx/capabilities", method="OPTIONS",
                                  headers={"Origin": "https://evil.example"})
        assert status == 403 and "access-control-allow-origin" not in hdrs, (status, hdrs)
        status, _, hdrs = request("/api/kmx/capabilities",
                                  headers={"Origin": "https://evil.example"})
        assert status == 200 and "access-control-allow-origin" not in hdrs, (status, hdrs)
        same_origin = f"http://127.0.0.1:{port}"
        status, _, hdrs = request("/api/kmx/capabilities", method="OPTIONS",
                                  headers={"Origin": same_origin})
        assert status == 204 and hdrs.get("access-control-allow-origin") == same_origin, (status, hdrs)

        status, content, _ = api("openFile", "settings/importcnf.json")
        assert status == 200 and json.loads(content) == {"svg": {}}, (status, content)
        status, content, _ = api("listDir", "gcode")
        assert status == 200 and b"example.ngc" in content, (status, content)
        listed_names = [entry["name"] for entry in json.loads(content)["files"]]
        assert listed_names == ["subA", "subB", "alpha.ngc", "Beta.ngc", "example.ngc", "zeta.ngc"], listed_names
        for path in ["../.kmxrc", str(home / ".kmxrc"), "escape/.kmxrc"]:
            assert api("openFile", path)[0] == 403, path
        assert api("setMachineFile", "other.json")[0] == 409
        assert api("onCycleStart", None)[0] == 403
        assert api("onMdi", "G0 X1")[0] == 403
        assert api("onSetFixture", 1)[0] == 403
        assert api("onSetOrigin", [1, 0, 0, 0, 0, 0, 0])[0] == 403
        assert api("setGcodeFile", "gcode/example.ngc")[0] == 200

        def upload(filename, content="M2\n"):
            body = (f'--fixture\r\nContent-Disposition: form-data; name="file"; '
                    f'filename="{filename}"\r\nContent-Type: text/plain\r\n\r\n'
                    f'{content}\r\n--fixture--\r\n')
            return request("/upload", body, {
                "Content-Type": "multipart/form-data; boundary=fixture"
            })

        status, content, _ = upload("gcode/new file.ngc")
        assert status == 200, (status, content)
        assert (machine / "gcode/new file.ngc").read_text() == "M2\n"
        assert upload("../escape.ngc")[0] == 403
        assert not (home / "escape.ngc").exists()
        assert upload("settings/importcnf.json", '{"svg":{"dpi":96}}')[0] == 200
        assert json.loads((machine / "settings/importcnf.json").read_text()) == {"svg": {"dpi": 96}}
        ws = socket.create_connection(("127.0.0.1", port), timeout=5)
        try:
            ws.sendall((
                f"GET /ws HTTP/1.1\r\nHost: localhost:{port}\r\n"
                "Upgrade: websocket\r\nConnection: Upgrade\r\n"
                "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
                "Sec-WebSocket-Version: 13\r\n\r\n"
            ).encode())
            assert b"101" in ws.recv(4096)
        finally:
            ws.close()
        print("Offline HTTP tests passed: independent roots, resources, files, upload, capabilities, CORS, isolation")
    finally:
        process.terminate()
        try:
            tail, _ = process.communicate(timeout=5)
            assert b"Launching KMotionServer" not in log + tail
        except subprocess.TimeoutExpired:
            process.kill()
            process.communicate()

    # Second run with configured KMX_ALLOWED_ORIGINS and KMX_JOG_TIMEOUT_MS
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port2 = sock.getsockname()[1]
    env2 = dict(env,
                KMX_ALLOWED_ORIGINS="https://app.example.com, http://localhost:5173",
                KMX_JOG_TIMEOUT_MS="350")
    process2 = subprocess.Popen([
        str(repo / "bin/kmxWeb"), "-document_root", str(webroot),
        "-listening_port", f"127.0.0.1:{port2}"
    ], cwd=home, env=env2, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    try:
        log2 = b""
        deadline = time.monotonic() + 15
        while b" serving [" not in log2:
            remaining = deadline - time.monotonic()
            assert remaining > 0, log2.decode(errors="replace")
            readable, _, _ = select.select([process2.stdout], [], [], remaining)
            assert readable, log2.decode(errors="replace")
            chunk = os.read(process2.stdout.fileno(), 65536)
            assert chunk, log2.decode(errors="replace")
            log2 += chunk

        def req2(path, method="GET", headers=None):
            c = http.client.HTTPConnection("127.0.0.1", port2, timeout=5)
            c.request(method, path, None, headers or {})
            r = c.getresponse()
            res = r.status, r.read(), {k.lower(): v for k, v in r.getheaders()}
            c.close()
            return res

        st, body, hdrs = req2("/api/kmx/capabilities", headers={"Origin": "https://app.example.com"})
        assert st == 200 and json.loads(body)["jogHeartbeatMs"] == 350, (st, body)
        assert hdrs.get("access-control-allow-origin") == "https://app.example.com", hdrs
        assert hdrs.get("vary") == "Origin", hdrs

        st, _, hdrs = req2("/api/kmx/capabilities", method="OPTIONS", headers={"Origin": "http://localhost:5173"})
        assert st == 204 and hdrs.get("access-control-allow-origin") == "http://localhost:5173", (st, hdrs)

        st, _, hdrs = req2("/api/kmx/capabilities", method="OPTIONS", headers={"Origin": "https://other.example"})
        assert st == 403 and "access-control-allow-origin" not in hdrs, (st, hdrs)
        print("Configured CORS & jogHeartbeatMs tests passed")
    finally:
        process2.terminate()
        try:
            process2.communicate(timeout=5)
        except subprocess.TimeoutExpired:
            process2.kill()
            process2.communicate()
