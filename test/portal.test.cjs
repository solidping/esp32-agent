// Drives the setup page of the firmware running in QEMU (see run.sh). The radio is faked by
// main/wifi_fake.c, the rest is the real firmware.
const assert = require("node:assert/strict");
const { execFileSync } = require("node:child_process");
const crypto = require("node:crypto");
const http = require("node:http");
const { test, before, after } = require("node:test");
const jsQR = require("jsqr");
const { chromium } = require("playwright");

const BOARD = "http://127.0.0.1:8071";
const SERVER = "http://10.0.2.2:4071"; // this machine, seen from QEMU
const PASSWORD = 'p@ss +&=%"é';
const CAFE = 'Café "<b>&amp;\\';
const SHOTS = process.env.SCREENSHOTS;
const AGENT_UID = "11111111-2222-4333-8444-555555555555";

let browser, page, server;

// Stand-in for SolidPing's side of the enrollment (server/internal/handlers/agentws/device.go).
const solidping = { agent: "pending", publicKey: "", badSignatures: 0, badClocks: 0, sockets: [], pongs: 0, firstMessages: [] };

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
  const { ed25519PublicKey, name, ...description } = JSON.parse(body);
  if (!signed(req, body, ed25519PublicKey)) return res.writeHead(401).end("{}");
  if (!description.software || !description.checkTypes || !description.capabilities) return res.writeHead(400).end("{}");
  Object.assign(solidping, { publicKey: ed25519PublicKey, description });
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

async function fill({ network, password, url = SERVER }) {
  await page.getByRole("radio", { name: network }).check();
  if (password !== undefined) await page.getByLabel("Wi-Fi password").fill(password);
  await page.getByLabel("SolidPing server").fill(url);
  await page.getByRole("button", { name: "Connect" }).click();
}

const consoleLog = () => execFileSync("docker", ["logs", "esp32-agent-qemu"], { encoding: "utf8", stdio: ["ignore", "pipe", "ignore"] });

async function until(what, done, seconds = 20) {
  for (let i = 0; i < seconds * 10; i++) {
    if (done()) return;
    await new Promise(resolve => setTimeout(resolve, 100));
  }
  assert.fail(what);
}

// What a phone reads in the QR code of the page.
async function readQr() {
  const png = (await page.getByRole("img", { name: "QR code" }).screenshot()).toString("base64");
  const { data, width, height } = await page.evaluate(async png => {
    const image = await createImageBitmap(await (await fetch(`data:image/png;base64,${png}`)).blob());
    const context = new OffscreenCanvas(image.width, image.height).getContext("2d");
    context.drawImage(image, 0, 0);
    return { data: [...context.getImageData(0, 0, image.width, image.height).data], width: image.width, height: image.height };
  }, png);
  return jsQR(Uint8ClampedArray.from(data), width, height)?.data;
}

const shot = async name => SHOTS && page.screenshot({ path: `${SHOTS}/${name}.png`, fullPage: true });

