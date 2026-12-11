import { NextResponse } from "next/server";
import { adminDb } from "@/lib/firebaseAdmin";
import { deactivateDevice } from "@/lib/licensing";
import { errorResponse, readJson } from "@/lib/licenseHttp";

export const runtime = "nodejs";
export const dynamic = "force-dynamic";

// { key, deviceId } -> frees that PC's slot so the key can be used on another PC.
export async function POST(req) {
  try {
    const b = await readJson(req);
    return NextResponse.json(await deactivateDevice({ db: adminDb(), key: b.key, deviceId: b.deviceId }));
  } catch (e) {
    return errorResponse(e);
  }
}
