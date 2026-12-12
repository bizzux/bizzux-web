// Route-level checks for discount codes. The Razorpay client is stubbed, so no network and no keys are involved.
import { test, before } from "node:test";
import assert from "node:assert/strict";
import crypto from "node:crypto";

const rsa = crypto.generateKeyPairSync("rsa", { modulusLength: 2048 });
process.env.FIREBASE_SERVICE_ACCOUNT = JSON.stringify({ type: "service_account", project_id: "demo-bizzux", client_email: "t@demo-bizzux.iam.gserviceaccount.com", private_key: rsa.privateKey.export({ type: "pkcs8", format: "pem" }) });
process.env.RAZORPAY_KEY_ID = "rzp_test_stub"; process.env.RAZORPAY_KEY_SECRET = "stub_secret";
// Checkout now refuses to take orders unless licence signing works (fail closed), so these tests need a signing key too.
process.env.LICENSE_SIGNING_PRIVATE_KEY = crypto.generateKeyPairSync("ec", { namedCurve: "P-256" }).privateKey.export({ type: "pkcs8", format: "pem" });

let db, coupon, L; const created = [];
const post = (url, body) => new Request("http://localhost" + url, { method: "POST", headers: { "content-type": "application/json" }, body: JSON.stringify(body) });
before(async () => {
  assert.ok(process.env.FIRESTORE_EMULATOR_HOST, "run through firebase emulators:exec so no live data is touched");
  db = (await import("../lib/firebaseAdmin.js")).adminDb();
  L = await import("../lib/licensing.js");
  coupon = (await import("../app/api/licenses/coupon/route.js")).POST;
  // Replace the Razorpay SDK's order creation: record what the server asked for and hand back an order.
  const rz = (await import("../lib/razorpay.js")).razorpay();
  rz.orders.create = async (o) => { created.push(o); return { id: "order_stub_" + created.length, amount: o.amount, currency: o.currency }; };
});

test("coupon route: shows the discounted price; bad codes get one generic answer", async () => {
  await L.saveCoupon({ db, code: "ROUTE95", percentOff: 95 });
  const ok = await coupon(post("/api/licenses/coupon", { code: "route95" }));
  assert.equal(ok.status, 200); assert.deepEqual(await ok.json(), { code: "ROUTE95", percentOff: 95, listPrice: 199900, amount: 9995 });
  for (const code of ["NOPE123", "", "x y"]) { const r = await coupon(post("/api/licenses/coupon", { code })); assert.equal(r.status, 400); assert.equal((await r.json()).code, "bad_coupon"); }
});

test("checkout: the server charges the discounted amount, records the code, and ignores any amount the browser sends", async () => {
  let checkout;
  try { checkout = (await import("../app/api/licenses/checkout/route.js")).POST; } catch { assert.fail("checkout route failed to load"); }
  const plain = await checkout(post("/api/licenses/checkout", { email: "p@example.com", amount: 1 }));
  assert.equal(plain.status, 200); assert.equal((await plain.json()).amount, 199900); assert.equal(created.at(-1).amount, 199900);
  const disc = await checkout(post("/api/licenses/checkout", { email: "d@example.com", coupon: "route95", amount: 1 }));
  assert.equal(disc.status, 200); const body = await disc.json();
  assert.equal(body.amount, 9995); assert.equal(body.percentOff, 95); assert.equal(created.at(-1).amount, 9995); assert.equal(created.at(-1).notes.coupon, "ROUTE95");
  const order = (await db.doc("licenseOrders/" + body.orderId).get()).data();
  assert.equal(order.amountInPaise, 9995); assert.equal(order.listPriceInPaise, 199900); assert.equal(order.couponCode, "ROUTE95");
  const before = created.length;
  const bad = await checkout(post("/api/licenses/checkout", { email: "b@example.com", coupon: "NOPE123" }));
  assert.equal(bad.status, 400); assert.equal((await bad.json()).code, "bad_coupon"); assert.equal(created.length, before, "no Razorpay order is created for a bad code");
});
