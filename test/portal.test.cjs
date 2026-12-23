// Drives the setup page of the firmware running in QEMU (see run.sh). The radio is faked by
// main/wifi_fake.c, the rest is the real firmware.
const assert = require("node:assert/strict");
const { execFileSync } = require("node:child_process");
const crypto = require("node:crypto");
const fs = require("node:fs");
const http = require("node:http");
const { test, before, after } = require("node:test");
const { chromium } = require("playwright");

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
const site = { down: true, downNext: false, corrupt: false, looks: 0, downloads: 0 };

function sendUpdate(req, res) {
  const file = SITE + req.url;
  if (file.endsWith(".json")) site.looks++;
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
const solidping = { agent: "pending", token: "", tokens: [], publicKey: "", badSignatures: 0, badClocks: 0, sockets: [], pongs: 0, firstMessages: [] };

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
    }
  });
  solidping.sockets.push(socket);
}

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

const typeOnConsole = line =>
  execFileSync("docker", ["exec", "esp32-agent-qemu", "sh", "-c", `printf '%s\\n' ${line} > /tmp/in`]);

// Waits for a text on the console, after what was there when the action started.
async function consoleSays(text, action, seconds = 40) {
  const start = consoleLog().length;
  await action();
  await until(text, () => consoleLog().slice(start).includes(text), seconds);
}

// The firmware under test with another version, published like a release. Its checksum and hash are those
// that esptool writes.
function publish(version) {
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
  execFileSync("node", ["scripts/publish.mjs", SITE, "qemu", "build-qemu/published.bin"],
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
  server = http.createServer((req, res) => {
    if (req.url === "/api/v1/agent/enroll-device" && req.method === "POST") return enroll(req, res);
    if (req.url.startsWith("/update/")) return sendUpdate(req, res);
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
  assert.equal((await send({ serverUrl: "https://" + "a".repeat(2000) }))[0], 400);
  assert.equal((await status()).phase, "idle");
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
  assert.ok(await page.getByLabel("Update the device automatically").isChecked());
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
  assert.equal((await status()).savedSsid, "", "nothing is saved before everything works");
});

test("without a usable setup code, the page shows the device code and copies the approval link", async () => {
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

  await page.getByRole("button", { name: "Finish" }).click();
  await page.getByRole("heading", { name: "The device is ready" }).waitFor();
  await new Promise(resolve => setTimeout(resolve, 4000));
  await assert.rejects(fetch(`${BOARD}/api/status`, { signal: AbortSignal.timeout(2000) }), "the page is closed");
  const sent = solidping.tokens.length;

  const bootLogs = () => consoleLog().match(/device code \S{14}/g) ?? [];
  execFileSync("docker", ["restart", "-t", "0", "esp32-agent-qemu"]);
  for (let i = 0; i < 40 && bootLogs().length < 2; i++) await new Promise(resolve => setTimeout(resolve, 500));
  assert.deepEqual(bootLogs(), [`device code ${code}`, `device code ${code}`]);
  await assert.rejects(fetch(`${BOARD}/api/status`, { signal: AbortSignal.timeout(2000) }),
    "a board that is set up opens no hotspot");
  await until("the board connects again by itself", () => solidping.sockets.length === 2);
  assert.equal(solidping.tokens.length, sent, "the token is forgotten once it was used");
  assert.ok(solidping.badClocks > 0, "the board had no clock after its restart, and set it from the answer");
  assert.equal(solidping.badSignatures, 0);

  await until("the board describes itself", () => solidping.firstMessages.length === 2);
  assert.match(solidping.description.version, /^\d+\.\d+\.\d+/);
  assert.deepEqual({ ...solidping.description, version: "" },
    { device: "QEMU", software: "esp32-agent", version: "", checkTypes: [], capabilities: ["ipv4"] });
  for (const message of solidping.firstMessages) {
    assert.deepEqual(message, { type: "describe", autoUpgrade: false, ...solidping.description }, "first, and on every connection");
  }
});

test("a lost connection comes back, and a revoked board says so", async () => {
  solidping.sockets.at(-1).destroy();
  await until("the board connects again", () => solidping.sockets.length === 3);

  solidping.agent = "revoked";
  solidping.sockets.at(-1).destroy();
  await until("the board learns it was revoked", () => consoleLog().includes("this agent was revoked in SolidPing"));
});

test("the device code is the one the server computes", () => {
  // Same vector as TestDeviceCode in SolidPing.
  assert.equal(deviceCode("11qYAYKxCrfVS/7TyWQHOg7hcvPapiMlrwIaaPcHURo="), "S7Y2-Y5FJ-4G0P");
});

test("the board looks for an update after its start", () => {
  // It was restarted by the test of the setup, and the first look comes 5 seconds later.
  assert.ok(site.looks > 0);
  assert.ok(consoleLog().includes("update: no usable answer, HTTP status 404"));
});

test("an update that is not signed, or damaged, is refused", async () => {
  site.down = false;
  publish("0.9.1");
  const announced = `${SITE}/update/qemu.json`;
  fs.writeFileSync(announced, fs.readFileSync(announced, "utf8").replace("0.9.1", "0.9.4"));
  await consoleSays("version 0.9.4 refused: wrong signature", () => typeOnConsole("update"));
  assert.equal(site.downloads, 0);

  publish("0.9.1");
  site.corrupt = true;
  await consoleSays("the download failed", () => typeOnConsole("update"));
  assert.equal(site.downloads, 1);
  site.corrupt = false;
});

test("an update is installed, and kept because it works", async () => {
  solidping.agent = "approved";
  await consoleSays("version 0.9.1 works, it is kept", () => typeOnConsole("update"));
  await until("the server learns the new version", () => solidping.description.version === "0.9.1");
  await consoleSays("version 0.9.1 is up to date", () => typeOnConsole("update"));
});

test("an update that does not work is given up, and not installed again", async () => {
  publish("0.9.2");
  site.downNext = true;
  await consoleSays("going back to the previous one", () => typeOnConsole("update"));
  await consoleSays("connected to SolidPing", () => {});
  assert.equal(solidping.description.version, "0.9.1");
  site.down = site.downNext = false;
  await consoleSays("version 0.9.2 did not work on this board", () => typeOnConsole("update"));
});

test("an update that restarts before it proved to work is given up", async () => {
  publish("0.9.3");
  site.downNext = true;
  await consoleSays("App version:      0.9.3", () => typeOnConsole("update"));
  await consoleSays("App version:      0.9.1", () => execFileSync("docker", ["restart", "-t", "0", "esp32-agent-qemu"]));
});

test("the console refuses an unknown command and restarts on \"flash\"", async () => {
  await consoleSays("unknown command, try: flash", () => typeOnConsole("reboot"), 5);
  await consoleSays("restarting in download mode", () => typeOnConsole("flash"), 5);
});
