// Drives the setup page of the firmware running in QEMU (see run.sh). The radio is faked by
// main/wifi_fake.c, the rest is the real firmware.
const assert = require("node:assert/strict");
const { execFileSync, spawnSync } = require("node:child_process");
const crypto = require("node:crypto");
const fs = require("node:fs");
const http = require("node:http");
const { test, before, after } = require("node:test");
const { chromium } = require("playwright");
const targets = require("./targets.cjs");

const BOARD = "http://127.0.0.1:8071";
const SERVER = "http://10.0.2.2:4071"; // this machine, seen from QEMU
const PASSWORD = 'p@ss +&=%"é';
const CAFE = 'Café "<b>&amp;\\';
const SHOTS = process.env.SCREENSHOTS;
const AGENT_UID = "11111111-2222-4333-8444-555555555555";

const SITE = "build-qemu/site";

let browser, page, server;

// The site of the updates. `down` hides it from the board, `downNext` does it after the next
// download, `corrupt` damages the files.
const site = { down: true, downNext: false, corrupt: false, looks: [], downloads: 0 };

// Stand-in for usage.solidping.io.
const reports = [];

async function takeReport(req, res) {
  let body = "";
  for await (const chunk of req) body += chunk;
  reports.push(JSON.parse(body));
  res.writeHead(204).end();
}

function sendUpdate(req, res) {
  const file = SITE + req.url;
  if (file.endsWith(".json")) site.looks.push(req.url);
  if (site.down || !fs.existsSync(file)) return res.writeHead(404).end();
  const content = fs.readFileSync(file);
  if (file.endsWith(".bin")) {
    site.downloads++;
    site.down = site.downNext;
    if (site.corrupt) content[content.length >> 1] ^= 1;
  }
  res.end(content);
}

// Stand-in for SolidPing's side of the enrollment (server/internal/handlers/agentws/device.go).
const solidping = { agent: "pending", token: "", tokens: [], publicKey: "", badSignatures: 0, badClocks: 0, sockets: [], pongs: 0, firstMessages: [], jobs: [], results: [] };

function signed(req, body, key = solidping.publicKey) {
  const { "x-sp-timestamp": timestamp, "x-sp-nonce": nonce, "x-sp-signature": signature } = req.headers;
  if (Math.abs(Date.now() - Date.parse(timestamp)) > 300_000) return !++solidping.badClocks;
  const hash = crypto.createHash("sha256").update(body).digest("hex");
  const jwk = { kty: "OKP", crv: "Ed25519", x: Buffer.from(key, "base64").toString("base64url") };
  const valid = crypto.verify(null, Buffer.from(`v2|${req.method}|${req.url}|${timestamp}|${nonce}|${hash}`),
    crypto.createPublicKey({ key: jwk, format: "jwk" }), Buffer.from(signature, "base64"));
  return valid || !++solidping.badSignatures;
}

async function enroll(req, res) {
  let body = "";
  for await (const chunk of req) body += chunk;
  const { ed25519PublicKey, name, enrollmentToken, ...description } = JSON.parse(body);
  if (!signed(req, body, ed25519PublicKey)) return res.writeHead(401).end("{}");
  if (!description.software || !description.checkTypes || !description.capabilities) return res.writeHead(400).end("{}");
  Object.assign(solidping, { publicKey: ed25519PublicKey, description });
  if (enrollmentToken) solidping.tokens.push(enrollmentToken);
  if (enrollmentToken && enrollmentToken === solidping.token) Object.assign(solidping, { agent: "approved", token: "" });
  const status = { pending: 202, approved: 200, revoked: 403 }[solidping.agent];
  res.writeHead(status, { "Content-Type": "application/json" });
  res.end(JSON.stringify({ status: solidping.agent, ...(status === 200 && { agentUid: AGENT_UID }) }));
}

function deviceCode(publicKey) {
  const bits = BigInt("0x" + crypto.createHash("sha256").update(publicKey).digest("hex").slice(0, 15));
  return Array.from({ length: 12 }, (_, i) => "0123456789ABCDEFGHJKMNPQRSTVWXYZ"[Number(bits >> BigInt(55 - 5 * i) & 31n)])
    .join("").match(/.{4}/g).join("-");
}

// One complete frame of a client, always masked.
function nextFrame(data) {
  if (data.length < 2) return null;
  const long = (data[1] & 127) === 126;
  const start = long ? 4 : 2;
  if (data.length < start + 4) return null;
  const length = long ? data.readUInt16BE(2) : data[1] & 127;
  const size = start + 4 + length;
  if (data.length < size) return null;
  const mask = data.subarray(start, start + 4);
  return { opcode: data[0] & 15, size, payload: Buffer.from(data.subarray(start + 4, size)).map((b, i) => b ^ mask[i % 4]) };
}

