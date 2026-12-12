import { NextResponse } from "next/server";
import { adminDb } from "@/lib/firebaseAdmin";
import { razorpay } from "@/lib/razorpay";
import { PRODUCTS, validEmail, LicenseError, resolveCoupon, assertSalesOpen } from "@/lib/licensing";
import { errorResponse, readJson } from "@/lib/licenseHttp";
import { FieldValue } from "firebase-admin/firestore";

export const runtime = "nodejs";
export const dynamic = "force-dynamic";

// Starts a one-time purchase of a desktop licence: { email, productId?, coupon? } -> a Razorpay order the browser opens in the
// Razorpay checkout window. The price comes from lib/licenses.js on the server (less a valid discount code, if one is sent);
// the browser never sends an amount.
export async function POST(req) {
  try {
    assertSalesOpen();   // fail closed: never create a payment order if licence signing is not operational
    const body = await readJson(req);
    const productId = body.productId || "screen-recorder";
    const product = PRODUCTS[productId];
    if (!product) throw new LicenseError(400, "bad_product", "Unknown product.");
    if (!validEmail(body.email)) throw new LicenseError(400, "bad_email", "Enter the email address the key should be sent to.");
    const email = String(body.email).trim().toLowerCase();

    let amount = product.priceInPaise, deal = null;
    if (body.coupon) {
      deal = await resolveCoupon({ db: adminDb(), code: body.coupon, listPaise: product.priceInPaise });
      amount = deal.amountInPaise;
    }

    const order = await razorpay().orders.create({
      amount,
      currency: "INR",
      receipt: `lic_${Date.now()}`,
      notes: { kind: "desktop-license", productId, email, ...(deal ? { coupon: deal.code } : {}) },
    });
    await adminDb().doc("licenseOrders/" + order.id).set({
      orderId: order.id, email, productId, amountInPaise: amount, listPriceInPaise: product.priceInPaise, status: "created",
      ...(deal ? { couponCode: deal.code, percentOff: deal.percentOff } : {}),
      createdAt: FieldValue.serverTimestamp(),
    });
    return NextResponse.json({
      orderId: order.id, amount: order.amount, currency: order.currency,
      keyId: process.env.RAZORPAY_KEY_ID, productName: product.name, email,
      ...(deal ? { coupon: deal.code, percentOff: deal.percentOff, listPrice: deal.listPriceInPaise } : {}),
    });
  } catch (e) {
    return errorResponse(e);
  }
}
