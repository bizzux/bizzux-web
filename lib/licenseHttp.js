// SERVER ONLY — small helpers shared by the /api/licenses/* routes.
import { NextResponse } from "next/server";
import { Resend } from "resend";
import { licenseKeyEmailHtml } from "./emailTemplates";
import { LicenseError } from "./licensing";

export const DOWNLOAD_URL = process.env.NEXT_PUBLIC_SITE_URL ? `${process.env.NEXT_PUBLIC_SITE_URL}/screen-recorder/download` : "https://bizzux.com/screen-recorder/download";

export function errorResponse(e) {
  if (e instanceof LicenseError) {
    return NextResponse.json({ error: e.message, code: e.code, ...e.extra }, { status: e.status });
  }
  console.error("licence route failed:", e);
  return NextResponse.json({ error: "Something went wrong. Please try again.", code: "server_error" }, { status: 500 });
}

export async function readJson(req) {
  try { return await req.json(); } catch { throw new LicenseError(400, "bad_request", "Invalid request."); }
}

// Returns true if the email was handed to the mail provider. A failure here never blocks the purchase: the buyer is
// shown the key on screen too, and /api/licenses/resend can send it again.
export async function sendLicenseEmail({ email, key, productName }) {
  const apiKey = process.env.RESEND_API_KEY;
  if (!apiKey) return false;
  try {
    const resend = new Resend(apiKey);
    const from = process.env.RESEND_FROM_EMAIL || "Bizzux <verify@verify.bizzux.com>";
    await resend.emails.send({
      from, to: email, subject: `Your ${productName} licence key`,
      html: licenseKeyEmailHtml({ key, productName, downloadUrl: DOWNLOAD_URL }),
    });
    return true;
  } catch (e) {
    console.error("licence email failed:", e);
    return false;
  }
}
