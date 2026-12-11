// Run with: npm run test:licensing   (needs Java; starts the Firestore emulator)
import { test, before } from "node:test";
import assert from "node:assert/strict";
import crypto from "node:crypto";
import { initializeApp } from "firebase-admin/app";
import { getFirestore } from "firebase-admin/firestore";
import {
  normalizeKey, signLicenseToken, verifyLicenseToken, issueLicense, activateDevice, deactivateDevice,
  markPaymentRefunded, LicenseError, LICENSE_RULES,
} from "../lib/licensing.js";

let db, priv, pub;
const dev = (n) => crypto.createHash("sha256").update("pc" + n).digest("hex").slice(0, 32);
let seq = 0;
const newPayment = () => `pay_test_${Date.now()}_${++seq}`;
const mint = (email = "buyer@example.com") => issueLicense({ db, email, orderId: "order_x", paymentId: newPayment() });

before(() => {
  assert.ok(process.env.FIRESTORE_EMULATOR_HOST, "run through firebase emulators:exec so no live data is touched");
  db = getFirestore(initializeApp({ projectId: "demo-bizzux" }, "licensing-test"));
  const kp = crypto.generateKeyPairSync("ec", { namedCurve: "P-256" });
  priv = kp.privateKey.export({ type: "pkcs8", format: "pem" });
  pub = kp.publicKey.export({ type: "spki", format: "pem" });
});

const rejects = (p, status, code) => assert.rejects(p, (e) => e instanceof LicenseError && e.status === status && e.code === code, `expected ${status} ${code}`);

test("normalizeKey accepts typed variants and rejects junk", () => {
  assert.equal(normalizeKey("bsr-abcd-efgh-jkmn-pqrs"), "BSR-ABCD-EFGH-JKMN-PQRS");
  assert.equal(normalizeKey(" BSR ABCD EFGH JKMN PQRS "), "BSR-ABCD-EFGH-JKMN-PQRS");
  assert.equal(normalizeKey("BSRABCDEFGHJKMNPQRS"), "BSR-ABCD-EFGH-JKMN-PQRS");
  for (const bad of ["", null, "BSR-ABCD", "XYZ-ABCD-EFGH-JKMN-PQRS", "BSR-ABCD-EFGH-JKMN-PQR0", "BSR-ABCD-EFGH-JKMN-PQRSX"]) assert.equal(normalizeKey(bad), null, String(bad));
});

test("tokens verify with the right key and fail when tampered or checked with another key", () => {
  const t = signLicenseToken({ v: 1, k: "BSR-AAAA-BBBB-CCCC-DDDD", exp: 123 }, priv);
  assert.deepEqual(verifyLicenseToken(t, pub), { v: 1, k: "BSR-AAAA-BBBB-CCCC-DDDD", exp: 123 });
  const [h, body, sig] = t.split(".");
  const forged = Buffer.from(JSON.stringify({ v: 1, k: "BSR-AAAA-BBBB-CCCC-DDDD", exp: 999999999999 })).toString("base64url");
  assert.equal(verifyLicenseToken(`${h}.${forged}.${sig}`, pub), null);
  const other = crypto.generateKeyPairSync("ec", { namedCurve: "P-256" }).publicKey.export({ type: "spki", format: "pem" });
  assert.equal(verifyLicenseToken(t, other), null);
  assert.equal(verifyLicenseToken("garbage", pub), null);
});

test("issueLicense creates an active key and is idempotent per payment", async () => {
  const paymentId = newPayment();
  const a = await issueLicense({ db, email: " Buyer@Example.com ", orderId: "o1", paymentId });
  assert.equal(a.created, true);
  assert.match(a.key, /^BSR-[A-Z2-9]{4}-[A-Z2-9]{4}-[A-Z2-9]{4}-[A-Z2-9]{4}$/);
  const doc = (await db.doc("licenses/" + a.key).get()).data();
  assert.equal(doc.email, "buyer@example.com"); assert.equal(doc.status, "active"); assert.equal(doc.maxDevices, LICENSE_RULES.maxDevices); assert.equal(doc.paymentId, paymentId);
  const again = await issueLicense({ db, email: "buyer@example.com", orderId: "o1", paymentId });
  assert.equal(again.created, false); assert.equal(again.key, a.key);
  const other = await issueLicense({ db, email: "buyer@example.com", orderId: "o2", paymentId: newPayment() });
  assert.notEqual(other.key, a.key);
});

