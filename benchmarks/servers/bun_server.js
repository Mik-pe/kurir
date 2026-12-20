// Bun.serve() benchmark server (HTTP & HTTPS)
const args = process.argv.slice(2);
let port = 8080;
let certPath = "";
let keyPath = "";
for (let i = 0; i < args.length; i++) {
  if (args[i] === "--port") port = parseInt(args[++i], 10);
  else if (args[i] === "--cert") certPath = args[++i];
  else if (args[i] === "--key") keyPath = args[++i];
}

const opts = {
  hostname: "127.0.0.1",
  port,
  fetch(req) {
    const url = req.url;
    // Fast path slice after host
    const pathStart = url.indexOf("/", 8);
    const path = pathStart >= 0 ? url.slice(pathStart) : "/";
    if (path === "/plaintext") {
      return new Response("Hello, World!", {
        headers: { "Content-Type": "text/plain; charset=utf-8" },
      });
    }
    if (path === "/json") {
      return new Response('{"message":"Hello, World!"}', {
        headers: { "Content-Type": "application/json" },
      });
    }
    if (path.startsWith("/users/")) {
      const id = path.slice(7);
      return new Response(`{"id":"${id}","ok":true}`, {
        headers: { "Content-Type": "application/json" },
      });
    }
    return new Response("Not Found", { status: 404 });
  },
};

if (certPath && keyPath) {
  opts.tls = {
    cert: Bun.file(certPath),
    key: Bun.file(keyPath),
  };
}

Bun.serve(opts);