before(async () => {
  server = http.createServer((req, res) => {
    if (req.url === "/api/v1/agent/enroll-device" && req.method === "POST") return enroll(req, res);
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

  await fill({ network: "acme-home", password: PASSWORD, url: "http://10.0.2.2:4072" });
  await page.getByText("no SolidPing server answers at http://10.0.2.2:4072").waitFor({ timeout: 20000 });
  assert.equal((await status()).savedSsid, "", "nothing is saved before everything works");
});

test("a good setup shows the device code, and the board connects once it is approved", async () => {
  await fill({ network: CAFE, password: PASSWORD, url: SERVER + "/old/" });
  await page.getByText(`Joining “${CAFE}”`).waitFor();
  await shot("3-progress");
  await page.getByRole("heading", { name: "Approve this device" }).waitFor();
  await page.getByText(`reaches SolidPing 0.71.0 at ${SERVER}.`).waitFor();
  const code = await page.getByLabel("Device code").textContent();
  assert.match(code, /^[0-9A-HJKMNP-TV-Z]{4}(-[0-9A-HJKMNP-TV-Z]{4}){2}$/);
  const codeBox = await page.getByLabel("Device code").evaluate(e => [e.scrollWidth, e.clientWidth, e.clientHeight]);
  assert.ok(codeBox[0] <= codeBox[1] && codeBox[2] < 90, "the code fits on one line");
  const link = `${SERVER}/d/agent?code=${code}`;
  assert.equal(await readQr(), link);
  await page.context().grantPermissions(["clipboard-read"]);
  await shot("4-done");

  const saved = await status();
  assert.equal(saved.savedSsid, CAFE);
  assert.equal(saved.serverUrl, SERVER, "the address after the redirect is kept");

  await until("the board asks for its approval", () => solidping.publicKey);
  assert.equal(code, deviceCode(solidping.publicKey));
  assert.equal(solidping.sockets.length, 0, "no connection before the approval");
  solidping.agent = "approved";
  await until("the board connects", () => solidping.sockets.length === 1);
  await until("the board answers a ping", () => solidping.pongs === 1);
  await until("the board says so", () => consoleLog().includes("connected to SolidPing"));

  // The phone reaches the server only some time after the hotspot is closed. Before that, an answer
  // proves nothing: it may come from the board.
  let online = true;
  await page.route(`${SERVER}/api/mgmt/version`, route => online ? route.fulfill({ body: "{}" }) : route.abort());
  await page.getByRole("button", { name: "Copy the link and continue" }).click();
  await page.getByText("Closing the hotspot").waitFor();
  assert.equal(await page.evaluate(() => navigator.clipboard.readText()), link);
  const enroll = page.getByRole("link", { name: "Enroll now" });
  assert.ok(await enroll.isHidden(), "not while the hotspot is open");
  online = false;
  await page.getByText("Waiting for your phone").waitFor();
  assert.ok(await enroll.isHidden(), "not before the server answers");
  await shot("5-waiting");
  online = true;
  await enroll.waitFor();
  assert.equal(await enroll.getAttribute("href"), link);
  await shot("6-enroll");
  await new Promise(resolve => setTimeout(resolve, 4000));
  await assert.rejects(fetch(`${BOARD}/api/status`, { signal: AbortSignal.timeout(2000) }), "the page is closed");

  const bootLogs = () => consoleLog().match(/device code \S{14}/g) ?? [];
  execFileSync("docker", ["restart", "-t", "0", "esp32-agent-qemu"]);
  for (let i = 0; i < 40 && bootLogs().length < 2; i++) await new Promise(resolve => setTimeout(resolve, 500));
  assert.deepEqual(bootLogs(), [`device code ${code}`, `device code ${code}`]);
  await assert.rejects(fetch(`${BOARD}/api/status`, { signal: AbortSignal.timeout(2000) }),
    "a board that is set up opens no hotspot");
  await until("the board connects again by itself", () => solidping.sockets.length === 2);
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

test("the QR code holds every length it accepts", async () => {
  for (const length of [1, 17, 18, 32, 33, 53, 54, 78, 79, 106]) {
    const text = "https://acme.com/é?".repeat(9).slice(0, length - 1).replaceAll("é", "-") + "Z";
    assert.ok(await page.evaluate(text => {
      show("done-view");
      return drawQr($("qr"), text);
    }, text));
    assert.equal(await readQr(), text);
  }
  assert.equal(await page.evaluate(() => drawQr($("qr"), "x".repeat(107))), false);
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

test("the console refuses an unknown command and restarts on \"flash\"", async () => {
  const send = line => execFileSync("docker", ["exec", "esp32-agent-qemu", "sh", "-c", `printf '%s\\n' ${line} > /tmp/in`]);
  const waitFor = async text => {
    await until(text, () => consoleLog().includes(text), 5);
  };
  send("reboot");
  await waitFor("unknown command, try: flash");
  send("flash");
  await waitFor("restarting in download mode");
});
