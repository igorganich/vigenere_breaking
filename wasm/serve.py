#!/usr/bin/env python3
"""Serve the WebAssembly proof of concept (the repository root) to try it in a browser.
make serve runs it in Docker with everything built; make serve-dev runs it on this checkout.

  python3 wasm/serve.py              this computer only: http://localhost:8765/wasm/web/
  python3 wasm/serve.py --lan auto   also phones and computers on the same network, over HTTPS
                                     on port 8443 with a self-signed certificate (the browser
                                     warns once); --lan IP names this computer's address

Why HTTPS on the network: browsers give a page their full features only on a secure origin
(HTTPS, or localhost). Without it the page cannot tell how much memory the device has (so it
suggests fewer workers and a smaller GPT-2 model) and cannot keep the GPT-2 model between
visits (it is downloaded again every time).

The certificate is made with openssl on first use, for this computer's address, and kept in
wasm/.cert/ (not in git). Stop the server with Ctrl+C.
"""
import argparse, functools, http.server, os, socket, ssl, subprocess, sys, threading

sys.stdout.reconfigure(line_buffering=True)

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CERT_DIR = os.path.join(ROOT, "wasm", ".cert")


def lan_address():
    """This computer's address on the local network (no packet is sent)."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("192.0.2.1", 9))          # TEST-NET: only picks the outgoing interface
        return s.getsockname()[0]
    except OSError:
        return "127.0.0.1"
    finally:
        s.close()


def certificate(ip):
    """A self-signed certificate for `ip` (and localhost), made once per address."""
    os.makedirs(CERT_DIR, exist_ok=True)
    cert, key = os.path.join(CERT_DIR, f"{ip}.pem"), os.path.join(CERT_DIR, f"{ip}.key")
    if not (os.path.exists(cert) and os.path.exists(key)):
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "365",
                        "-keyout", key, "-out", cert, "-subj", f"/CN={ip}",
                        "-addext", f"subjectAltName=IP:{ip},IP:127.0.0.1,DNS:localhost"],
                       check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return cert, key


def check_build():
    missing = [f for f in ("wasm/web/vigenere.wasm", "wasm/web/gpt2.wasm") if not os.path.exists(os.path.join(ROOT, f))]
    if missing:
        print("Not built yet: " + ", ".join(missing) + " (make wasm)",
              file=sys.stderr)
    models = [d for d in ("gpt2", "gpt2-de", "gpt2-uk") if os.path.exists(os.path.join(ROOT, "models", d, "web", "gpt2-16bit.bin"))]
    print("GPT-2 models: " + (", ".join(models) if models else
          "none (optional: make gpt2-models)"))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", type=int, default=8765, help="HTTP port (default 8765)")
    ap.add_argument("--bind", default="127.0.0.1",
                    help="HTTP address to listen on (default 127.0.0.1; 0.0.0.0 in Docker)")
    ap.add_argument("--lan", metavar="IP", help="also serve over HTTPS to the local network, for this "
                    "computer's address IP (auto: found from the network interface)")
    ap.add_argument("--https-port", type=int, default=8443, help="HTTPS port (default 8443)")
    args = ap.parse_args()

    check_build()
    class Quiet(http.server.SimpleHTTPRequestHandler):
        def log_message(self, *a):                  # one line per file is too much
            pass
    handler = functools.partial(Quiet, directory=ROOT)
    servers = [http.server.ThreadingHTTPServer((args.bind, args.port), handler)]
    pages = [("In a browser on this computer:", f"http://localhost:{args.port}/wasm/web")]
    if args.lan:
        ip = lan_address() if args.lan == "auto" else args.lan
        https = http.server.ThreadingHTTPServer(("0.0.0.0", args.https_port), handler)
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.load_cert_chain(*certificate(ip))
        https.socket = ctx.wrap_socket(https.socket, server_side=True)
        servers.append(https)
        pages.append(("On a phone or another computer on this network (accept the certificate "
                      "warning once: \"Advanced\", then \"Proceed\"):", f"https://{ip}:{args.https_port}/wasm/web"))
    for title, base in pages:
        print(title)
        print(f"  {base}/index.html     test page: any ciphertext, English, German, Ukrainian")
        print(f"  {base}/stress.html    stress test: the hardest case, with a report to send back")
    print("Ctrl+C stops the server.")
    for s in servers[1:]:
        threading.Thread(target=s.serve_forever, daemon=True).start()
    try:
        servers[0].serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
