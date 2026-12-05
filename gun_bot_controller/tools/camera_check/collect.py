import http.server, json, sys
class H(http.server.SimpleHTTPRequestHandler):
    def do_POST(self):
        b=self.rfile.read(int(self.headers.get('Content-Length',0))).decode()
        open('result.json','w').write(b); self.send_response(200); self.end_headers()
    def log_message(self,*a): pass
http.server.ThreadingHTTPServer(('127.0.0.1',18099),H).serve_forever()
