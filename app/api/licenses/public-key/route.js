import crypto from "crypto";
import { NextResponse } from "next/server";
import { signingKeyFromEnv } from "@/lib/licensing";
import { errorResponse } from "@/lib/licenseHttp";

export const runtime = "nodejs";
export const dynamic = "force-dynamic";

// The public half of the signing key, for checking which key a deployment uses. The desktop app has this key built in.
export async function GET() {
  try {
    const pub = crypto.createPublicKey(signingKeyFromEnv()).export({ type: "spki", format: "pem" });
    return NextResponse.json({ publicKey: pub });
  } catch (e) {
    return errorResponse(e);
  }
}