test("issueLicense rejects bad input", async () => {
  await rejects(issueLicense({ db, email: "nope", paymentId: newPayment() }), 400, "bad_email");
  await rejects(issueLicense({ db, email: "a@b.co", productId: "nothing", paymentId: newPayment() }), 400, "bad_product");
});

test("concurrent issuing for the same payment creates exactly one licence", async () => {
  const paymentId = newPayment();
  const results = await Promise.all(Array.from({ length: 5 }, () => issueLicense({ db, email: "race@example.com", orderId: "r", paymentId })));
  assert.equal(new Set(results.map((r) => r.key)).size, 1);
  assert.equal(results.filter((r) => r.created).length, 1);
  const n = (await db.collection("licenses").where("paymentId", "==", paymentId).get()).size;
  assert.equal(n, 1);
});

test("activation returns a verifiable token bound to the PC and valid for 30 days", async () => {
  const { key } = await mint();
  const now = new Date("2030-01-01T00:00:00Z");
  const r = await activateDevice({ db, key: key.toLowerCase(), deviceId: dev(1), deviceName: "Office PC", appVersion: "0.1.0", privateKeyPem: priv, now });
  const p = verifyLicenseToken(r.token, pub);
  assert.equal(p.k, key); assert.equal(p.d, dev(1)); assert.equal(p.p, "screen-recorder"); assert.equal(p.e, "buyer@example.com");
  assert.equal(p.exp - p.iat, LICENSE_RULES.tokenTtlDays * 86400); assert.equal(p.iat, Math.floor(now.getTime() / 1000));
  assert.equal(r.devicesUsed, 1); assert.equal(r.maxDevices, 2);
});

test("a key works on two PCs, the third is refused with the list, deactivating frees a slot", async () => {
  const { key } = await mint();
  const go = (n) => activateDevice({ db, key, deviceId: dev(n), deviceName: `PC ${n}`, appVersion: "0.1.0", privateKeyPem: priv });
  await go(1); await go(2);
  await assert.rejects(go(3), (e) => e.status === 409 && e.code === "device_limit" && e.extra.devices.length === 2 && e.extra.devices.some((d) => d.id === dev(1) && d.name === "PC 1"));
  const again = await go(1);                       // check-in from an already-registered PC must not use a new slot
  assert.equal(again.devicesUsed, 2);
  await deactivateDevice({ db, key, deviceId: dev(2) });
  assert.equal((await go(3)).devicesUsed, 2);
  await assert.rejects(go(2), (e) => e.code === "device_limit");
});

test("unknown, malformed, revoked and refunded keys are refused", async () => {
  const args = { db, deviceId: dev(1), deviceName: "x", appVersion: "1", privateKeyPem: priv };
  await rejects(activateDevice({ ...args, key: "BSR-AAAA-BBBB-CCCC-DDDD" }), 404, "invalid_key");
  await rejects(activateDevice({ ...args, key: "hello" }), 400, "invalid_key");
  const { key } = await mint();
  await rejects(activateDevice({ ...args, key, deviceId: "short" }), 400, "bad_device");
  await db.doc("licenses/" + key).update({ status: "revoked" });
  await rejects(activateDevice({ ...args, key }), 403, "revoked");
  const paid = await mint();
  assert.equal(await markPaymentRefunded({ db, paymentId: (await db.doc("licenses/" + paid.key).get()).data().paymentId }), true);
  await rejects(activateDevice({ ...args, key: paid.key }), 403, "refunded");
  assert.equal(await markPaymentRefunded({ db, paymentId: "pay_does_not_exist" }), false);
});

test("a revoked key can be switched back on and works again", async () => {
  const { key } = await mint();
  await db.doc("licenses/" + key).update({ status: "revoked" });
  await db.doc("licenses/" + key).update({ status: "active" });
  const r = await activateDevice({ db, key, deviceId: dev(7), deviceName: "Back", appVersion: "1", privateKeyPem: priv });
  assert.ok(verifyLicenseToken(r.token, pub));
});

test("concurrent first activations never exceed the device limit", async () => {
  const { key } = await mint();
  const results = await Promise.allSettled([1, 2, 3, 4, 5].map((n) => activateDevice({ db, key, deviceId: dev(n), deviceName: `P${n}`, appVersion: "1", privateKeyPem: priv })));
  assert.equal(results.filter((r) => r.status === "fulfilled").length, 2);
  const used = Object.keys((await db.doc("licenses/" + key).get()).data().devices).length;
  assert.equal(used, 2);
});
