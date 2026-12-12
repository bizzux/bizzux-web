// Run with: npm run test:licensing   (Firestore emulator only; no network, no live keys)
import { test, before } from "node:test";
import assert from "node:assert/strict";

import crypto from "node:crypto";
const rsa = crypto.generateKeyPairSync("rsa", { modulusLength: 2048 });
process.env.FIREBASE_SERVICE_ACCOUNT = JSON.stringify({ type: "service_account", project_id: "demo-bizzux", client_email: "t@demo-bizzux.iam.gserviceaccount.com", private_key: rsa.privateKey.export({ type: "pkcs8", format: "pem" }) });
let db, L;
const LIST = 199900;
before(async () => {
  assert.ok(process.env.FIRESTORE_EMULATOR_HOST, "run through firebase emulators:exec so no live data is touched");
  db = (await import("../lib/firebaseAdmin.js")).adminDb();
  L = await import("../lib/licensing.js");
});
const rejects = (p) => assert.rejects(p, (e) => e.code === "bad_coupon" && e.status === 400);
let n = 0;
const uniq = (p) => `${p}${Date.now().toString(36).toUpperCase()}${++n}`;

test("price maths: percentages round to whole paise and never go below Rs 1", () => {
  assert.equal(L.discountedAmount(LIST, 95), 9995);
  assert.equal(L.discountedAmount(LIST, 50), 99950);
  assert.equal(L.discountedAmount(LIST, 10), 179910);
  assert.equal(L.discountedAmount(100, 99), 100);
  assert.equal(L.discountedAmount(LIST, 99), 1999);
});

test("code names: case, spaces and junk", () => {
  assert.equal(L.normalizeCoupon("  test95 "), "TEST95");
  assert.equal(L.normalizeCoupon("a-b_c"), "A-B_C");
  for (const bad of ["", "ab", "has space", "x".repeat(25), "semi;colon", null, undefined, 5]) assert.equal(L.normalizeCoupon(bad), null);
});

test("saveCoupon validates input and keeps the use count when a code is edited", async () => {
  const code = uniq("SAVE");
  for (const pct of [0, 100, 1.5, "abc", -5]) await assert.rejects(L.saveCoupon({ db, code, percentOff: pct }), (e) => e.code === "bad_percent");
  await assert.rejects(L.saveCoupon({ db, code: "no", percentOff: 50 }), (e) => e.code === "bad_code");
  await assert.rejects(L.saveCoupon({ db, code, percentOff: 50, maxUses: 0 }), (e) => e.code === "bad_max_uses");
  await assert.rejects(L.saveCoupon({ db, code, percentOff: 50, expiresAt: "not a date" }), (e) => e.code === "bad_expiry");
  await L.saveCoupon({ db, code, percentOff: 50 });
  await db.doc("licenseCoupons/" + code).update({ usedCount: 3 });
  await L.saveCoupon({ db, code, percentOff: 60, maxUses: 10 });
  const d = (await db.doc("licenseCoupons/" + code).get()).data();
  assert.equal(d.percentOff, 60); assert.equal(d.usedCount, 3); assert.equal(d.maxUses, 10);
});

test("resolveCoupon: good codes work in any case; unknown, off, expired and used-up codes all fail the same way", async () => {
  const code = uniq("GOOD");
  await L.saveCoupon({ db, code, percentOff: 95 });
  const r = await L.resolveCoupon({ db, code: code.toLowerCase(), listPaise: LIST });
  assert.deepEqual(r, { code, percentOff: 95, listPriceInPaise: LIST, amountInPaise: 9995 });
  await rejects(L.resolveCoupon({ db, code: "NOSUCHCODE", listPaise: LIST }));
  await rejects(L.resolveCoupon({ db, code: "", listPaise: LIST }));
  await rejects(L.resolveCoupon({ db, code: "bad code!", listPaise: LIST }));
  const off = uniq("OFF"); await L.saveCoupon({ db, code: off, percentOff: 50, active: false });
  await rejects(L.resolveCoupon({ db, code: off, listPaise: LIST }));
  const old = uniq("OLD"); await L.saveCoupon({ db, code: old, percentOff: 50, expiresAt: new Date(Date.now() - 86400000) });
  await rejects(L.resolveCoupon({ db, code: old, listPaise: LIST }));
  const used = uniq("USED"); await L.saveCoupon({ db, code: used, percentOff: 50, maxUses: 2 });
  await db.doc("licenseCoupons/" + used).update({ usedCount: 2 });
  await rejects(L.resolveCoupon({ db, code: used, listPaise: LIST }));
  const future = uniq("FUT"); await L.saveCoupon({ db, code: future, percentOff: 50, expiresAt: new Date(Date.now() + 86400000) });
  assert.equal((await L.resolveCoupon({ db, code: future, listPaise: LIST })).amountInPaise, 99950);
});

test("a use is counted once when the licence is issued, never twice for the same payment, and never for plain orders", async () => {
  const code = uniq("USE"); await L.saveCoupon({ db, code, percentOff: 95, maxUses: 5 });
  const mkOrder = async (withCode) => { const id = uniq("order_c"); await db.doc("licenseOrders/" + id).set({ orderId: id, email: "c@example.com", productId: "screen-recorder", amountInPaise: withCode ? 9995 : LIST, listPriceInPaise: LIST, ...(withCode ? { couponCode: code, percentOff: 95 } : {}) }); return id; };
  const o1 = await mkOrder(true), p1 = uniq("pay_c");
  const a = await L.issueLicense({ db, email: "c@example.com", orderId: o1, paymentId: p1 });
  const again = await L.issueLicense({ db, email: "c@example.com", orderId: o1, paymentId: p1 });
  assert.equal(again.key, a.key); assert.equal(again.created, false);
  assert.equal((await db.doc("licenseCoupons/" + code).get()).data().usedCount, 1);
  const lic = (await db.doc("licenses/" + a.key).get()).data();
  assert.equal(lic.couponCode, code); assert.equal(lic.paidAmountInPaise, 9995); assert.equal(lic.listPriceInPaise, LIST); assert.equal(lic.percentOff, 95);
  const o2 = await mkOrder(false);
  await L.issueLicense({ db, email: "c@example.com", orderId: o2, paymentId: uniq("pay_c") });
  assert.equal((await db.doc("licenseCoupons/" + code).get()).data().usedCount, 1);
  // two payments at once on a 1-use code each get a licence (a paid order is never refused) and both are counted
  const o3 = await mkOrder(true), o4 = await mkOrder(true);
  await Promise.all([L.issueLicense({ db, email: "c@example.com", orderId: o3, paymentId: uniq("pay_c") }), L.issueLicense({ db, email: "c@example.com", orderId: o4, paymentId: uniq("pay_c") })]);
  assert.equal((await db.doc("licenseCoupons/" + code).get()).data().usedCount, 3);
});
