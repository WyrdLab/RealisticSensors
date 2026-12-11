"""A stand-in for powershell.exe running rs_client's relay_windows.ps1, for tests with no Windows.

Called as ``fake_windows_relay.py -NoProfile -NonInteractive -EncodedCommand <base64 UTF-16LE script>``, as
rs_client.relay calls powershell.exe. It reads the port from the script's first line (``$Port = N``, which
relay.py prepends), then speaks the same line protocol the PowerShell script does, posting to 127.0.0.1:N/rpc.
$FAKE_RELAY_PID, when set, names a file it writes its PID to; $FAKE_RELAY_EXIT_AFTER, when set, makes it exit
after that many requests (the Windows half dying mid-run).
"""
import base64
import http.client
import os
import sys

script = base64.b64decode(sys.argv[sys.argv.index("-EncodedCommand") + 1]).decode("utf-16-le")
port = int(script.split("\n", 1)[0].split("=", 1)[1])
if os.environ.get("FAKE_RELAY_PID"):
    with open(os.environ["FAKE_RELAY_PID"], "w") as f:
        f.write(str(os.getpid()))
exit_after = int(os.environ.get("FAKE_RELAY_EXIT_AFTER") or 0)
served = 0
for line in sys.stdin.buffer:
    if exit_after and served >= exit_after:
        sys.exit(0)
    served += 1
    head_b64, body_b64 = line.rstrip(b"\r\n").split(b"\t", 1)
    headers = {}
    for h in base64.b64decode(head_b64).decode().split("\n"):
        if ":" in h:
            name, value = h.split(":", 1)
            headers[name.strip()] = value.strip()
    try:
        conn = http.client.HTTPConnection("127.0.0.1", port, timeout=30)
        conn.request("POST", "/rpc", body=base64.b64decode(body_b64), headers=headers)
        resp = conn.getresponse()
        payload = resp.read()
        ctype = resp.getheader("Content-Type") or ""
        out = b"%d\t%s\t%s" % (resp.status, base64.b64encode(ctype.encode()), base64.b64encode(payload))
        conn.close()
    except OSError as e:
        out = b"0\t\t" + base64.b64encode(repr(e).encode())
    sys.stdout.buffer.write(out + b"\r\n")   # CRLF, as PowerShell writes
    sys.stdout.buffer.flush()
