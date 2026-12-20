import socket, json, sys
s = socket.create_connection(("127.0.0.1", 4444)); s.settimeout(3)
def send(cmd, params="", tok="t"):
    b = json.dumps({"command": cmd, "params": params, "token": tok}).encode()
    s.sendall(str(len(b)).encode() + b":" + b + b",")
buf = b""
def recv():
    global buf
    while True:
        if b":" in buf:
            n, rest = buf.split(b":", 1); n = int(n)
            if len(rest) >= n + 1:
                msg, buf = rest[:n], rest[n+1:]; return json.loads(msg)
        buf += s.recv(65536)
for c in sys.argv[1:]:
    cmd, _, p = c.partition(" ")
    send(cmd, p, cmd); print(json.dumps(recv(), ensure_ascii=False))
