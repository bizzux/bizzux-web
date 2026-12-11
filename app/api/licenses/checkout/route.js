import { NextResponse } from "next/server";
import { adminDb } from "@/lib/firebaseAdmin";
import { razorpay } from "@/lib/razorpay";
import { PRODUCTS, validEmail, LicenseError } from "@/lib/licensing";
import { errorResponse, readJson } from "@/lib/licenseHttp";
import { FieldValue } from "firebase-admin/firestore";

export const runtime = "nodejs";
export const dynamic = "force-dynamic";

// Starts a one-time purchase of a desktop licence: { email, productId? } -> a Razorpay order the browser opens in the
// Razorpay checkout window. The price comes from lib/licenses.js on the server; the browser never sends an amount.
export async function POST(req) {
  try {
    const body = await readJson(req);
    const productId = body.productId || "screen-recorder";
    const product = PRODUCTS[productId];
    if (!product) throw new LicenseError(400, "bad_product", "Unknown product.");
    if (!validEmail(body.email)) throw new LicenseError(400, "bad_email", "Enter the email address the key should be sent to.");
    const email = String(body.email).trim().toLowerCase();

    const order = await razorpay().orders.create({
      amount: product.priceInPaise,
      currency: "INR",
      receipt: `lic_${Date.now()}`,
      notes: { kind: "desktop-license", productId, email },
    });
    await adminDb().doc("licenseOrders/" + order.id).set({
      orderId: order.id, email, productId, amountInPaise: product.priceInPaise, status: "created", createdAt: FieldValue.serverTimestamp(),
    });
    return NextResponse.json({
      orderId: order.id, amount: order.amount, currency: order.currency,
      keyId: process.env.RAZORPAY_KEY_ID, productName: product.name, email,
    });
  } catch (e) {
    return errorResponse(e);
  }
}