function openSocket(req, socket) {
  socket.on("error", () => {});
  if (solidping.agent !== "approved" || req.url !== "/api/v1/agent/ws" || req.headers["x-sp-agent-uid"] !== AGENT_UID || !signed(req, "")) {
    return socket.end("HTTP/1.1 401 Unauthorized\r\nContent-Length: 0\r\n\r\n");
  }
  const accept = crypto.createHash("sha1").update(req.headers["sec-websocket-key"] + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").digest("base64");
  socket.write(`HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ${accept}\r\n\r\n`);
  // A message longer than the board's buffer, then a ping.
  const text = Buffer.from(JSON.stringify({ type: "hello", padding: "x".repeat(3000) }));
  socket.write(Buffer.concat([Buffer.from([0x81, 126, text.length >> 8, text.length & 255]), text, Buffer.from([0x89, 2, 0x68, 0x69])]));
  let received = Buffer.alloc(0);
  socket.on("data", data => {
    received = Buffer.concat([received, data]);
    for (let frame; (frame = nextFrame(received)); received = received.subarray(frame.size)) {
      if (frame.opcode === 0xa) solidping.pongs++;
      else if (!socket.described) socket.described = solidping.firstMessages.push(JSON.parse(frame.payload));
      else if (frame.opcode === 1) answerMessage(socket, JSON.parse(frame.payload));
      else if (frame.opcode === 2) takeRelayed(frame.payload);
    }
  });
  solidping.sockets.push(socket);
}

// Hands out checks and takes their results, as SolidPing does.
function answerMessage(socket, message) {
  if (message.type === "claim") {
    socket.claims = (socket.claims ?? 0) + 1;
    sendMessage(socket, { type: "jobs", id: message.id, jobs: solidping.jobs.splice(0, message.maxJobs), retryInMs: 60_000 });
  } else if (message.type === "result") {
    solidping.results.push(message);
    sendMessage(socket, { type: "ack", id: message.id });
  } else {
    assert.fail(`unexpected message ${JSON.stringify(message)}`);
  }
}

// In two frames, as a long message can come.
function sendMessage(socket, message) {
  const text = Buffer.from(JSON.stringify(message));
  const frame = (first, data) => Buffer.concat([Buffer.from([first, 126, data.length >> 8, data.length & 255]), data]);
  socket.write(Buffer.concat([frame(0x01, text.subarray(0, 10)), frame(0x80, text.subarray(10))]));
}

// SolidPing's side of the relay (server/internal/relay), whose checks go through the board.
const OPEN = 1, OPENED = 2, DATA = 3, WINDOW = 4, END = 5, RESET = 6;
const OK = 0, REFUSED = 1, TIMED_OUT = 3, NAME_NOT_FOUND = 4, NOT_ALLOWED = 5, BUSY = 6, UNSUPPORTED = 7, EXPIRED = 9;
const RELAY_LIST = ["10.0.2.2", "10.0.2.0/24:80", "acme.invalid:22"];
const streams = [null]; // by their number

function relay(type, stream, ...parts) {
  const payload = Buffer.concat([Buffer.from([type, 0, stream >> 8, stream & 255]), ...parts]);
  solidping.sockets.at(-1).write(Buffer.concat([Buffer.from([0x82, 126, payload.length >> 8, payload.length & 255]), payload]));
}

const u32 = value => Buffer.from([value >>> 24, value >> 16 & 255, value >> 8 & 255, value & 255]);

function takeRelayed(payload) {
  const stream = streams[payload.readUInt16BE(2)];
  const text = start => payload.toString("utf8", start);
  assert.ok(stream && !stream.reset, `message for a stream that is over: ${payload.toString("hex", 0, 16)}`);
  switch (payload[0]) {
    case OPENED:
      stream.opened = { reason: payload[4], text: text(16) };
      stream.window = payload.readUInt32BE(12);
      break;
    case DATA:
      assert.ok(!stream.ended && payload.length <= 4 + 2048);
      stream.data = Buffer.concat([stream.data, payload.subarray(4)]);
      if (stream.asksMore) relay(WINDOW, stream.id, u32(payload.length - 4));
      break;
    case WINDOW:
      stream.window += payload.readUInt32BE(4);
      break;
    case END:
      stream.ended = true;
      break;
    case RESET:
      stream.reset = { reason: payload[4], text: text(5) };
      break;
    default:
      assert.fail(`unexpected type ${payload[0]}`);
  }
}

async function openStream(host, port, { network = 1, timeout = 5000, limit = 0, window = 65536 } = {}) {
  const stream = { id: streams.length, data: Buffer.alloc(0), window: 0, asksMore: true };
  streams.push(stream);
  relay(OPEN, stream.id, Buffer.from([network, 0, port >> 8, port & 255]), u32(timeout), u32(limit), u32(window), Buffer.from(host));
  await until(`no answer for ${host}:${port}`, () => stream.opened);
  return stream;
}

async function sendData(stream, data) {
  for (let start = 0; start < data.length;) {
    await until("the board takes no more data", () => stream.window > 0);
    const part = data.subarray(start, start + Math.min(stream.window, 2048));
    stream.window -= part.length;
    start += part.length;
    relay(DATA, stream.id, part);
  }
}

let lastJob = 0;

function addJob(type, config, more = {}) {
  const uid = `job-${++lastJob}`;
  solidping.jobs.push({ uid, checkUid: `check-${lastJob}`, type, config, period: "1m0s", scheduledAt: new Date().toISOString(), ...more });
  return uid;
}

async function resultOf(uid, seconds) {
  await until(`no result of ${uid}`, () => solidping.results.some(r => r.jobUid === uid), seconds);
  const { status, duration, metrics, output } = solidping.results.find(r => r.jobUid === uid);
  return { status, duration, metrics, output };
}

// Runs one check on the board.
async function check(type, config, more) {
  const uid = addJob(type, config, more);
  sendMessage(solidping.sockets.at(-1), { type: "jobs-available" });
  return resultOf(uid);
}

const UP = 3, DOWN = 4, TIMEOUT = 5, ERROR = 6;

const status = async () => (await fetch(`${BOARD}/api/status`)).json();

async function waitForBoard() {
  for (let i = 0; i < 60; i++) {
    try {
      return await status();
    } catch {
      await new Promise(resolve => setTimeout(resolve, 500));
    }
  }
  throw new Error("the board does not answer");
}

async function fill({ network, password, url = SERVER, setupCode = "" }) {
  await page.getByRole("radio", { name: network }).check();
  if (password !== undefined) await page.getByLabel("Wi-Fi password").fill(password);
  await page.getByLabel("Setup code").fill(setupCode);
  if (!setupCode.includes("#spe_")) await page.getByLabel("SolidPing server").fill(url);
  assert.equal(await page.getByLabel("SolidPing server").isHidden(), setupCode.includes("#spe_"));
  await shot(setupCode ? "1-form-code" : "1-form-filled");
  await page.getByRole("button", { name: "Connect" }).click();
}

const consoleLog = () => execFileSync("docker", ["logs", "esp32-agent-qemu"], { encoding: "utf8", stdio: ["ignore", "pipe", "ignore"] });

const typeOnConsole = (line, container = "esp32-agent-qemu") =>
  execFileSync("docker", ["exec", container, "sh", "-c", `printf '%s\\n' ${line} > /tmp/in`]);

// Waits for a text on the console, after what was there when the action started.
async function consoleSays(text, action, seconds = 40) {
  const start = consoleLog().length;
  await action();
  await until(text, () => consoleLog().slice(start).includes(text), seconds);
}

// A version after the one under test, whatever that one is: a board never installs an older one.
function later(count) {
  const [major, minor, patch] = fs.readFileSync("CMakeLists.txt", "utf8").match(/PROJECT_VER "(\d+)\.(\d+)\.(\d+)"/).slice(1).map(Number);
  return `${major}.${minor}.${patch + count}`;
}

// The firmware under test with another version, published like a release. Its checksum and hash are those
// that esptool writes. Without a channel, it is for the boards that take no test version.
function publish(version, channel = "alpha") {
  const flash = fs.readFileSync("dist/solidping-esp32-agent-qemu.bin");
  const app = flash.subarray(0x20000);
  const xor = bytes => bytes.reduce((a, b) => a ^ b, 0);
  const field = app.subarray(0x30, 0x50);
  const before = xor(field);
  field.fill(0).write(version);
  app[app.length - 33] ^= before ^ xor(field);
  crypto.createHash("sha256").update(app.subarray(0, -32)).digest().copy(app, app.length - 32);
  fs.writeFileSync("build-qemu/published.bin", flash);
  const key = crypto.createPrivateKey({
    key: Buffer.concat([Buffer.from("302e020100300506032b657004220420", "hex"), Buffer.alloc(32, 1)]),
    format: "der",
    type: "pkcs8",
  });
  execFileSync("node", ["scripts/publish.mjs", SITE, "qemu", "build-qemu/published.bin", channel],
    { env: { ...process.env, UPDATE_KEY: key.export({ type: "pkcs8", format: "pem" }) } });
}

async function until(what, done, seconds = 20) {
  for (let i = 0; i < seconds * 10; i++) {
    if (done()) return;
    await new Promise(resolve => setTimeout(resolve, 100));
  }
  assert.fail(what);
}

const shot = async name => SHOTS && page.screenshot({ path: `${SHOTS}/${name}.png`, fullPage: true });

before(async () => {
  targets.start();
  server = http.createServer((req, res) => {
    if (req.url === "/api/v1/agent/enroll-device" && req.method === "POST") return enroll(req, res);
    if (req.url.startsWith("/update/")) return sendUpdate(req, res);
    if (req.url === "/pings" && req.method === "POST") return takeReport(req, res);
    // Another address of the same server, as http://solidping.io is.
    if (req.url === "/old/api/mgmt/version") return res.writeHead(301, { Location: `${SERVER}/api/mgmt/version` }).end();
    if (req.url !== "/api/mgmt/version") return res.writeHead(404).end();
    res.setHeader("Content-Type", "application/json");
    res.end(JSON.stringify({ version: "0.71.0", commit: "abc" }));
  }).on("upgrade", openSocket).listen(4071);
  await waitForBoard();
  browser = await chromium.launch();
  page = await browser.newPage({ viewport: { width: 375, height: 760 }, deviceScaleFactor: 2 });
});

after(async () => {
  await browser?.close();
  targets.stop();
  server?.close();
  server?.closeAllConnections();
  for (const socket of solidping.sockets) socket.destroy();
});

test("a phone's probe is sent to the setup page", async () => {
  for (const path of ["/generate_204", "/hotspot-detect.html"]) {
    const response = await fetch(BOARD + path, { redirect: "manual" });
    assert.equal(response.status, 302);
    assert.equal(response.headers.get("location"), "http://192.168.71.1/");
  }
});

test("the board gives its own name to the router", async () => {
  const { name } = await status();
  assert.match(name, /^solidping-agent-qemu-[0-9a-f]{4}$/);
  // Host name, option 12 of DHCP: the number, the length, the text.
  const option = Buffer.concat([Buffer.from([12, name.length]), Buffer.from(name)]);
  assert.ok(fs.readFileSync("build-qemu/network.pcap").includes(option));
});

test("a request that does not come from the page is refused", async () => {
  for (const path of ["/api/setup", "/api/networks/scan", "/api/finish"]) {
    assert.equal((await fetch(BOARD + path, { method: "POST" })).status, 403);
  }
});

test("bad values are refused by the board itself", async () => {
  const send = async fields => {
    const body = new URLSearchParams({ ssid: "acme-home", password: "12345678", serverUrl: SERVER, ...fields });
    const response = await fetch(`${BOARD}/api/setup`, { method: "POST", headers: { "X-Setup": "1" }, body });
    return [response.status, await response.text()];
  };
  assert.deepEqual(await send({ ssid: "" }), [400, "invalidSsid"]);
  assert.deepEqual(await send({ ssid: "x".repeat(33) }), [400, "invalidSsid"]);
  assert.deepEqual(await send({ password: "short" }), [400, "invalidPassword"]);
  assert.deepEqual(await send({ password: "x".repeat(65) }), [400, "invalidPassword"]);
  assert.deepEqual(await send({ serverUrl: "ftp://acme.com" }), [400, "invalidServerUrl"]);
  assert.deepEqual(await send({ serverUrl: "https://" }), [400, "invalidServerUrl"]);
  assert.deepEqual(await send({ serverUrl: "https://acme.com/?a" }), [400, "invalidServerUrl"]);
  assert.deepEqual(await send({ enrollmentToken: 'spe_"' }), [400, "invalidSetupCode"]);
  assert.deepEqual(await send({ enrollmentToken: "x".repeat(101) }), [400, "invalidSetupCode"]);
  assert.deepEqual(await send({ relay: "192.168.1.0/24\r\n\r\n192.168.1.300:22" }), [400, "invalidAddress 3"]);
  assert.deepEqual(await send({ relay: "nas.lan\n".repeat(17) }), [400, "invalidAddress 17"]);
  assert.deepEqual(await send({ relay: "x".repeat(641) }), [400, "tooManyAddresses"]);
  for (const updateHours of ["0", "5", "x", "9".repeat(9)]) {
    assert.deepEqual(await send({ updateHours }), [400, "invalidUpdateHours"]);
  }
  assert.deepEqual(await send({ keepPassword: 1 }), [400, "invalidPassword"], "there is none yet");
  assert.equal((await send({ serverUrl: "https://" + "a".repeat(2000) }))[0], 400);
  assert.equal((await status()).phase, "idle");
  assert.deepEqual((await status()).relay, []);
});

test("the page lists the networks", async () => {
  await page.goto(BOARD);
  await page.getByRole("radio", { name: "acme-home" }).waitFor();
  assert.equal(await page.getByRole("radio", { name: CAFE }).count(), 1);
  assert.ok(await page.getByRole("radio", { name: "acme-office" }).isDisabled());
  assert.equal(await page.getByLabel("SolidPing server").inputValue(), "https://solidping.io");
  const overflow = await page.evaluate(() => document.documentElement.scrollWidth - innerWidth);
  assert.equal(overflow, 0);
  await shot("1-form");

  await page.getByRole("button", { name: "Search again" }).click();
  await page.getByRole("button", { name: "Search again" }).waitFor();
  assert.equal(await page.getByLabel("Automatic updates").inputValue(), "24");
  await page.getByRole("radio", { name: "acme-guest" }).check();
  assert.ok(await page.getByLabel("Wi-Fi password").isHidden());
});

test("each failure says what to fix, and keeps what was typed", async () => {
  await fill({ network: "acme-home", password: "wrong-password" });
  await page.getByText("The password of “acme-home” was refused").waitFor();
  assert.equal(await page.getByLabel("Wi-Fi password").inputValue(), "wrong-password");
  await shot("2-wrong-password");

  await page.getByRole("radio", { name: "Other network" }).check();
  await page.getByLabel("Network name").fill("nowhere");
  await page.getByRole("button", { name: "Connect" }).click();
  await page.getByText("“nowhere” was not found").waitFor();

  await fill({ network: "acme-home", password: PASSWORD, setupCode: "TYEX-2KEB-TNBN" });
  await page.getByText("This is not a setup code").waitFor();

  await fill({ network: "acme-home", password: PASSWORD, url: "http://10.0.2.2:4072" });
  await page.getByText("no SolidPing server answers at http://10.0.2.2:4072").waitFor({ timeout: 20000 });

  const relay = page.getByRole("textbox", { name: "Addresses other checks may reach" });
  assert.ok(await relay.isHidden());
  await page.getByText("Addresses other checks may reach").click();
  await relay.fill("nas.lan:22\n169.254.169.254");
  await fill({ network: "acme-home", password: PASSWORD });
  await page.getByText("Line 2 of the addresses cannot be used").waitFor();
  await relay.fill("");
  assert.equal((await status()).savedSsid, "", "nothing is saved before everything works");
});

test("without a usable setup code, the page shows the device code and copies the approval link", async () => {
  await page.getByLabel("Automatic updates").selectOption("Off");
  await fill({ network: CAFE, password: PASSWORD, setupCode: `${SERVER}/old#spe_${"0".repeat(64)}` });
  await page.getByText(`Joining “${CAFE}”`).waitFor();
  await shot("3-progress");
  await page.getByRole("heading", { name: "Approve this device" }).waitFor();
  await page.getByText("The setup code expired or was already used").waitFor();
  await page.getByText(`reaches SolidPing 0.71.0 at ${SERVER}.`).waitFor();
  const code = await page.getByLabel("Device code").textContent();
  assert.match(code, /^[0-9A-HJKMNP-TV-Z]{4}(-[0-9A-HJKMNP-TV-Z]{4}){2}$/);
  const codeBox = await page.getByLabel("Device code").evaluate(e => [e.scrollWidth, e.clientWidth, e.clientHeight]);
  assert.ok(codeBox[0] <= codeBox[1] && codeBox[2] < 90, "the code fits on one line");
  const link = `${SERVER}/d/agent?code=${code}`;
  await page.context().grantPermissions(["clipboard-read"]);
  await shot("4-done");

  const saved = await status();
  assert.equal(saved.savedSsid, CAFE);
  assert.deepEqual([saved.manualUpdates, saved.updateHours], [true, 24]);
  assert.deepEqual([saved.alpha, saved.reports], [false, false], "nothing is installed early or sent unless asked");
  assert.equal(saved.serverUrl, SERVER, "the address after the redirect is kept");

  await until("the board asks for its approval", () => solidping.publicKey);
  assert.equal(code, deviceCode(solidping.publicKey));
  assert.equal(solidping.sockets.length, 0, "no connection before the approval");
  assert.deepEqual([...new Set(solidping.tokens)], [`spe_${"0".repeat(64)}`]);
  assert.equal(saved.setupCode, "refused");

  // The hotspot stays open for the next test.
  await page.route("**/api/finish", route => route.fulfill({ body: "" }));
  await page.getByRole("button", { name: "Copy the link" }).click();
  await page.getByRole("heading", { name: "Now open your browser" }).waitFor();
  assert.equal(await page.evaluate(() => navigator.clipboard.readText()), link);
  await shot("5-copied");
  await page.unroute("**/api/finish");
});

test("with a setup code, the board is connected before the hotspot closes", async () => {
  solidping.token = `spe_${"a1".repeat(32)}`;
  await page.reload();
  await page.getByRole("heading", { name: "Approve this device" }).waitFor();
  await page.getByRole("button", { name: "Change the settings" }).click();
  await fill({ network: CAFE, password: PASSWORD, setupCode: `${SERVER}#${solidping.token}` });
  await page.getByText("Connecting to SolidPing").waitFor();
  await shot("6-connecting");
  await page.getByRole("heading", { name: "The device is connected" }).waitFor({ timeout: 20000 });
  await shot("7-connected");
  assert.equal(solidping.sockets.length, 1);
  await until("the board answers a ping", () => solidping.pongs === 1);
  assert.equal((await status()).setupCode, "accepted");
  const code = (await status()).deviceCode;
  assert.equal(solidping.firstMessages[0].relay, undefined);
  const sent = solidping.tokens.length;

  // Another password can be asked for the network, but not for the server of someone else.
  const other = new URLSearchParams({ ssid: CAFE, password: "", keepPassword: 1, serverUrl: "http://10.0.2.2:4072" });
  const refused = await fetch(`${BOARD}/api/setup`, { method: "POST", headers: { "X-Setup": "1" }, body: other });
  assert.deepEqual([refused.status, await refused.text()], [400, "invalidPassword"]);

  // For the board without test versions, at the end.
  fs.copyFileSync("build-qemu/flash.bin", "build-qemu/stable.bin");

  // The list of the addresses changes without the Wi-Fi password.
  await page.getByRole("button", { name: "Change the settings" }).click();
  await page.getByText("Addresses other checks may reach").click();
  await page.getByRole("textbox", { name: "Addresses other checks may reach" }).fill(`${RELAY_LIST.join("\n")}\n`);
  await page.getByLabel("Automatic updates").selectOption("Every 6 hours");
  await page.getByLabel("Install test versions").check();
  assert.ok(await page.getByLabel("Send reports to SolidPing").isChecked(), "a test comes with its reports");
  await page.getByText("Leave it empty to keep the saved password").waitFor();
  await fill({ network: CAFE, password: "" });
  await page.getByText("Connecting to SolidPing").waitFor();
  await page.getByRole("heading", { name: "The device is connected" }).waitFor({ timeout: 20000 });
  await until("the board describes its list", () => solidping.firstMessages.length === 2);
  assert.deepEqual((await status()).relay, RELAY_LIST);
  const { updateHours, manualUpdates, alpha, reports: reporting } = await status();
  assert.deepEqual([updateHours, manualUpdates, alpha, reporting], [6, false, true, true]);
  await page.reload();
  await page.getByRole("heading", { name: "The device is connected" }).waitFor();
  await page.getByRole("button", { name: "Change the settings" }).click();
  assert.equal(await page.getByRole("textbox", { name: "Addresses other checks may reach" }).inputValue(), RELAY_LIST.join("\n"));
  assert.equal(await page.getByLabel("Automatic updates").inputValue(), "6");
  assert.ok(await page.getByLabel("Install test versions").isChecked());
  assert.ok(await page.getByLabel("Send reports to SolidPing").isChecked());
  await shot("8-addresses");
  await page.reload();

  await page.getByRole("button", { name: "Finish" }).click();
  await page.getByRole("heading", { name: "The device is ready" }).waitFor();
  await new Promise(resolve => setTimeout(resolve, 4000));
  await assert.rejects(fetch(`${BOARD}/api/status`, { signal: AbortSignal.timeout(2000) }), "the page is closed");

  const bootLogs = () => consoleLog().match(/device code \S{14}/g) ?? [];
  execFileSync("docker", ["restart", "-t", "0", "esp32-agent-qemu"]);
  for (let i = 0; i < 40 && bootLogs().length < 2; i++) await new Promise(resolve => setTimeout(resolve, 500));
  assert.deepEqual(bootLogs(), [`device code ${code}`, `device code ${code}`]);
  await assert.rejects(fetch(`${BOARD}/api/status`, { signal: AbortSignal.timeout(2000) }),
    "a board that is set up opens no hotspot");
  await until("the board connects again by itself", () => solidping.sockets.length === 3);
  assert.equal(solidping.tokens.length, sent, "the token is forgotten once it was used");
  assert.ok(solidping.badClocks > 0, "the board had no clock after its restart, and set it from the answer");
  assert.equal(solidping.badSignatures, 0);

  await until("the board describes itself", () => solidping.firstMessages.length === 3);
  assert.match(solidping.description.version, /^\d+\.\d+\.\d+/);
  assert.deepEqual({ ...solidping.description, version: "" },
    { device: "QEMU", software: "esp32-agent", version: "", checkTypes: ["dns", "http", "icmp", "tcp"], capabilities: ["ipv4", "icmp"] });
  const relay = { capabilities: ["ipv4", "icmp", "relay"], relay: { allow: RELAY_LIST, maxStreams: 6 } };
  for (const [i, { uptimeSeconds, startReason, ...message }] of solidping.firstMessages.entries()) {
    assert.ok(Number.isInteger(uptimeSeconds) && uptimeSeconds >= 0, `uptime ${uptimeSeconds}`);
    assert.equal(startReason, "power-on");
    assert.deepEqual(message, { type: "describe", autoUpgrade: false, pool: { size: 4, fastLaneReserved: 0 }, ...solidping.description, ...(i > 0 && relay) }, "first, and on every connection");
  }
});

const { PORTS, requests } = targets;
const HTTP = `http://10.0.2.2:${PORTS.http}`;

test("the board pings", async () => {
  const { status, duration, metrics, output } = await check("icmp", { url: "ping://10.0.2.2", count: 3, interval: "50ms" });
  assert.equal(status, UP, JSON.stringify(output));
  assert.deepEqual(output, { host: "10.0.2.2", method: "icmp", ip: "10.0.2.2", ip_version: "IPv4" });
  assert.deepEqual([metrics.packets_sent, metrics.packets_received, metrics.packet_loss_pct], [3, 3, 0]);
  assert.ok(metrics.rtt_ms_min > 0 && metrics.rtt_ms_min <= metrics.rtt_ms_avg && metrics.rtt_ms_avg <= metrics.rtt_ms_max);
  assert.equal(duration, metrics.rtt_ms_avg);

  const late = await check("icmp", { host: "10.0.2.2", max_avg_rtt_ms: 0.0001 });
  assert.equal(late.status, DOWN);
  assert.match(late.output.error, /^avg rtt [\d.]+ ms > 0\.0 ms$/);

  const lost = await check("icmp", { host: "10.0.2.77", count: 2, interval: "10ms", timeout: "300ms" });
  assert.equal(lost.status, DOWN);
  assert.equal(lost.output.error, "no successful ping responses");
  assert.deepEqual(lost.metrics, { packets_sent: 2, packets_received: 0, packet_loss_pct: 100 });
  assert.ok(lost.duration >= 300 && lost.duration < 1000);
});

test("the board checks a TCP port", async () => {
  const tcp = { url: `tcp://10.0.2.2:${PORTS.tcp}` };
  const open = await check("tcp", tcp);
  assert.equal(open.status, UP);
  assert.deepEqual(open.output, { host: "10.0.2.2", port: PORTS.tcp, ip_version: "IPv4", tls_enabled: false });
  assert.ok(open.metrics.connection_time_ms > 0);

  const closed = await check("tcp", { host: "10.0.2.2", port: PORTS.closed });
  assert.equal(closed.status, DOWN);
  assert.equal(closed.output.error, `10.0.2.2 port ${PORTS.closed}: connection refused`);

  const silent = await check("tcp", { ...tcp, send_data: "hello", expect_data: "world", timeout: "500ms" });
  assert.equal(silent.status, TIMEOUT);
  assert.equal(silent.output.error, "no matching reply within 0.5 s (0 bytes received)");

  const ping = { ...tcp, send_data: "PING\\r\\n", send_encoding: "escaped" };
  const pong = await check("tcp", { ...ping, expect_data: "+PONG\\r\\n\\xff", expect_encoding: "escaped" });
  assert.equal(pong.status, UP, JSON.stringify(pong.output));
  assert.equal(pong.output.received_data, "+PONG\\r\\n\\xff");
  assert.deepEqual([pong.metrics.bytes_sent, pong.metrics.bytes_received, pong.output.read_count], [6, 8, 2]);

  const ended = await check("tcp", { ...ping, send_data: "QUIT\\r\\n", expect_data: "+PONG" });
  assert.equal(ended.status, DOWN);
  assert.equal(ended.output.error, "connection closed after 3 bytes without a matching reply");
});

test("the board checks a web page", async () => {
  const page = await check("http", { url: `${HTTP}/a b?c#d`, headers: { "X-Test": "1" }, secretHeaders: { "X-Key": "k" }, basicAuth: "alice:pw" });
  assert.equal(page.status, UP, JSON.stringify(page.output));
  assert.deepEqual(page.output, { url: `${HTTP}/a b?c#d`, ip_version: "IPv4", status_code: 200, method: "GET", http_protocol: "HTTP/1.1" });
  for (const name of ["dns_time_ms", "connect_time_ms", "ttfb_time_ms"]) assert.ok(page.metrics[name] >= 0, name);
  const { method, url, headers } = requests.at(-1);
  assert.deepEqual([method, url, headers.host, headers["x-test"], headers["x-key"]], ["GET", "/a%20b?c", `10.0.2.2:${PORTS.http}`, "1", "k"]);
  assert.equal(headers.authorization, `Basic ${Buffer.from("alice:pw").toString("base64")}`);
  assert.match(headers["user-agent"], /^solidping\.io\/\S+ \(esp32-agent\)$/);

  assert.equal((await check("http", { url: `${HTTP}/404` })).status, DOWN);
  assert.equal((await check("http", { url: `${HTTP}/404`, expectedStatus: 404 })).status, UP);
  assert.equal((await check("http", { url: `${HTTP}/503`, expected_status_codes: ["2XX", "503"] })).status, UP);
  assert.equal((await check("http", { url: `${HTTP}/200`, method: "HEAD", body_expect: "x" })).status, DOWN);

  const post = await check("http", { url: `${HTTP}/`, method: "post", body: '{"é":1}', headers: { "Content-Type": "application/json" } });
  assert.equal(post.status, UP);
  assert.deepEqual([requests.at(-1).method, requests.at(-1).body], ["POST", '{"é":1}']);

  const slow = await check("http", { url: `${HTTP}/slow`, timeout: "500ms" });
  assert.deepEqual([slow.status, slow.output.error], [TIMEOUT, "request timed out while waiting for the answer"]);
  assert.ok(slow.duration >= 500 && slow.duration < 1500);
});

test("the board looks into a web page", async () => {
  const large = { url: `${HTTP}/large` };
  const found = await check("http", { ...large, body_expect: "all systems go" });
  assert.equal(found.status, UP, JSON.stringify(found.output));
  assert.ok(found.metrics.download_time_ms >= 40);
  const missing = await check("http", { ...large, bodyExpect: "all systems down" });
  assert.deepEqual([missing.status, missing.output.error], [DOWN, 'Expected string "all systems down" not found in response body']);
  const rejected = await check("http", { ...large, body_reject: "systems" });
  assert.deepEqual([rejected.status, rejected.output.error], [DOWN, 'Rejected string "systems" found in response body']);
  const cut = await check("http", { url: `${HTTP}/cut`, body_expect: "abcd" });
  assert.equal(cut.status, DOWN);
  assert.match(cut.output.error, /^failed to read response body: /);
});

test("the board follows a redirect, and keeps the secrets for the first site", async () => {
  const secrets = { headers: { "X-Test": "1", Authorization: "Bearer a" }, secret_headers: { "X-Key": "k" } };
  const to = (status, location) => ({ url: `${HTTP}/${status}/${encodeURIComponent(location)}`, ...secrets });
  const sent = () => {
    const { method, url, port, body, headers } = requests.at(-1);
    return [method, url, port, body, headers["x-test"], headers.authorization, headers["x-key"]];
  };
  const same = await check("http", { ...to(302, "/ok"), method: "POST", body: "secret" });
  assert.equal(same.status, UP, JSON.stringify(same.output));
  assert.deepEqual(same.output.redirect_chain, [`${HTTP}/ok`]);
  assert.ok(same.metrics.redirect_time_ms > 0);
  assert.deepEqual(sent(), ["GET", "/ok", PORTS.http, "", "1", "Bearer a", "k"]);

  await check("http", { ...to(307, "/ok"), method: "POST", body: "secret" });
  assert.deepEqual(sent(), ["POST", "/ok", PORTS.http, "secret", "1", "Bearer a", "k"]);

  const other = `http://10.0.2.2:${PORTS.other}/ok`;
  assert.equal((await check("http", { ...to(302, other), basic_auth: "a:b" })).status, UP);
  assert.deepEqual(sent(), ["GET", "/ok", PORTS.other, "", "1", undefined, undefined]);
  const withheld = await check("http", { ...to(307, other), method: "POST", body: "secret" });
  assert.deepEqual([withheld.status, withheld.output.status_code, withheld.output.redirect_body_withheld], [DOWN, 307, true]);
  assert.equal(requests.at(-1).port, PORTS.http);

  const refused = await check("http", { ...to(302, "http://acme.com/"), redirect_host_policy: "same-host" });
  assert.deepEqual([refused.status, refused.output.error], [DOWN, "redirect to different host refused: 10.0.2.2 -> acme.com"]);
  const stays = await check("http", { ...to(302, "/ok"), follow_redirects: false, expected_status: 302 });
  assert.deepEqual([stays.status, stays.output.status_code], [UP, 302]);
});

test("the board trusts a certificate only when it should", async () => {
  const url = `https://10.0.2.2:${PORTS.https}/`;
  const unknown = await check("http", { url });
  assert.deepEqual([unknown.status, unknown.output.error], [DOWN, "the certificate is not signed by a known authority"]);
  const any = await check("http", { url, verify_ssl: false });
  assert.equal(any.status, UP, JSON.stringify(any.output));
  assert.equal(any.output.tls_verify_skipped, true);
  assert.ok(any.metrics.tls_time_ms > 0);

  const tcp = await check("tcp", { host: "10.0.2.2", port: PORTS.https, tls: true, tls_server_name: "acme.com" });
  assert.equal(tcp.status, UP, JSON.stringify(tcp.output));
  assert.equal(tcp.output.tls_version, "TLS 1.3");
  assert.match(tcp.output.tls_cipher_suite, /^TLS_(AES|CHACHA20)_/);
  const strict = await check("tcp", { url: `tcps://10.0.2.2:${PORTS.https}`, tls_verify: true });
  assert.deepEqual([strict.status, strict.output.error], [DOWN, "TLS handshake failed: the certificate is not signed by a known authority"]);
  const wrong = await check("tcp", { url: `tcps://10.0.2.2:${PORTS.https}`, tls_verify: true, tls_server_name: "acme.org" });
  assert.deepEqual([wrong.status, wrong.output.error], [DOWN, "TLS handshake failed: the certificate is not for acme.org"]);
  const plain = await check("tcp", { host: "10.0.2.2", port: PORTS.http, tls: true });
  assert.equal(plain.status, DOWN);
  assert.match(plain.output.error, /^TLS handshake failed: /);
});

test("the board looks for DNS records", async () => {
  const nameserver = `10.0.2.2:${PORTS.dns}`;
  const found = await check("dns", { host: "acme.com", nameserver, expected_ips: ["192.0.2.2"] });
  assert.equal(found.status, UP, JSON.stringify(found.output));
  assert.deepEqual(found.output, { host: "acme.com", record_type: "A", nameserver, resolved_ips: ["192.0.2.1", "192.0.2.2"] });
  assert.equal(found.metrics.record_count, 2);

  const other = await check("dns", { host: "acme.com", nameserver, expected_ips: ["192.0.2.3"] });
  assert.deepEqual([other.status, other.output.error], [DOWN, "resolved values do not match expected values"]);
  const none = await check("dns", { host: "acme.com", nameserver, record_type: "MX" });
  assert.deepEqual([none.status, none.output.error], [DOWN, "the domain has no MX record"]);
  const missing = await check("dns", { host: "acme.org", nameserver });
  assert.deepEqual([missing.status, missing.output.error], [DOWN, "the domain does not exist"]);
  const silent = await check("dns", { host: "acme.com", nameserver: `10.0.2.2:${PORTS.closed}`, timeout: "500ms" });
  assert.deepEqual([silent.status, silent.output.error], [TIMEOUT, "no answer from the DNS server"]);

  // Too long for one packet: asked again over TCP.
  const long = await check("dns", { url: `dns://${nameserver}/long.acme.com?type=TXT`, expected_values: ["t".repeat(1800)] });
  assert.equal(long.status, UP, JSON.stringify(long.output));
  assert.equal(long.metrics.record_count, 1);
});

test("the board says what it cannot do, instead of a wrong result", async () => {
  const refusals = [
    ["http", { url: `${HTTP}/`, body_pattern: "a+" }, {}, "this device does not support the option body_pattern"],
    ["ssh", { host: "10.0.2.2" }, {}, "this device does not run checks of the type ssh"],
    ["http", { url: `${HTTP}/`, http_version: "2" }, {}, "this device does not support HTTP/2"],
    ["tcp", { host: "10.0.2.2", port: 1, ip_version: "ipv6" }, {}, "this device does not support IPv6"],
    ["http", { url: `${HTTP}/`, basic_auth: "a:${env:SECRET}" }, {}, "this device does not resolve ${env:...} and ${param:...}"],
    ["http", { url: `${HTTP}/` }, { configSealed: "abc" }, "this device does not support checks with secrets"],
    ["http", { url: `${HTTP}/` }, { tunnel: { type: "ssh" } }, "this device does not support tunnels"],
  ];
  for (const [type, config, more, error] of refusals) {
    const result = await check(type, config, more);
    assert.deepEqual([result.status, result.output.error], [ERROR, error]);
  }
});

test("the board runs four checks at once, each at its time", async () => {
  const at = new Date(Date.now() + 3000).toISOString();
  const waits = addJob("tcp", { host: "10.0.2.2", port: PORTS.tcp }, { scheduledAt: at });
  const slow = [1, 2, 3].map(() => addJob("tcp", { host: "10.0.2.2", port: PORTS.tcp, expect_data: "x", timeout: "2s" }));
  const later = [1, 2, 3, 4, 5].map(() => addJob("icmp", { host: "10.0.2.2" }));
  const start = Date.now();
  sendMessage(solidping.sockets.at(-1), { type: "jobs-available" });
  for (const uid of slow) assert.equal((await resultOf(uid)).status, TIMEOUT);
  assert.ok(Date.now() - start < 3500, "together, not one after the other");
  for (const uid of [waits, ...later]) assert.equal((await resultOf(uid)).status, UP);
  assert.ok(Date.now() - start >= 2900);
  const uids = solidping.results.map(result => result.jobUid);
  assert.equal(new Set(uids).size, uids.length, "each result is sent once");
});

test("the board carries the connections of other checks", async () => {
  const page = await openStream("10.0.2.2", PORTS.http);
  assert.deepEqual(page.opened, { reason: OK, text: `10.0.2.2:${PORTS.http}` });
  assert.equal(page.window, 4096);
  const body = "b".repeat(50_000);
  await sendData(page, Buffer.from(`POST /large HTTP/1.1\r\nHost: acme.com\r\nConnection: close\r\nContent-Length: ${body.length}\r\n\r\n${body}`));
  await until("the whole page", () => page.ended);
  assert.ok(requests.at(-1).body === body);
  assert.match(page.data.toString(), /^HTTP\/1.1 200 OK\r\n/);
  assert.ok(page.data.length > 200_000 && page.data.includes("all sys") && page.data.includes("tems go"));
  relay(END, page.id);

  // Nothing more comes when the server does not ask for it, and the board does its own checks meanwhile.
  const slow = await openStream("10.0.2.2", PORTS.http, { window: 5000 });
  slow.asksMore = false;
  await sendData(slow, Buffer.from("GET /large HTTP/1.0\r\n\r\n"));
  await until("the first bytes", () => slow.data.length === 5000);
  assert.equal((await check("http", { url: `https://10.0.2.2:${PORTS.https}/`, verify_ssl: false })).status, UP);
  assert.equal(slow.data.length, 5000);
  slow.asksMore = true;
  relay(WINDOW, slow.id, u32(3000));
  await until("the rest", () => slow.ended);
  assert.ok(slow.data.length > 200_000);
  relay(RESET, slow.id, Buffer.from([OK]));

  // One side ends before the other.
  const quit = await openStream("10.0.2.2", PORTS.tcp);
  await sendData(quit, Buffer.from("QUIT\r\n"));
  await until("the end of the target", () => quit.ended);
  assert.equal(quit.data.toString(), "bye");
  relay(END, quit.id);
  const half = await openStream("10.0.2.2", PORTS.http);
  await sendData(half, Buffer.from("GET /200 HTTP/1.0\r\n\r\n"));
  relay(END, half.id);
  await until("the answer after the end of the question", () => half.ended);
  assert.match(half.data.toString(), /^HTTP\/1.1 200 OK\r\n/);
  await until("no connection stays", () => targets.connections() === 0);
});

test("the board only connects to what its owner allowed", async () => {
  const reasons = [
    ["10.0.2.2", PORTS.closed, {}, REFUSED],
    ["10.0.2.3", 81, {}, NOT_ALLOWED],
    ["10.0.2.15", 80, {}, NOT_ALLOWED], // the board itself, in an allowed range
    ["10.0.2.255", 80, {}, NOT_ALLOWED],
    ["127.0.0.1", 80, {}, NOT_ALLOWED],
    ["10.0.2.2", 0, {}, NOT_ALLOWED],
    ["10.0.2.2", PORTS.dns, { network: 2 }, UNSUPPORTED],
  ];
  for (const [host, port, options, reason] of reasons) {
    assert.equal((await openStream(host, port, options)).opened.reason, reason, `${host}:${port}`);
  }
  assert.equal((await openStream("10.0.2.15", 80)).opened.text, "10.0.2.15:80");
  // Where the tests run, the DNS server may not answer at all.
  const missing = await openStream("acme.invalid", 22, { timeout: 3000 });
  assert.ok([NAME_NOT_FOUND, TIMED_OUT].includes(missing.opened.reason), JSON.stringify(missing.opened));
});

test("the board carries six connections at once, each for the time it was given", async () => {
  const open = [];
  for (let i = 0; i < 6; i++) open.push(await openStream("10.0.2.2", PORTS.tcp, { limit: i === 0 ? 2000 : 0 }));
  assert.deepEqual(open.map(stream => stream.opened.reason), Array(6).fill(OK));
  assert.equal((await openStream("10.0.2.2", PORTS.tcp)).opened.reason, BUSY);
  await Promise.all(open.map(stream => sendData(stream, Buffer.from("PING\r\n"))));
  await until("the six answers", () => open.every(stream => stream.data.toString("latin1") === "+PONG\r\n\xff"));
  await until("the end of its time", () => open[0].reset);
  assert.equal(open[0].reset.reason, EXPIRED);
  open[0] = await openStream("10.0.2.2", PORTS.tcp);
  assert.equal(open[0].opened.reason, OK);
  // The others end with the connection to SolidPing, in the next test.
  assert.equal(targets.connections(), 6);
});

test("a result from before a lost connection is not sent on the next one", async () => {
  const connections = solidping.sockets.length;
  const lost = addJob("tcp", { host: "10.0.2.2", port: PORTS.tcp, expect_data: "x", timeout: "6s" });
  sendMessage(solidping.sockets.at(-1), { type: "jobs-available" });
  await until("the check is handed out", () => solidping.jobs.length === 0);
  await new Promise(resolve => setTimeout(resolve, 500));
  solidping.sockets.at(-1).destroy();
  await until("the board connects again", () => solidping.sockets.length === connections + 1 && solidping.sockets.at(-1).claims);
  assert.equal((await check("icmp", { host: "10.0.2.2" })).status, UP);
  await new Promise(resolve => setTimeout(resolve, 7000));
  assert.ok(!solidping.results.some(result => result.jobUid === lost));
  assert.equal(targets.connections(), 0);
});

test("a lost connection comes back, and a revoked board says so", async () => {
  const connections = solidping.sockets.length;
  const before = solidping.firstMessages.at(-1);
  const described = solidping.firstMessages.length;
  solidping.sockets.at(-1).destroy();
  await until("the board connects again", () => solidping.sockets.length === connections + 1);
  await until("the board describes itself again", () => solidping.firstMessages.length > described);
  const after = solidping.firstMessages.at(-1);
  assert.ok(after.uptimeSeconds > before.uptimeSeconds, "a new connection is not a new start");
  assert.equal(after.startReason, before.startReason);

  solidping.agent = "revoked";
  solidping.sockets.at(-1).destroy();
  // It waits twice as long after each short connection: 8 s, then 16 s, when the tests before went fast.
  await until("the board learns it was revoked", () => consoleLog().includes("this agent was revoked in SolidPing"), 45);
});

test("the device code is the one the server computes", () => {
  // Same vector as TestDeviceCode in SolidPing.
  assert.equal(deviceCode("11qYAYKxCrfVS/7TyWQHOg7hcvPapiMlrwIaaPcHURo="), "S7Y2-Y5FJ-4G0P");
});

test("the board looks for an update after its start", () => {
  // It was restarted by the test of the setup, and the first look comes 5 seconds later.
  assert.deepEqual([...new Set(site.looks)], ["/update/qemu-alpha.json"]);
  assert.ok(consoleLog().includes("update: no usable answer, HTTP status 404"));
});

test("the board reports how it does, and nothing about where it is", () => {
  assert.equal(reports.length, 2, "one when the setup page closed, one after the restart, then none for 4 hours");
  const { installUid, date, version, context, metrics, ...rest } = reports[1];
  assert.equal(installUid, reports[0].installUid);
  assert.match(installUid, /^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/);
  assert.ok(Math.abs(Date.now() - Date.parse(date)) < 600_000, date);
  assert.equal(version, solidping.description.version);
  assert.deepEqual(context, { board: "qemu", channel: "alpha", startReason: "power-on", connected: true, givenUp: "" });
  const { uptimeSeconds, lowestFreeMemory, checks, ...counts } = metrics;
  assert.ok(uptimeSeconds >= 5 && uptimeSeconds < 60, `uptime ${uptimeSeconds}`);
  assert.ok(lowestFreeMemory > 10_000, `memory ${lowestFreeMemory}`);
  assert.ok(Number.isInteger(checks), `checks ${checks}`); // the first ones may already have run
  assert.deepEqual(counts, { crashes: 0, installs: 0 });
  assert.deepEqual(rest, { schemaVersion: 1 });
});

test("an update that is not signed, or damaged, is refused", async () => {
  site.down = false;
  publish(later(1));
  const announced = `${SITE}/update/qemu-alpha.json`;
  fs.writeFileSync(announced, fs.readFileSync(announced, "utf8").replace(later(1), later(4)));
  await consoleSays(`version ${later(4)} refused: wrong signature`, () => typeOnConsole("update"));
  assert.equal(site.downloads, 0);

  publish(later(1));
  site.corrupt = true;
  await consoleSays("the download failed", () => typeOnConsole("update"));
  assert.equal(site.downloads, 1);
  site.corrupt = false;
});

test("an update is installed, and kept because it works", async () => {
  solidping.agent = "approved";
  await consoleSays(`version ${later(1)} works, it is kept`, () => typeOnConsole("update"));
  await until("the server learns the new version", () => solidping.description.version === later(1));
  await until("the server learns why the board started", () => solidping.firstMessages.at(-1).startReason === "update");
  await consoleSays(`version ${later(1)} is up to date`, () => typeOnConsole("update"));
});

test("the report of a new version comes once it is kept", async () => {
  await until("the report", () => reports.length === 3);
  const { installUid, version, context, metrics } = reports[2];
  assert.equal(installUid, reports[0].installUid);
  assert.deepEqual([version, context.startReason, metrics.installs], [later(1), "update", 1]);
  assert.ok(metrics.uptimeSeconds >= 8, "a version that is not kept says nothing");
});

test("an update that does not work is tried twice, then given up", async () => {
  publish(later(2));
  for (let i = 0; i < 2; i++) {
    site.down = false;
    site.downNext = true;
    await consoleSays("going back to the previous one", () => typeOnConsole("update"), 60);
    await consoleSays("connected to SolidPing", () => {});
    assert.equal(solidping.description.version, later(1));
  }
  site.down = site.downNext = false;
  const { downloads } = site;
  await consoleSays(`version ${later(2)} did not work on this board`, () => typeOnConsole("update"));
  assert.equal(site.downloads, downloads);
  await until("the report", () => reports.at(-1).context.givenUp === later(2));
  assert.equal(reports.at(-1).version, later(1));
});

test("an update cut by a restart goes back, and gets a second chance", async () => {
  publish(later(3));
  await consoleSays(`App version:      ${later(3)}`, () => typeOnConsole("update"));
  await consoleSays(`App version:      ${later(1)}`, () => execFileSync("docker", ["restart", "-t", "0", "esp32-agent-qemu"]));
  await consoleSays(`version ${later(3)} works, it is kept`, () => {}, 60);
  await until("the report", () => reports.at(-1).version === later(3));
  assert.equal(reports.at(-1).metrics.installs, 2);
});

test("a board that did not ask for test versions gets the released one, and reports nothing", async () => {
  const stable = "esp32-agent-stable";
  const log = () => { const { stdout, stderr } = spawnSync("docker", ["logs", stable], { encoding: "utf8" }); return stdout + stderr; };
  publish(later(1), "");
  site.looks = [];
  const { length } = reports;
  execFileSync("docker", ["pause", "esp32-agent-qemu"]); // it asks for test versions
  execFileSync("test/qemu.sh", [stable, "stable.bin", "-nic", "user,model=open_eth"]);
  try {
    await until("the board starts", () => log().includes("connected to SolidPing"));
    typeOnConsole("update", stable);
    await until("the version is kept", () => log().includes(`version ${later(1)} works, it is kept`), 60);
    await new Promise(resolve => setTimeout(resolve, 5000));
    assert.deepEqual([...new Set(site.looks)], ["/update/qemu.json"]);
    assert.equal(reports.length, length);
  } finally {
    execFileSync("docker", ["rm", "-f", stable]);
    execFileSync("docker", ["unpause", "esp32-agent-qemu"]);
  }
});

test("the console refuses an unknown command and restarts on \"flash\"", async () => {
  await consoleSays("unknown command, try: setup, update, erase, flash", () => typeOnConsole("reboot"), 5);
  await consoleSays("restarting in download mode", () => typeOnConsole("flash"), 5);
});
