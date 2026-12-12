import { NextResponse } from "next/server";
import { salesStatus, SALES_CLOSED_MESSAGE } from "@/lib/licensing";

export const runtime = "nodejs";
export const dynamic = "force-dynamic";

// Lets the buy page grey out the button when sales are closed. Says only open or closed, never why.
export async function GET() {
  const open = salesStatus().open;
  return NextResponse.json(open ? { open: true } : { open: false, message: SALES_CLOSED_MESSAGE }, { headers: { "Cache-Control": "no-store" } });
}
