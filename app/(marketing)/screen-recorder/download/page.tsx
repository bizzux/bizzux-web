import Link from "next/link";
import type { Metadata } from "next";
import { Container, BrandTagline } from "@/components/Section";

export const metadata: Metadata = {
  title: "Download Bizzux Screen Recorder",
  description: "Download the Windows installer for Bizzux Screen Recorder. Free for 7 days, then ₹999 once for a lifetime licence.",
};

// Where the installer file is hosted (for example a GitHub release or cloud storage link). Set at build time.
const DOWNLOAD_URL = process.env.NEXT_PUBLIC_SCREEN_RECORDER_DOWNLOAD_URL || "";

export default function DownloadPage() {
  return (
    <section className="pt-10 pb-20 md:pt-14">
      <Container className="max-w-2xl">
        <div className="text-center">
          <BrandTagline />
          <h1 className="text-3xl font-extrabold tracking-tight mb-3">Download Bizzux Screen Recorder</h1>
          <p className="text-slate-600 mb-6">Windows 10 (1903 or later) or Windows 11, 64-bit. Free for 7 days, then ₹999 once.</p>
          {DOWNLOAD_URL ? (
            <a href={DOWNLOAD_URL} className="inline-block rounded-full bg-brand-gradient text-white font-bold px-8 py-3.5">Download for Windows</a>
          ) : (
            <p className="rounded-xl border border-amber-200 bg-amber-50 px-5 py-3 text-sm font-semibold text-amber-800">The installer isn't available to download just yet. Please check back soon.</p>
          )}
        </div>

        <h2 className="text-lg font-bold mt-12 mb-3">Installing</h2>
        <ol className="list-decimal pl-5 space-y-2 text-slate-700 text-sm">
          <li>Open the file you downloaded.</li>
          <li>If Windows says “Windows protected your PC”, choose <strong>More info</strong>, then <strong>Run anyway</strong>. This message appears for new apps that Windows hasn't seen many times yet.</li>
          <li>Follow the steps in the installer. It installs just for you and needs no administrator rights.</li>
        </ol>

        <h2 className="text-lg font-bold mt-8 mb-3">Using your licence</h2>
        <p className="text-sm text-slate-700">
          After you buy, we email you a key. In the app click <strong>Enter licence key</strong> and paste it. Need a key?{" "}
          <Link href="/screen-recorder#buy" className="text-brand-blue font-semibold hover:underline">Buy a licence</Link>.
        </p>
      </Container>
    </section>
  );
}
