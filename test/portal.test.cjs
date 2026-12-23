// Drives the setup page of the firmware running in QEMU (see run.sh). The radio is faked by
// main/wifi_fake.c, the rest is the real firmware.
const assert = require("node:assert/strict");
const { execFileSync } = require("node:child_process");
const http = require("node:http");
const { test, before, after } = require("node:test");
const { chromium } = require("playwright");

const BOARD = "http://127.0.0.1:8071";
const SERVER = "http://10.0.2.2:4071"; // this machine, seen from QEMU
const PASSWORD = 'p@ss +&=%"é';
const CAFE = 'Café "<b>&amp;\\';
const SHOTS = process.env.SCREENSHOTS;

let browser, page, server;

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

const shot = async name => SHOTS && page.screenshot({ path: `${SHOTS}/${name}.png`, fullPage: true });

before(async () => {
  server = http.createServer((req, res) => {
    if (req.url !== "/api/mgmt/version") return res.writeHead(404).end();
    res.setHeader("Content-Type", "application/json");
    res.end(JSON.stringify({ version: "0.71.0", commit: "abc" }));
  }).listen(4071);
  await waitForBoard();
  browser = await chromium.launch();
  page = await browser.newPage({ viewport: { width: 375, height: 760 }, deviceScaleFactor: 2 });
});

after(async () => {
  await browser?.close();
  server?.close();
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

test("a good setup shows the device code and survives a restart", async () => {
  await fill({ network: CAFE, password: PASSWORD, url: SERVER + "/" });
  await page.getByText(`Joining “${CAFE}”`).waitFor();
  await shot("3-progress");
  await page.getByRole("heading", { name: "Device connected" }).waitFor();
  await page.getByText(`reaches SolidPing 0.71.0 at ${SERVER}.`).waitFor();
  const code = await page.getByLabel("Device code").textContent();
  assert.match(code, /^[0-9A-HJKMNP-TV-Z]{4}-[0-9A-HJKMNP-TV-Z]{4}$/);
  await shot("4-done");

  const saved = await status();
  assert.equal(saved.savedSsid, CAFE);
  assert.equal(saved.serverUrl, SERVER);

  await page.getByRole("button", { name: "Finish" }).click();
  await page.getByRole("heading", { name: "Setup finished" }).waitFor();
  await new Promise(resolve => setTimeout(resolve, 4000));
  await assert.rejects(fetch(`${BOARD}/api/status`, { signal: AbortSignal.timeout(2000) }), "the page is closed");

  const bootLogs = () => execFileSync("docker", ["logs", "esp32-agent-qemu"], { encoding: "utf8", stdio: ["ignore", "pipe", "ignore"] })
    .match(/device code \S{9}/g) ?? [];
  execFileSync("docker", ["restart", "-t", "0", "esp32-agent-qemu"]);
  for (let i = 0; i < 40 && bootLogs().length < 2; i++) await new Promise(resolve => setTimeout(resolve, 500));
  assert.deepEqual(bootLogs(), [`device code ${code}`, `device code ${code}`]);
  await assert.rejects(fetch(`${BOARD}/api/status`, { signal: AbortSignal.timeout(2000) }),
    "a board that is set up opens no hotspot");
});

test("the console refuses an unknown command and restarts on \"flash\"", async () => {
  const send = line => execFileSync("docker", ["exec", "esp32-agent-qemu", "sh", "-c", `printf '%s\\n' ${line} > /tmp/in`]);
  const logs = () => execFileSync("docker", ["logs", "esp32-agent-qemu"], { encoding: "utf8", stdio: ["ignore", "pipe", "ignore"] });
  const waitFor = async text => {
    for (let i = 0; i < 20 && !logs().includes(text); i++) await new Promise(resolve => setTimeout(resolve, 250));
    assert.ok(logs().includes(text), text);
  };
  send("reboot");
  await waitFor("unknown command, try: flash");
  send("flash");
  await waitFor("restarting in download mode");
});
