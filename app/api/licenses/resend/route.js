import { NextResponse } from "next/server";
import { adminDb } from "@/lib/firebaseAdmin";
import { PRODUCTS, validEmail } from "@/lib/licensing";
import { errorResponse, readJson, sendLicenseEmail } from "@/lib/licenseHttp";
import { FieldValue } from "firebase-admin/firestore";

export const runtime = "nodejs";
export const dynamic = "force-dynamic";

// "I lost my key": emails the keys bought with this address, to that address only. The reply is always the same,
// so the endpoint can't be used to find out whether an email has bought a licence. At most one email per key a minute.
export async function POST(req) {
  try {
    const { email } = await readJson(req);
    const generic = NextResponse.json({ ok: true, message: "If that email has a licence, we have sent the key to it." });
    if (!validEmail(email)) return generic;
    const clean = String(email).trim().toLowerCase();
    const snap = await adminDb().collection("licenses").where("email", "==", clean).where("status", "==", "active").limit(5).get();
    for (const doc of snap.docs) {
      const d = doc.data();
      const last = d.lastResendAt?.toMillis ? d.lastResendAt.toMillis() : 0;
      if (Date.now() - last < 60000) continue;
      await doc.ref.update({ lastResendAt: FieldValue.serverTimestamp() });
      await sendLicenseEmail({ email: clean, key: d.key, productName: (PRODUCTS[d.productId] || PRODUCTS["screen-recorder"]).name });
    }
    return generic;
  } catch (e) {
    return errorResponse(e);
  }
}
