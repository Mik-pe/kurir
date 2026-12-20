// Node.js http/https benchmark server (supports --workers via node:cluster)
import cluster from "node:cluster";
import fs from "node:fs";
import http from "node:http";
import https from "node:https";

const args = process.argv.slice(2);
let port = 8080;
let workers = 1;
let certPath = "";
let keyPath = "";
for (let i = 0; i < args.length; i++) {
  if (args[i] === "--port") port = parseInt(args[++i], 10);
  else if (args[i] === "--workers") workers = parseInt(args[++i], 10);
  else if (args[i] === "--cert") certPath = args[++i];
  else if (args[i] === "--key") keyPath = args[++i];
}

if (workers > 1 && cluster.isPrimary) {
  for (let i = 0; i < workers; i++) cluster.fork();
} else {
  const handler = (req, res) => {
    const url = req.url || "/";
    if (url === "/plaintext") {
      res.writeHead(200, { "Content-Type": "text/plain; charset=utf-8", "Content-Length": 13 });
      res.end("Hello, World!");
      return;
    }
    if (url === "/json") {
      const body = '{"message":"Hello, World!"}';
      res.writeHead(200, { "Content-Type": "application/json", "Content-Length": body.length });
      res.end(body);
      return;
    }
    if (url.startsWith("/users/")) {
      const id = url.slice(7);
      const body = `{"id":"${id}","ok":true}`;
      res.writeHead(200, { "Content-Type": "application/json", "Content-Length": Buffer.byteLength(body) });
      res.end(body);
      return;
    }
    res.writeHead(404, { "Content-Length": 9 });
    res.end("Not Found");
  };

  if (certPath && keyPath) {
    const srv = https.createServer({ cert: fs.readFileSync(certPath), key: fs.readFileSync(keyPath) }, handler);
    srv.listen(port, "127.0.0.1");
  } else {
    const srv = http.createServer(handler);
    srv.listen(port, "127.0.0.1");
  }
}
