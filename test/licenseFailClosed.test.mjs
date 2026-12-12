// Sales must be closed whenever licence signing is not operational. Razorpay is stubbed: the point is that it is never called.
import { test, before } from "node:test";
import assert from "node:assert/strict";
import crypto from "node:crypto";

const rsa = crypto.generateKeyPairSync("rsa", { modulusLength: 2048 });
process.env.FIREBASE_SERVICE_ACCOUNT = JSON.stringify({ type: "service_account", project_id: "demo-bizzux", client_email: "t@demo-bizzux.iam.gserviceaccount.com", private_key: rsa.privateKey.export({ type: "pkcs8", format: "pem" }) });
process.env.RAZORPAY_KEY_ID = "rzp_test_stub"; process.env.RAZORPAY_KEY_SECRET = "stub_secret";
const ec = crypto.generateKeyPairSync("ec", { namedCurve: "P-256" });
const GOOD_PEM = ec.privateKey.export({ type: "pkcs8", format: "pem" });
const SECRET_FRAGMENT = GOOD_PEM.split("\n")[1].slice(0, 24);

let checkout, availability, L; const created = [];
const post = (body) => new Request("http://localhost/api/licenses/checkout", { method: "POST", headers: { "content-type": "application/json" }, body: JSON.stringify(body) });
const setKey = (v) => { if (v === undefined) delete process.env.LICENSE_SIGNING_PRIVATE_KEY; else process.env.LICENSE_SIGNING_PRIVATE_KEY = v; };
before(async () => {
  assert.ok(process.env.FIRESTORE_EMULATOR_HOST, "run through firebase emulators:exec so no live data is touched");
  L = await import("../lib/licensing.js");
  checkout = (await import("../app/api/licenses/checkout/route.js")).POST;
  availability = (await import("../app/api/licenses/availability/route.js")).GET;
  const rz = (await import("../lib/razorpay.js")).razorpay();
  rz.orders.create = async (o) => { created.push(o); return { id: "order_fc_" + created.length, amount: o.amount, currency: o.currency }; };
});

test("no signing key: checkout refuses with 503, creates no payment order, and says so kindly", async () => {
  setKey(undefined); delete process.env.LICENSE_SALES_PAUSED;
  const r = await checkout(post({ email: "a@example.com" }));
  const b = await r.json();
  assert.equal(r.status, 503); assert.equal(b.code, "sales_unavailable"); assert.match(b.error, /temporarily unavailable/i); assert.match(b.error, /not been charged/i);
  assert.equal(created.length, 0);
  const a = await (await availability()).json(); assert.deepEqual(Object.keys(a).sort(), ["message", "open"]); assert.equal(a.open, false);
});

test("unusable keys close sales too (garbage, wrong curve, RSA), and the reason is never leaked", async () => {
  for (const bad of ["not a pem", crypto.generateKeyPairSync("ec", { namedCurve: "P-384" }).privateKey.export({ type: "pkcs8", format: "pem" }), rsa.privateKey.export({ type: "pkcs8", format: "pem" })]) {
    setKey(bad);
    const r = await checkout(post({ email: "a@example.com" })); const text = JSON.stringify(await r.json());
    assert.equal(r.status, 503); assert.ok(!text.includes("PRIVATE")); assert.ok(!text.includes("P-384")); assert.ok(!text.includes("rsa"));
  }
  assert.equal(created.length, 0);
});

test("kill switch LICENSE_SALES_PAUSED=1 closes sales even with a good key", async () => {
  setKey(GOOD_PEM); process.env.LICENSE_SALES_PAUSED = "1";
  assert.equal((await checkout(post({ email: "a@example.com" }))).status, 503); assert.equal(created.length, 0);
  assert.equal((await (await availability()).json()).open, false);
  delete process.env.LICENSE_SALES_PAUSED;
});

test("good key (also with \\n-escaped PEM, as pasted into hosting dashboards): sales open, order is created at the list price", async () => {
  for (const form of [GOOD_PEM, GOOD_PEM.replace(/\n/g, "\\n")]) {
    setKey(form);
    assert.deepEqual(await (await availability()).json(), { open: true });
    const r = await checkout(post({ email: "ok@example.com" })); const b = await r.json();
    assert.equal(r.status, 200); assert.equal(b.amount, 199900);
  }
  assert.equal(created.length, 2);
});

test("no public endpoint can return the private key", async () => {
  setKey(GOOD_PEM);
  const pk = await import("../app/api/licenses/public-key/route.js");
  const res = [await (await pk.GET()).text(), await (await availability()).text(), await (await checkout(post({ email: "x@example.com" }))).text()];
  for (const t of res) { assert.ok(!t.includes("PRIVATE KEY")); assert.ok(!t.includes(SECRET_FRAGMENT)); }
  assert.ok(res[0].includes("PUBLIC KEY"));
  setKey(undefined);
});
