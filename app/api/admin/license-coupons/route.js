import { NextResponse } from "next/server";
import { requireSuperAdmin, adminDb } from "@/lib/firebaseAdmin";
import { saveCoupon, normalizeCoupon, LicenseError } from "@/lib/licensing";

export const runtime = "nodejs";
export const dynamic = "force-dynamic";

const fail = (e) => NextResponse.json({ error: e.message || "Something went wrong." }, { status: e.status || 500 });
const iso = (v) => (v?.toDate ? v.toDate().toISOString() : v || null);

// Discount codes for the desktop licence (Platform Owner / Admin only). A code takes percentOff off the price on the buy page.
export async function GET(req) {
  try { await requireSuperAdmin(req); } catch (e) { return fail(e); }
  try {
    const snap = await adminDb().collection("licenseCoupons").limit(200).get();
    const coupons = snap.docs.map((d) => { const c = d.data(); return { code: c.code, percentOff: c.percentOff, active: c.active === true, maxUses: c.maxUses ?? null, usedCount: c.usedCount || 0, expiresAt: iso(c.expiresAt), note: c.note || "" }; });
    coupons.sort((a, b) => a.code.localeCompare(b.code));
    return NextResponse.json({ coupons });
  } catch (e) { return fail(e); }
}

// Create or edit a code: { code, percentOff, maxUses?, expiresAt?, note?, active? }
export async function POST(req) {
  let admin;
  try { admin = await requireSuperAdmin(req); } catch (e) { return fail(e); }
  try {
    const b = await req.json().catch(() => ({}));
    const code = await saveCoupon({ db: adminDb(), code: b.code, percentOff: b.percentOff, maxUses: b.maxUses, expiresAt: b.expiresAt, note: b.note, active: b.active !== false, issuedBy: admin.email || null });
    return NextResponse.json({ ok: true, code });
  } catch (e) { return fail(e); }
}

// Switch a code on or off: { code, active }
export async function PATCH(req) {
  try { await requireSuperAdmin(req); } catch (e) { return fail(e); }
  try {
    const b = await req.json().catch(() => ({}));
    const code = normalizeCoupon(b.code);
    if (!code || typeof b.active !== "boolean") throw new LicenseError(400, "bad_request", "A code and active true/false are required.");
    const ref = adminDb().doc("licenseCoupons/" + code);
    if (!(await ref.get()).exists) throw new LicenseError(404, "not_found", "No such code.");
    await ref.update({ active: b.active });
    return NextResponse.json({ ok: true });
  } catch (e) { return fail(e); }
}
