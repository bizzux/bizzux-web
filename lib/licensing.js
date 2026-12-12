// SERVER ONLY — core of the one-time-purchase desktop licence system (Bizzux Screen Recorder).
//
// Everything here takes the Firestore instance as a parameter (`db`) so it can be tested against the
// emulator; the API routes under app/api/licenses/ are thin wrappers that pass adminDb().
//
// Data model (collections):
//   licenses/{KEY}            { key, productId, email, status: "active"|"revoked"|"refunded", source,
//                               orderId?, paymentId?, maxDevices, devices: { [deviceId]: {name, firstSeen, lastSeen, appVersion} },
//                               createdAt }            (the doc shape lib/licenses.js + the admin panel already use)
//   licensePayments/{paymentId} { key }                — makes issuing idempotent per Razorpay payment
//   licenseOrders/{orderId}     { email, productId, amountInPaise, status, createdAt }  — created at checkout
//
// Activation hands the app a signed token (ES256). The app verifies it offline with the public key
// compiled into it, so a PC that is offline keeps working until the token expires; it asks for a fresh
// token regularly, which is also how a revoked/refunded key stops working.
import crypto from "crypto";
import { FieldValue } from "firebase-admin/firestore";
import { PRODUCTS, generateLicenseKey } from "./licenses";

export const LICENSE_RULES = {
  maxDevices: 2,
  tokenTtlDays: 30,      // how long one token is valid without contacting the server
  updatesMajor: 1,       // "lifetime" means every 1.x release
};

const DAY_MS = 24 * 60 * 60 * 1000;
const KEY_RE = /^BSR-[A-Z2-9]{4}-[A-Z2-9]{4}-[A-Z2-9]{4}-[A-Z2-9]{4}$/;
const DEVICE_RE = /^[a-f0-9]{32,64}$/;

export class LicenseError extends Error {
  constructor(status, code, message, extra = {}) {
    super(message);
    this.status = status;
    this.code = code;
    this.extra = extra;
  }
}

// Accepts what people actually type or paste: any case, spaces, missing dashes.
export function normalizeKey(input) {
  const raw = String(input || "").toUpperCase().replace(/[^A-Z0-9]/g, "");
  if (raw.length !== 19 || !raw.startsWith("BSR")) return null;
  const body = raw.slice(3);
  const key = `BSR-${body.slice(0, 4)}-${body.slice(4, 8)}-${body.slice(8, 12)}-${body.slice(12, 16)}`;
  return KEY_RE.test(key) ? key : null;
}

export function validEmail(email) {
  const e = String(email || "").trim();
  return e.length <= 254 && /^[^\s@]+@[^\s@]+\.[^\s@]+$/.test(e);
}

// ----------------------------------------------------------------------------- tokens (ES256)
const b64u = (buf) => Buffer.from(buf).toString("base64url");

export function signLicenseToken(payload, privateKeyPem) {
  const body = b64u(JSON.stringify(payload));
  const sig = crypto.sign("sha256", Buffer.from(body), { key: privateKeyPem, dsaEncoding: "ieee-p1363" });
  return `BZL1.${body}.${b64u(sig)}`;
}

// Used by tests and tooling; the desktop app does the same check with the Windows crypto API.
export function verifyLicenseToken(token, publicKeyPem) {
  const parts = String(token || "").split(".");
  if (parts.length !== 3 || parts[0] !== "BZL1") return null;
  const ok = crypto.verify("sha256", Buffer.from(parts[1]), { key: publicKeyPem, dsaEncoding: "ieee-p1363" }, Buffer.from(parts[2], "base64url"));
  if (!ok) return null;
  try { return JSON.parse(Buffer.from(parts[1], "base64url").toString("utf8")); } catch { return null; }
}

// The private key lives only in the server environment (LICENSE_SIGNING_PRIVATE_KEY, PEM; "\n" escapes allowed).
export function signingKeyFromEnv() {
  const raw = process.env.LICENSE_SIGNING_PRIVATE_KEY;
  if (!raw) throw new LicenseError(500, "not_configured", "Licence signing is not configured on the server.");
  return raw.replace(/\\n/g, "\n");
}

