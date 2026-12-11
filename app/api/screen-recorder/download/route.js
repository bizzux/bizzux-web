import { NextResponse } from "next/server";
import { get } from "@vercel/blob";
import { RELEASE, blobToken, installerInfo } from "@/lib/screenRecorderRelease";

export const runtime = "nodejs";
export const dynamic = "force-dynamic";

// Public download of the Windows installer. The file itself stays in the private Blob store; this route streams it.
export async function GET() {
  try {
    const info = await installerInfo();
    if (!info) return NextResponse.json({ error: "The installer isn't available right now. Please try again later." }, { status: 404 });
    const r = await get(RELEASE.blobPath, { access: "private", token: blobToken() });
    if (!r || r.statusCode !== 200) return NextResponse.json({ error: "The installer isn't available right now. Please try again later." }, { status: 404 });
    return new NextResponse(r.stream, {
      headers: {
        "Content-Type": "application/octet-stream",
        "Content-Disposition": `attachment; filename="${RELEASE.fileName}"`,
        "Content-Length": String(info.size),
        "X-Content-Type-Options": "nosniff",
        "Cache-Control": "public, max-age=300",
      },
    });
  } catch (e) {
    console.error("installer download failed:", e);
    return NextResponse.json({ error: "Something went wrong. Please try again." }, { status: 500 });
  }
}
