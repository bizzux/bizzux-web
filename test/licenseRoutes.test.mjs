// Run with: npm run test:licensing   (routes are exercised in-process against the Firestore emulator; no network, no live keys)
import { test, before } from "node:test";
import assert from "node:assert/strict";
import crypto from "node:crypto";

const RZP_SECRET = "test_key_secret", WEBHOOK_SECRET = "test_webhook_secret";
const ec = crypto.generateKeyPairSync("ec", { namedCurve: "P-256" });
const rsa = crypto.generateKeyPairSync("rsa", { modulusLength: 2048 });
process.env.FIREBASE_SERVICE_ACCOUNT = JSON.stringify({ type: "service_account", project_id: "demo-bizzux", client_email: "t@demo-bizzux.iam.gserviceaccount.com", private_key: rsa.privateKey.export({ type: "pkcs8", format: "pem" }) });
process.env.RAZORPAY_KEY_SECRET = RZP_SECRET;
process.env.RAZORPAY_WEBHOOK_SECRET = WEBHOOK_SECRET;
process.env.LICENSE_SIGNING_PRIVATE_KEY = ec.privateKey.export({ type: "pkcs8", format: "pem" });
delete process.env.RESEND_API_KEY;

let db, verify, activate, deactivate, webhook, resend, publicKey, lic;
const post = (url, body, headers = {}) => new Request("http://localhost" + url, { method: "POST", headers: { "content-type": "application/json", ...headers }, body: typeof body === "string" ? body : JSON.stringify(body) });
const sign = (order, pay) => crypto.createHmac("sha256", RZP_SECRET).update(`${order}|${pay}`).digest("hex");
let n = 0;
async function newOrder(email = "route@example.com") {
  const id = `order_t${Date.now()}_${++n}`;
  await db.doc("licenseOrders/" + id).set({ orderId: id, email, productId: "screen-recorder", amountInPaise: 199900, status: "created" });
  return id;
}
const hook = (event, secret = WEBHOOK_SECRET) => { const raw = JSON.stringify(event); return post("/api/webhooks/razorpay", raw, { "x-razorpay-signature": crypto.createHmac("sha256", secret).update(raw).digest("hex") }); };
const capturedEvent = (orderId, paymentId, name = "payment.captured") => ({ event: name, payload: { payment: { entity: { id: paymentId, order_id: orderId, amount: 199900, notes: { kind: "desktop-license" } } } } });
const dev = (i) => crypto.createHash("sha256").update("routepc" + i).digest("hex").slice(0, 32);

before(async () => {
  assert.ok(process.env.FIRESTORE_EMULATOR_HOST, "run through firebase emulators:exec so no live data is touched");
  db = (await import("../lib/firebaseAdmin.js")).adminDb();
  verify = (await import("../app/api/licenses/verify/route.js")).POST;
  activate = (await import("../app/api/licenses/activate/route.js")).POST;
  deactivate = (await import("../app/api/licenses/deactivate/route.js")).POST;
  resend = (await import("../app/api/licenses/resend/route.js")).POST;
  publicKey = (await import("../app/api/licenses/public-key/route.js")).GET;
  webhook = (await import("../app/api/webhooks/razorpay/route.js")).POST;
  lic = await import("../lib/licensing.js");
});

test("verify: a genuine payment gets a key, replays get the same key, forged or unknown payments get nothing", async () => {
  const orderId = await newOrder(), paymentId = `pay_v${Date.now()}`;
  const ok = await verify(post("/api/licenses/verify", { razorpay_order_id: orderId, razorpay_payment_id: paymentId, razorpay_signature: sign(orderId, paymentId) }));
  assert.equal(ok.status, 200); const body = await ok.json();
  assert.match(body.key, /^BSR-/); assert.equal(body.email, "route@example.com"); assert.equal(body.emailed, false);
  assert.equal((await db.doc("licenseOrders/" + orderId).get()).data().status, "paid");
  const replay = await (await verify(post("/api/licenses/verify", { razorpay_order_id: orderId, razorpay_payment_id: paymentId, razorpay_signature: sign(orderId, paymentId) }))).json();
  assert.equal(replay.key, body.key);

  const forged = await verify(post("/api/licenses/verify", { razorpay_order_id: orderId, razorpay_payment_id: "pay_other", razorpay_signature: sign(orderId, paymentId) }));
  assert.equal(forged.status, 400); assert.equal((await forged.json()).code, "bad_signature");
  const unknown = await verify(post("/api/licenses/verify", { razorpay_order_id: "order_nope", razorpay_payment_id: "pay_1", razorpay_signature: sign("order_nope", "pay_1") }));
  assert.equal(unknown.status, 404);
  const missing = await verify(post("/api/licenses/verify", { razorpay_order_id: orderId }));
  assert.equal(missing.status, 400);
  const garbage = await verify(post("/api/licenses/verify", "not json"));
  assert.equal(garbage.status, 400);
});

