import { NextResponse } from "next/server";
import crypto from "crypto";
import { adminDb } from "@/lib/firebaseAdmin";
import { issueLicense, PRODUCTS, LicenseError } from "@/lib/licensing";
import { errorResponse, readJson, sendLicenseEmail } from "@/lib/licenseHttp";
import { FieldValue } from "firebase-admin/firestore";

export const runtime = "nodejs";
export const dynamic = "force-dynamic";

// Called by the browser right after Razorpay reports a successful payment. Checks Razorpay's signature over
// "order_id|payment_id" (proves the payment is genuine), issues the key once, emails it and shows it on screen.
// The Razorpay webhook (app/api/webhooks/razorpay) does the same issuing, so a buyer who closes the tab still gets a key.
export async function POST(req) {
  try {
    const { razorpay_order_id: orderId, razorpay_payment_id: paymentId, razorpay_signature: signature } = await readJson(req);
    if (!orderId || !paymentId || !signature) throw new LicenseError(400, "bad_request", "Missing payment details.");
    const secret = process.env.RAZORPAY_KEY_SECRET;
    if (!secret) throw new LicenseError(500, "not_configured", "Payments are not configured on the server.");

    const expected = crypto.createHmac("sha256", secret).update(`${orderId}|${paymentId}`).digest("hex");
    const a = Buffer.from(expected), b = Buffer.from(String(signature));
    if (a.length !== b.length || !crypto.timingSafeEqual(a, b)) throw new LicenseError(400, "bad_signature", "Payment could not be verified.");

    const orderRef = adminDb().doc("licenseOrders/" + orderId);
    const order = await orderRef.get();
    if (!order.exists) throw new LicenseError(404, "unknown_order", "We could not find that order.");
    const { email, productId } = order.data();

    const result = await issueLicense({ db: adminDb(), productId, email, orderId, paymentId, source: "razorpay" });
    await orderRef.set({ status: "paid", paymentId, key: result.key, paidAt: FieldValue.serverTimestamp() }, { merge: true });
    let emailed = false;
    if (result.created) emailed = await sendLicenseEmail({ email: result.email, key: result.key, productName: PRODUCTS[productId].name });
    return NextResponse.json({ key: result.key, email: result.email, emailed });
  } catch (e) {
    return errorResponse(e);
  }
}
