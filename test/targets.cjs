// What the board checks in the tests, on this machine. QEMU sees it as 10.0.2.2.
const { execFileSync } = require("node:child_process");
const dgram = require("node:dgram");
const fs = require("node:fs");
const http = require("node:http");
const https = require("node:https");
const net = require("node:net");

const PORTS = { http: 4081, https: 4082, tcp: 4083, dns: 4084, other: 4085, closed: 4086 };

const requests = [];

async function answer(req, res) {
  let body = "";
  for await (const chunk of req) body += chunk;
  requests.push({ method: req.method, url: req.url, headers: req.headers, body, port: req.socket.localPort });
  const [, status, location] = req.url.match(/^\/(\d{3})(?:\/(.*))?$/) ?? [];
  if (status) return res.writeHead(Number(status), location && { "X-Padding": "x".repeat(3000), Location: decodeURIComponent(location) }).end();
  if (req.url === "/slow") return;
  if (req.url === "/cut") return res.writeHead(200, { "Content-Length": 100 }).write("abc", () => res.destroy());
  if (req.url === "/large") {
    // In chunks, with the text to find across two of them.
    res.write("x".repeat(100_000) + "all sys");
    return setTimeout(() => res.end("tems go" + "y".repeat(100_000)), 50);
  }
  res.end("hello");
}

// Knows acme.com, and answers over TCP when the name starts with "long".
function dnsAnswer(query, tcp) {
  let end = 12;
  const labels = [];
  while (query[end]) {
    labels.push(query.toString("latin1", end + 1, end + 1 + query[end]));
    end += query[end] + 1;
  }
  const name = labels.join(".");
  const type = query.readUInt16BE(end + 1);
  const record = (type, data) => Buffer.concat([Buffer.from([0xc0, 12, 0, type, 0, 1, 0, 0, 0, 60, data.length >> 8, data.length & 255]), data]);
  const records = [];
  if (type === 1) records.push(record(1, Buffer.from([192, 0, 2, 1])), record(1, Buffer.from([192, 0, 2, 2])));
  if (type === 16) records.push(record(16, Buffer.concat(Array(9).fill(Buffer.concat([Buffer.from([200]), Buffer.alloc(200, "t")])))));
  const truncated = name.startsWith("long") && !tcp;
  const known = name.endsWith("acme.com");
  const header = Buffer.from([query[0], query[1], truncated ? 0x83 : 0x81, known ? 0x80 : 0x83, 0, 1, 0, truncated || !known ? 0 : records.length, 0, 0, 0, 0]);
  return Buffer.concat([header, query.subarray(12, end + 5), ...(truncated || !known ? [] : records)]);
}

const servers = [];
let connections = 0; // open ones, to the TCP port

function start() {
  execFileSync("openssl", ["req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256", "-nodes", "-days", "2",
    "-subj", "/CN=acme.com", "-addext", "subjectAltName=IP:10.0.2.2", "-keyout", "build-qemu/target.key", "-out", "build-qemu/target.crt"], { stdio: "ignore" });
  const tls = { key: fs.readFileSync("build-qemu/target.key"), cert: fs.readFileSync("build-qemu/target.crt") };
  servers.push(http.createServer(answer).listen(PORTS.http), http.createServer(answer).listen(PORTS.other));
  servers.push(https.createServer(tls, answer).listen(PORTS.https));
  servers.push(net.createServer(socket => {
    connections++;
    socket.on("close", () => connections--);
    socket.on("error", () => {});
    socket.on("data", data => {
      const text = data.toString("latin1");
      if (text === "PING\r\n") socket.write("+PO", () => setTimeout(() => socket.write(Buffer.from("NG\r\n\xff", "latin1")), 50));
      if (text === "QUIT\r\n") socket.end("bye");
    });
  }).listen(PORTS.tcp));
  servers.push(net.createServer(socket => {
    socket.on("error", () => {});
    socket.on("data", data => {
      const reply = dnsAnswer(data.subarray(2), true);
      socket.write(Buffer.concat([Buffer.from([reply.length >> 8, reply.length & 255]), reply]));
    });
  }).listen(PORTS.dns));
  const udp = dgram.createSocket("udp4");
  udp.on("message", (query, from) => udp.send(dnsAnswer(query, false), from.port, from.address));
  udp.bind(PORTS.dns);
  servers.push(udp);
}

function stop() {
  for (const server of servers) {
    server.close();
    server.closeAllConnections?.();
  }
}

module.exports = { PORTS, requests, start, stop, connections: () => connections };
