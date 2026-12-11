import { NextResponse } from "next/server";
import { adminDb } from "@/lib/firebaseAdmin";
import { activateDevice, signingKeyFromEnv } from "@/lib/licensing";
import { errorResponse, readJson } from "@/lib/licenseHttp";

export const runtime = "nodejs";
export const dynamic = "force-dynamic";

// The desktop app calls this to activate a key on a PC and again every day or so to renew its token:
// { key, deviceId, deviceName, appVersion } -> { token, expiresAt, ... } or an error code the app understands
// (invalid_key, revoked, refunded, device_limit with the list of PCs, ...).
export async function POST(req) {
  try {
    const b = await readJson(req);
    const result = await activateDevice({
      db: adminDb(), key: b.key, deviceId: b.deviceId, deviceName: b.deviceName, appVersion: b.appVersion, privateKeyPem: signingKeyFromEnv(),
    });
    return NextResponse.json(result);
  } catch (e) {
    return errorResponse(e);
  }
}