// Fail-closed sales gate. Purchases are open only when the signing key is present, parses as an EC P-256 private key and can
// really sign and verify; LICENSE_SALES_PAUSED=1 closes sales on purpose (kill switch). Returns { open, reason } where reason is
// for server logs only and is never sent to the browser.
export function salesStatus(env = process.env) {
  if (String(env.LICENSE_SALES_PAUSED || "").trim() === "1") return { open: false, reason: "paused" };
  const raw = env.LICENSE_SIGNING_PRIVATE_KEY;
  if (!raw) return { open: false, reason: "signing_key_missing" };
  try {
    const pem = raw.replace(/\\n/g, "\n");
    const priv = crypto.createPrivateKey(pem);
    const jwk = priv.export({ format: "jwk" });
    if (priv.asymmetricKeyType !== "ec" || jwk.crv !== "P-256") return { open: false, reason: "signing_key_wrong_type" };
    const probe = Buffer.from("bizzux-sales-probe");
    const sig = crypto.sign("sha256", probe, { key: priv, dsaEncoding: "ieee-p1363" });
    if (!crypto.verify("sha256", probe, { key: crypto.createPublicKey(priv), dsaEncoding: "ieee-p1363" }, sig)) return { open: false, reason: "signing_probe_failed" };
    return { open: true, reason: "ok" };
  } catch {
    return { open: false, reason: "signing_key_unusable" };
  }
}

export const SALES_CLOSED_MESSAGE = "Purchases are temporarily unavailable while we finish setting things up. You have not been charged. Please try again later or email sales@bizzux.com.";

export function assertSalesOpen() {
  const st = salesStatus();
  if (!st.open) {
    console.error("licence sales closed:", st.reason);
    throw new LicenseError(503, "sales_unavailable", SALES_CLOSED_MESSAGE);
  }
}

// ----------------------------------------------------------------------------- discount codes
// licenseCoupons/{CODE} = { code, percentOff (1-99), active, maxUses (null = unlimited), usedCount, expiresAt (null = never), note }.
// The price is always worked out here on the server: the browser only ever sends the code. A use is counted when a licence
// is actually issued for the order (see issueLicense), so abandoned checkouts never use up a code. maxUses is checked when
// the order is created, so two people paying at the very same moment can each get through the last use.
export const MIN_ORDER_PAISE = 100;   // Razorpay's smallest order is Rs 1
const COUPON_RE = /^[A-Z0-9_-]{3,24}$/;

export function normalizeCoupon(code) {
  const c = String(code || "").trim().toUpperCase();
  return COUPON_RE.test(c) ? c : null;
}

export function discountedAmount(listPaise, percentOff) {
  return Math.max(MIN_ORDER_PAISE, Math.round((listPaise * (100 - percentOff)) / 100));
}

// Returns { code, percentOff, listPriceInPaise, amountInPaise }. Unknown, switched-off, expired and used-up codes all give the
// same answer, so the message never confirms that a code exists.
export async function resolveCoupon({ db, code, listPaise, now = new Date() }) {
  const bad = new LicenseError(400, "bad_coupon", "That discount code isn't valid.");
  const clean = normalizeCoupon(code);
  if (!clean) throw bad;
  const snap = await db.doc("licenseCoupons/" + clean).get();
  if (!snap.exists) throw bad;
  const c = snap.data();
  const expires = c.expiresAt?.toDate ? c.expiresAt.toDate() : c.expiresAt ? new Date(c.expiresAt) : null;
  if (c.active !== true || (expires && expires.getTime() <= now.getTime())) throw bad;
  if (c.maxUses != null && (c.usedCount || 0) >= c.maxUses) throw bad;
  const pct = Number(c.percentOff);
  if (!Number.isInteger(pct) || pct < 1 || pct > 99) throw bad;
  return { code: clean, percentOff: pct, listPriceInPaise: listPaise, amountInPaise: discountedAmount(listPaise, pct) };
}

