# Python asyncio HTTP/HTTPS benchmark server
import asyncio
import ssl
import sys

port = 8080
cert_path = ""
key_path = ""
args = sys.argv[1:]
i = 0
while i < len(args):
    if args[i] == "--port":
        port = int(args[i + 1]); i += 2
    elif args[i] == "--cert":
        cert_path = args[i + 1]; i += 2
    elif args[i] == "--key":
        key_path = args[i + 1]; i += 2
    else:
        i += 1

RESP_PLAIN = (
    b"HTTP/1.1 200 OK\r\n"
    b"Content-Type: text/plain; charset=utf-8\r\n"
    b"Content-Length: 13\r\n\r\nHello, World!"
)
RESP_JSON = (
    b"HTTP/1.1 200 OK\r\n"
    b"Content-Type: application/json\r\n"
    b"Content-Length: 27\r\n\r\n{\"message\":\"Hello, World!\"}"
)

async def handle(reader: asyncio.StreamReader, writer: asyncio.StreamWriter):
    buf = b""
    try:
        while True:
            chunk = await reader.read(8192)
            if not chunk:
                break
            buf += chunk
            out = bytearray()
            while True:
                idx = buf.find(b"\r\n\r\n")
                if idx < 0:
                    break
                line_end = buf.find(b"\r\n")
                parts = buf[:line_end].split(b" ")
                path = parts[1] if len(parts) >= 2 else b"/"
                buf = buf[idx + 4:]
                if path == b"/plaintext":
                    out.extend(RESP_PLAIN)
                elif path == b"/json":
                    out.extend(RESP_JSON)
                elif path.startswith(b"/users/"):
                    uid = path[7:]
                    body = b'{"id":"' + uid + b'","ok":true}'
                    out.extend(f"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: {len(body)}\r\n\r\n".encode() + body)
                else:
                    out.extend(b"HTTP/1.1 404 Not Found\r\nContent-Length: 9\r\n\r\nNot Found")
            if out:
                writer.write(out)
                await writer.drain()
    except Exception:
        pass
    finally:
        writer.close()

async def main():
    ctx = None
    if cert_path and key_path:
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.load_cert_chain(cert_path, key_path)
    srv = await asyncio.start_server(handle, "127.0.0.1", port, ssl=ctx)
    async with srv:
        await srv.serve_forever()

asyncio.run(main())
