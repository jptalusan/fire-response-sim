"""Minimal OSRM stand-in for cli_exit_codes.sh: answers every /route request with one Ok route.

Listens on 127.0.0.1 on a free port and writes the port number to the file given as argv[1].
"""

import http.server
import json
import sys

ROUTE = {"code": "Ok", "routes": [{"duration": 1.0, "distance": 1.0, "geometry": {"coordinates": []}}],
         "waypoints": []}


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        if not self.path.startswith("/route/"):
            self.send_error(404, "stub only answers /route/")
            return
        body = json.dumps(ROUTE).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass


server = http.server.HTTPServer(("127.0.0.1", 0), Handler)
with open(sys.argv[1], "w") as f:
    f.write(str(server.server_address[1]))
server.serve_forever()