// Creates or updates a code (admin). Keeps the running usedCount when a code is edited.
export async function saveCoupon({ db, code, percentOff, maxUses = null, expiresAt = null, note = "", active = true, issuedBy = null }) {
  const clean = normalizeCoupon(code);
  if (!clean) throw new LicenseError(400, "bad_code", "Use 3 to 24 letters, numbers, - or _ for the code.");
  const pct = Number(percentOff);
  if (!Number.isInteger(pct) || pct < 1 || pct > 99) throw new LicenseError(400, "bad_percent", "Discount must be a whole number from 1 to 99.");
  let max = null;
  if (maxUses !== null && maxUses !== undefined && maxUses !== "") {
    max = Number(maxUses);
    if (!Number.isInteger(max) || max < 1) throw new LicenseError(400, "bad_max_uses", "Maximum uses must be a whole number of 1 or more, or left empty for unlimited.");
  }
  let exp = null;
  if (expiresAt) {
    exp = new Date(expiresAt);
    if (isNaN(exp.getTime())) throw new LicenseError(400, "bad_expiry", "That expiry date isn't valid.");
  }
  const ref = db.doc("licenseCoupons/" + clean);
  const existing = await ref.get();
  await ref.set({
    code: clean, percentOff: pct, active: !!active, maxUses: max, expiresAt: exp, note: String(note || "").slice(0, 120),
    usedCount: existing.exists ? existing.data().usedCount || 0 : 0,
    updatedBy: issuedBy, updatedAt: FieldValue.serverTimestamp(),
    ...(existing.exists ? {} : { createdAt: FieldValue.serverTimestamp() }),
  }, { merge: true });
  return clean;
}

// ----------------------------------------------------------------------------- issuing
// Creates the licence for a paid Razorpay payment. Safe to call twice for the same payment (the browser
// verify call and the webhook both do): the second call returns the same key with created:false.
export async function issueLicense({ db, productId = "screen-recorder", email, orderId = null, paymentId = null, source = "razorpay", issuedBy = null }) {
  const product = PRODUCTS[productId];
  if (!product) throw new LicenseError(400, "bad_product", "Unknown product.");
  if (!validEmail(email)) throw new LicenseError(400, "bad_email", "A valid email address is required.");
  const cleanEmail = String(email).trim().toLowerCase();

  return db.runTransaction(async (tx) => {
    let payRef = null;
    if (paymentId) {
      payRef = db.doc("licensePayments/" + paymentId);
      const paySnap = await tx.get(payRef);
      if (paySnap.exists) return { key: paySnap.data().key, email: cleanEmail, created: false };
    }
    const orderSnap = orderId ? await tx.get(db.doc("licenseOrders/" + orderId)) : null;
    const order = orderSnap && orderSnap.exists ? orderSnap.data() : null;
    const couponRef = order && order.couponCode ? db.doc("licenseCoupons/" + order.couponCode) : null;
    let key = null;
    for (let i = 0; i < 6 && !key; i++) {
      const candidate = generateLicenseKey();
      const snap = await tx.get(db.doc("licenses/" + candidate));
      if (!snap.exists) key = candidate;
    }
    if (!key) throw new LicenseError(500, "key_collision", "Could not generate a unique key. Please try again.");
    tx.set(db.doc("licenses/" + key), {
      key, productId, email: cleanEmail, status: "active", source,
      orderId, paymentId, issuedBy, maxDevices: LICENSE_RULES.maxDevices, devices: {},
      ...(order ? { paidAmountInPaise: order.amountInPaise ?? null, listPriceInPaise: order.listPriceInPaise ?? null } : {}),
      ...(couponRef ? { couponCode: order.couponCode, percentOff: order.percentOff ?? null } : {}),
      createdAt: FieldValue.serverTimestamp(),
    });
    if (couponRef) tx.set(couponRef, { usedCount: FieldValue.increment(1), lastUsedAt: FieldValue.serverTimestamp() }, { merge: true });
    if (payRef) tx.set(payRef, { key, createdAt: FieldValue.serverTimestamp() });
    return { key, email: cleanEmail, created: true };
  });
}

