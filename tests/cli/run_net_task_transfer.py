"""Exercise Net task transfers against the shipped standard library."""

import argparse
import os
import socketserver
import threading
from pathlib import Path
import subprocess
import sys


class DatagramReply(socketserver.BaseRequestHandler):
    def handle(self):
        marker, sock = self.request
        if marker == bytes([73]):
            sock.sendto(bytes([74]), self.client_address)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--compiler", required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    source = args.root.resolve()
    fixtures = Path(__file__).resolve().parents[1] / "fixtures/lir_cli/net_task_transfer"
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    with socketserver.UDPServer(("127.0.0.1", 0), DatagramReply) as peer:
        environment = dict(os.environ, XRAY_TEST_NET_UDP_PORT=str(peer.server_address[1]))
        worker = threading.Thread(target=peer.serve_forever)
        worker.start()
        try:
            result = subprocess.run([
                sys.executable, "-X", "utf8", str(source / "tests/cli/run_lir_invoke_try_assert.py"),
                "--binary", str(args.binary.resolve()), "--root", str(source),
                "--compiler", args.compiler, "--fixtures", str(fixtures), "--output", str(output),
            ], env=environment)
        finally:
            peer.shutdown()
            worker.join()
    return result.returncode


if __name__ == "__main__":
    raise SystemExit(main())
