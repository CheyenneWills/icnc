import socket, threading, ssl, http.server, socketserver, sys, os, functools
os.chdir(os.path.dirname(os.path.abspath(__file__)))
mail = []
class H(http.server.SimpleHTTPRequestHandler):
    def do_POST(self):
        n = int(self.headers.get('Content-Length', 0)); body = self.rfile.read(n)
        out = b"posted:" + body + b"\nagent:" + self.headers.get('User-Agent','').encode() + b"\nx:" + self.headers.get('X-Test','').encode() + b"\n"
        self.send_response(200); self.send_header('Content-Length', str(len(out))); self.end_headers(); self.wfile.write(out)
    def do_GET(self):
        if self.path == '/slow':     # (threadmsg.icn: a reply a second late)
            import time; time.sleep(1)
            out = b"slow reply\n"
            self.send_response(200); self.send_header('Content-Length', str(len(out))); self.end_headers(); self.wfile.write(out)
            return
        super().do_GET()
    def log_message(self, *a): pass
socketserver.ThreadingTCPServer.allow_reuse_address = True
def serve_http(port, tls):
    h = functools.partial(H, directory='www')
    s = socketserver.ThreadingTCPServer(('127.0.0.1', port), h)
    if tls:
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER); ctx.load_cert_chain('cert.pem', 'key.pem')
        s.socket = ctx.wrap_socket(s.socket, server_side=True)
    s.serve_forever()
def lines(c):
    f = c.makefile('rb')
    for l in f: yield l.decode().rstrip('\r\n')
def smtp(port):
    s = socket.socket(); s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1); s.bind(('127.0.0.1', port)); s.listen()
    while True:
        c, _ = s.accept(); c.sendall(b"220 hi\r\n"); it = lines(c); data = None
        for l in it:
            if data is not None:
                if l == '.': mail.append('\n'.join(data)); c.sendall(b"250 ok\r\n"); data = None
                else: data.append(l)
            elif l.startswith('DATA'): c.sendall(b"354 go\r\n"); data = []
            elif l.startswith('QUIT'): c.sendall(b"221 bye\r\n"); break
            else:
                if l.startswith('MAIL') or l.startswith('RCPT'): mail.append(l)
                c.sendall(b"250 ok\r\n")
        c.close()
        open('mail.out', 'w').write('\n'.join(mail) + '\n')
def pop(port):
    msgs = ["From: a\r\nSubject: one\r\n\r\nbody 1\r\n.dotted\r\n", "From: b\r\nSubject: two\r\n\r\nbody 2\r\n"]
    s = socket.socket(); s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1); s.bind(('127.0.0.1', port)); s.listen()
    while True:
        c, _ = s.accept(); c.sendall(b"+OK pop\r\n"); log = []
        for l in lines(c):
            log.append(l)
            if l.startswith('STAT'): c.sendall(("+OK %d 100\r\n" % len(msgs)).encode())
            elif l.startswith('RETR'):
                m = msgs[int(l.split()[1]) - 1].replace('\r\n.', '\r\n..')
                c.sendall(b"+OK\r\n" + m.encode() + b".\r\n")
            elif l.startswith('QUIT'): c.sendall(b"+OK bye\r\n"); break
            else: c.sendall(b"+OK\r\n")
        c.close()
        open('pop.out', 'w').write('\n'.join(log) + '\n')
for f, a in [(serve_http, (18080, False)), (serve_http, (18443, True)), (smtp, (18025,)), (pop, (18110,))]:
    threading.Thread(target=f, args=a, daemon=True).start()
threading.Event().wait()