// A refunded payment switches its licence off at the next check-in.
export async function markPaymentRefunded({ db, paymentId }) {
  if (!paymentId) return false;
  const pay = await db.doc("licensePayments/" + paymentId).get();
  if (!pay.exists) return false;
  await db.doc("licenses/" + pay.data().key).update({ status: "refunded", refundedAt: FieldValue.serverTimestamp() });
  return true;
}

// ----------------------------------------------------------------------------- activation
const deviceSummary = (id, d) => ({ id, name: d.name || "Unnamed PC", lastSeen: d.lastSeen?.toDate ? d.lastSeen.toDate().toISOString() : d.lastSeen || null });

// Registers (or refreshes) this PC for the key and returns a signed token. Called on first activation
// and again every time the app checks in.
export async function activateDevice({ db, key: rawKey, deviceId, deviceName, appVersion, privateKeyPem, now = new Date() }) {
  const key = normalizeKey(rawKey);
  if (!key) throw new LicenseError(400, "invalid_key", "That doesn't look like a valid licence key.");
  if (!DEVICE_RE.test(String(deviceId || ""))) throw new LicenseError(400, "bad_device", "This PC could not be identified.");
  const name = String(deviceName || "").trim().slice(0, 60) || "Unnamed PC";
  const version = String(appVersion || "").slice(0, 20);
  const ref = db.doc("licenses/" + key);

  const lic = await db.runTransaction(async (tx) => {
    const snap = await tx.get(ref);
    if (!snap.exists) throw new LicenseError(404, "invalid_key", "That licence key was not found. Check it and try again.");
    const data = snap.data();
    if (data.status === "refunded") throw new LicenseError(403, "refunded", "This licence was refunded and is no longer active.");
    if (data.status !== "active") throw new LicenseError(403, "revoked", "This licence has been deactivated. Contact support if you think this is a mistake.");
    const devices = data.devices || {};
    const max = data.maxDevices || LICENSE_RULES.maxDevices;
    const known = devices[deviceId];
    if (!known && Object.keys(devices).length >= max) {
      throw new LicenseError(409, "device_limit", `This key is already active on ${max} PCs. Deactivate one of them to use it here.`,
        { maxDevices: max, devices: Object.entries(devices).map(([id, d]) => deviceSummary(id, d)) });
    }
    tx.update(ref, {
      [`devices.${deviceId}`]: { name, appVersion: version, firstSeen: known?.firstSeen || now, lastSeen: now },
    });
    return { ...data, devicesUsed: known ? Object.keys(devices).length : Object.keys(devices).length + 1, max };
  });

  const iat = Math.floor(now.getTime() / 1000);
  const exp = iat + LICENSE_RULES.tokenTtlDays * 86400;
  const token = signLicenseToken({ v: 1, k: key, p: lic.productId, e: lic.email, d: deviceId, iat, exp, m: LICENSE_RULES.updatesMajor }, privateKeyPem);
  return { token, expiresAt: new Date(exp * 1000).toISOString(), email: lic.email, productId: lic.productId, devicesUsed: lic.devicesUsed, maxDevices: lic.max };
}

// Frees a PC's slot. The key is the credential, so the holder may remove any of their PCs (e.g. a dead laptop).
export async function deactivateDevice({ db, key: rawKey, deviceId }) {
  const key = normalizeKey(rawKey);
  if (!key) throw new LicenseError(400, "invalid_key", "That doesn't look like a valid licence key.");
  if (!DEVICE_RE.test(String(deviceId || ""))) throw new LicenseError(400, "bad_device", "That PC could not be identified.");
  const ref = db.doc("licenses/" + key);
  const snap = await ref.get();
  if (!snap.exists) throw new LicenseError(404, "invalid_key", "That licence key was not found.");
  await ref.update({ [`devices.${deviceId}`]: FieldValue.delete() });
  return { ok: true };
}

export { PRODUCTS };
