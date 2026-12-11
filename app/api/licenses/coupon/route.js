import { NextResponse } from "next/server";
import { adminDb } from "@/lib/firebaseAdmin";
import { PRODUCTS, LicenseError, resolveCoupon } from "@/lib/licensing";
import { errorResponse, readJson } from "@/lib/licenseHttp";

export const runtime = "nodejs";
export const dynamic = "force-dynamic";

// Lets the buy page show the discounted price before the payment window opens: { code, productId? } -> the new price.
// The real price is worked out again, from the code, when the order is created (./checkout).
export async function POST(req) {
  try {
    const body = await readJson(req);
    const product = PRODUCTS[body.productId || "screen-recorder"];
    if (!product) throw new LicenseError(400, "bad_product", "Unknown product.");
    const deal = await resolveCoupon({ db: adminDb(), code: body.code, listPaise: product.priceInPaise });
    return NextResponse.json({ code: deal.code, percentOff: deal.percentOff, listPrice: deal.listPriceInPaise, amount: deal.amountInPaise });
  } catch (e) {
    return errorResponse(e);
  }
}
