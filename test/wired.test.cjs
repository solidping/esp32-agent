// Sets a wired board up in QEMU (see run.sh): everything is the firmware of the real one, but the Ethernet chip.
const assert = require("node:assert/strict");
const { execFileSync } = require("node:child_process");
const dgram = require("node:dgram");
const http = require("node:http");
const { test, before, after } = require("node:test");
const { chromium } = require("playwright");

const CONTAINER = "esp32-agent-qemu-eth";
const PORT = 8072;
const BOARD = `http://solidping.local:${PORT}`;
const SERVER = "http://10.0.2.2:4091"; // this machine, seen from QEMU
const SHOTS = process.env.SCREENSHOTS;

let browser, page, server;
const enrollments = [];

const shot = async name => SHOTS && page.screenshot({ path: `${SHOTS}/wired-${name}.png`, fullPage: true });
const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));
const consoleLog = () => execFileSync("docker", ["logs", CONTAINER], { encoding: "utf8", stdio: ["ignore", "pipe", "ignore"] });
const typeOnConsole = line => execFileSync("docker", ["exec", CONTAINER, "sh", "-c", `printf '%s\\n' ${line} > /tmp/in`]);

async function until(what, done, seconds = 30) {
  for (let i = 0; i < seconds * 5; i++) {
    if (await done()) return;
    await sleep(200);
  }
  assert.fail(what);
}

// fetch does not let a test choose the Host header.
function ask(path, { host = "solidping.local", method = "GET", headers = {}, body = "" } = {}) {
  return new Promise((resolve, reject) => {
    const request = http.request({ host: "127.0.0.1", port: PORT, path, method, timeout: 3000, agent: false,
      headers: { Host: host, "Content-Length": Buffer.byteLength(body), ...headers } }, async response => {
      let text = "";
      for await (const chunk of response) text += chunk;
      resolve({ status: response.statusCode, headers: response.headers, text });
    });
    request.on("error", reject).on("timeout", () => request.destroy(new Error("timeout"))).end(body);
  });
}

const status = async () => JSON.parse((await ask("/api/status")).text);
// False when the board does not answer: it may restart between two requests, or during one.
const shows = wanted => status().then(shown => Object.entries(wanted).every(([name, value]) => shown[name] === value), () => false);
const answers = () => ask("/api/status").then(({ status }) => status === 200, () => false);

before(async () => {
  server = http.createServer(async (req, res) => {
    let body = "";
    for await (const chunk of req) body += chunk;
    if (req.url === "/api/mgmt/version") return res.end(JSON.stringify({ version: "0.71.0" }));
    if (req.url === "/api/v1/agent/enroll-device") {
      enrollments.push(JSON.parse(body));
      return res.writeHead(202, { "Content-Type": "application/json" }).end('{"status":"pending"}');
    }
    res.writeHead(404).end();
  }).listen(4091);
  await until("the board does not answer", answers, 60);
  // The browser finds solidping.local at the forwarded port, and SolidPing at the address the board knows it by.
  browser = await chromium.launch({ args: ["--host-resolver-rules=MAP solidping.local 127.0.0.1"] });
  page = await browser.newPage({ viewport: { width: 375, height: 760 }, deviceScaleFactor: 2 });
});

after(async () => {
  await browser?.close();
  server?.close();
  server?.closeAllConnections();
});

test("the console says where the setup page is", async () => {
  await until("no address on the console", () => /Open +http:\/\/solidping\.local or http:\/\/10\.0\.2\.15\n/.test(consoleLog().replaceAll("\r", "")));
});

test("solidping.local is the address of the board", async () => {
  const query = Buffer.from("123400000001000000000000" + "09" + Buffer.from("solidping").toString("hex") + "05" + Buffer.from("local").toString("hex") + "0000010001", "hex");
  const socket = dgram.createSocket("udp4");
  const answer = await new Promise((resolve, reject) => {
    socket.on("message", resolve).send(query, 5454, "127.0.0.1");
    setTimeout(() => reject(new Error("no answer")), 5000).unref();
  }).finally(() => socket.close());
  assert.equal(answer.readUInt16BE(0), 0x1234);
  assert.deepEqual([...answer.subarray(-4)], [10, 0, 2, 15]);
});

test("the page only answers to the names of the board", async () => {
  const { name } = await status();
  assert.match(name, /^solidping-agent-qemu-eth-[0-9a-f]{4}$/);
  for (const host of ["10.0.2.15", "SolidPing.local:80", name]) assert.equal((await ask("/", { host })).status, 200, host);
  for (const host of ["acme.com", "10.0.2.150", "solidping.local.acme.com", `${name}.acme.com`, "", "x".repeat(200)]) {
    for (const path of ["/", "/api/status", "/api/networks", "/other"]) assert.equal((await ask(path, { host })).status, 403, host + path);
    assert.equal((await ask("/api/setup", { host, method: "POST", headers: { "X-Setup": "1" } })).status, 403, host);
  }
  assert.equal((await ask("/api/setup", { method: "POST" })).status, 403, "not from the page");
  const other = await ask("/other");
  assert.deepEqual([other.status, other.headers.location], [302, "/"]);
});

test("the page asks for no network", async () => {
  await page.goto(BOARD);
  await page.getByRole("heading", { name: "Connect this device" }).waitFor();
  assert.ok(await page.getByText("Wi-Fi network", { exact: true }).isHidden());
  assert.ok(await page.getByLabel("Wi-Fi password").isHidden());
  assert.doesNotMatch(await page.locator("main").innerText(), /Wi-Fi|hotspot|phone/i);
  await shot("1-form");

  await page.getByLabel("SolidPing server").fill("http://10.0.2.2:4092");
  await page.getByRole("button", { name: "Connect" }).click();
  await page.getByText("The network works, but no SolidPing server answers at http://10.0.2.2:4092").waitFor({ timeout: 30000 });
  assert.equal((await status()).savedSsid, "", "nothing is saved before everything works");
});

test("the board is approved in the same browser", async () => {
  await page.getByLabel("SolidPing server").fill(SERVER);
  await page.getByRole("button", { name: "Connect" }).click();
  await page.getByRole("heading", { name: "Approve this device" }).waitFor({ timeout: 30000 });
  await page.getByText(`It is on your network and reaches SolidPing 0.71.0 at ${SERVER}.`).waitFor();
  assert.doesNotMatch(await page.locator("main").innerText(), /Wi-Fi|hotspot|phone|Ethernet/i);
  await shot("2-approve");
  const code = await page.getByLabel("Device code").textContent();
  await until("the board asks for its approval", () => enrollments.length > 0);
  assert.equal(enrollments[0].device, "QEMU, wired");

  await page.route(`${SERVER}/**`, route => route.fulfill({ body: "SolidPing" }));
  await page.getByRole("button", { name: "Open SolidPing" }).click();
  await page.waitForURL(`${SERVER}/d/agent?code=${code}`);
  await until("the page stays open", async () => !(await answers()));
});

test("the page opens again from the console, after a restart too", async () => {
  execFileSync("docker", ["restart", "-t", "0", CONTAINER]);
  const asked = enrollments.length;
  await until("the board does not connect by itself", () => enrollments.length > asked, 60);
  assert.ok(!(await answers()), "a board that is set up keeps its page closed");
  typeOnConsole("setup");
  await until("the page does not open with the settings", () => shows({ serverUrl: SERVER }));
  typeOnConsole("erase");
  await until("the board keeps its settings", () => shows({ savedSsid: "" }), 60);
});