test("webhook then browser verify (or the other way round) issue ONE key for one payment", async () => {
  const orderId = await newOrder("both@example.com"), paymentId = `pay_w${Date.now()}`;
  const w = await webhook(hook(capturedEvent(orderId, paymentId)));
  assert.equal(w.status, 200);
  const v = await (await verify(post("/api/licenses/verify", { razorpay_order_id: orderId, razorpay_payment_id: paymentId, razorpay_signature: sign(orderId, paymentId) }))).json();
  const w2 = await webhook(hook(capturedEvent(orderId, paymentId, "order.paid")));
  assert.equal(w2.status, 200);
  const rows = await db.collection("licenses").where("paymentId", "==", paymentId).get();
  assert.equal(rows.size, 1); assert.equal(rows.docs[0].id, v.key);
});

test("webhook: bad signature rejected; subscription payments and unknown orders are ignored", async () => {
  assert.equal((await webhook(hook(capturedEvent("o", "p"), "wrong_secret"))).status, 400);
  const before = (await db.collection("licenses").get()).size;
  const sub = await webhook(hook({ event: "payment.captured", payload: { payment: { entity: { id: "pay_sub", order_id: "order_sub", notes: { uid: "u1" } } } } }));
  assert.equal(sub.status, 200);
  const ghost = await webhook(hook(capturedEvent("order_ghost", "pay_ghost")));
  assert.equal(ghost.status, 200);
  assert.equal((await db.collection("licenses").get()).size, before);
});

test("webhook: a full refund switches the key off, a partial refund does not", async () => {
  const mk = async () => { const o = await newOrder("refund@example.com"), p = `pay_r${Date.now()}_${++n}`; await webhook(hook(capturedEvent(o, p))); return { o, p }; };
  const full = await mk(), part = await mk();
  const refundEvent = (p, refunded) => ({ event: "refund.processed", payload: { refund: { entity: { id: "rfnd_1", payment_id: p, amount: refunded } }, payment: { entity: { id: p, amount: 199900, amount_refunded: refunded } } } });
  await webhook(hook(refundEvent(part.p, 10000)));
  await webhook(hook(refundEvent(full.p, 199900)));
  const status = async (p) => (await db.collection("licenses").where("paymentId", "==", p).get()).docs[0].data().status;
  assert.equal(await status(part.p), "active"); assert.equal(await status(full.p), "refunded");
});

test("activate / deactivate routes: tokens verify with the public key, errors carry codes", async () => {
  const orderId = await newOrder("act@example.com"), paymentId = `pay_a${Date.now()}`;
  const { key } = await (await verify(post("/api/licenses/verify", { razorpay_order_id: orderId, razorpay_payment_id: paymentId, razorpay_signature: sign(orderId, paymentId) }))).json();
  const pub = (await (await publicKey()).json()).publicKey;
  const act = async (i, k = key) => activate(post("/api/licenses/activate", { key: k, deviceId: dev(i), deviceName: `PC ${i}`, appVersion: "0.1.0" }));
  const a = await act(1); assert.equal(a.status, 200);
  const claims = lic.verifyLicenseToken((await a.json()).token, pub); assert.equal(claims.k, key); assert.equal(claims.d, dev(1));
  assert.equal((await act(2)).status, 200);
  const third = await act(3); assert.equal(third.status, 409); const tb = await third.json(); assert.equal(tb.code, "device_limit"); assert.equal(tb.devices.length, 2);
  assert.equal((await deactivate(post("/api/licenses/deactivate", { key, deviceId: dev(2) }))).status, 200);
  assert.equal((await act(3)).status, 200);
  assert.equal((await act(1, "BSR-AAAA-BBBB-CCCC-DDDD")).status, 404);
  assert.equal((await activate(post("/api/licenses/activate", "{}"))).status, 400);
});

test("resend always answers the same and never reveals whether an email has a licence", async () => {
  const a = await (await resend(post("/api/licenses/resend", { email: "nobody@example.com" }))).json();
  const b = await (await resend(post("/api/licenses/resend", { email: "act@example.com" }))).json();
  const c = await (await resend(post("/api/licenses/resend", { email: "not an email" }))).json();
  assert.deepEqual(a, b); assert.deepEqual(b, c);
});
