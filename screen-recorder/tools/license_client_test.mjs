// Builds fixtures (test key pair + signed tokens bound to this PC) and runs licensetest.exe on them.
//   node tools/license_client_test.mjs <path to licensetest.exe>
import crypto from "node:crypto";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { execFileSync } from "node:child_process";

const exe = process.argv[2];
const device = execFileSync(exe, ["id"]).toString().trim();
const b64u = (b) => Buffer.from(b).toString("base64url");
const sign = (payload, priv) => { const body = b64u(JSON.stringify(payload)); return `BZL1.${body}.${b64u(crypto.sign("sha256", Buffer.from(body), { key: priv, dsaEncoding: "ieee-p1363" }))}`; };
const kp = crypto.generateKeyPairSync("ec", { namedCurve: "P-256" }), other = crypto.generateKeyPairSync("ec", { namedCurve: "P-256" });
const jwk = (k) => k.publicKey.export({ format: "jwk" });
const now = 1900000000;   // fixed "today" for the test (2030-03-17)
const key = "BSR-ABCD-EFGH-JKMN-PQRS";
const claims = (d = device) => ({ v: 1, k: key, p: "screen-recorder", e: "buyer@example.com", d, iat: now, exp: now + 30 * 86400, m: 1 });
const valid = sign(claims(), kp.privateKey);
const [h, body, sig] = valid.split(".");
const tampered = `${h}.${b64u(JSON.stringify({ ...claims(), exp: now + 9999 * 86400 }))}.${sig}`;
const fx = {
  now, key, x: Buffer.from(jwk(kp).x, "base64url").toString("hex"), y: Buffer.from(jwk(kp).y, "base64url").toString("hex"),
  otherX: Buffer.from(jwk(other).x, "base64url").toString("hex"), otherY: Buffer.from(jwk(other).y, "base64url").toString("hex"),
  tokens: { valid, tampered, otherDevice: sign(claims("0".repeat(32)), kp.privateKey), otherKeySigned: sign(claims(), other.privateKey) },
};
const f = path.join(os.tmpdir(), `licfx_${process.pid}.json`);
fs.writeFileSync(f, JSON.stringify(fx));
try { execFileSync(exe, ["run", f], { stdio: "inherit" }); } finally { fs.rmSync(f, { force: true }); }
