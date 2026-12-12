import Link from "next/link";
import type { Metadata } from "next";
import { Container, BrandTagline } from "@/components/Section";
import { PRODUCTS } from "@/lib/licenses";
import { formatRupees } from "@/lib/money";
import BuyLicense from "./BuyLicense";

// One source of truth: the same number the checkout charges (lib/licenses.js).
const PRICE = formatRupees(PRODUCTS["screen-recorder"].priceInPaise);

export const metadata: Metadata = {
  title: `Bizzux Screen Recorder | Windows screen recorder, ${PRICE} lifetime`,
  description: `Record your Windows screen with computer sound and microphone. Full screen or any area, pause and resume, saved as MP4. Try free for 7 days, then ${PRICE} once for a lifetime licence, with a 7-day money-back guarantee.`,
};

// Only things the app does today and that have been tested are listed here.
const INCLUDED = [
  "High-quality screen recording, full screen or any area",
  "System audio and microphone recording, kept in sync",
  "Pause and resume while you record",
  "Watermark-free recordings",
  "Standard MP4 files (H.264 video, AAC audio)",
  "Keyboard shortcuts that work in any program",
  "Every 1.x update included",
  "Use on up to 2 of your PCs",
  "No recurring subscription fees",
];

const FEATURES = [
  ["Full screen or any area", "Record a whole display or drag a rectangle around just what matters."],
  ["Computer sound and microphone", "Capture what you hear and what you say, mixed and kept in sync with the video."],
  ["Pause and resume", "Cut out the boring parts while you record. Paused time never ends up in the file."],
  ["Keyboard shortcuts", "Ctrl+Alt+R to start or stop and Ctrl+Alt+P to pause, even while another program has focus."],
  ["Standard MP4 files", "H.264 video and AAC audio that play in any player and edit in any video editor."],
  ["Private by design", "Your recordings stay on your PC and are never uploaded. The app only contacts Bizzux to check your licence."],
];

const FAQ = [
  ["How does the money-back guarantee work?", "If Bizzux Screen Recorder isn't right for you, email sales@bizzux.com within 7 days of buying and we will refund the full amount you paid. Your licence key is switched off once the refund is processed. The full wording is in our refund policy."],
  ["How does the trial work?", "Install and use every feature for 7 days. After that, recording is locked until you enter a licence key."],
  ["What does “lifetime” include?", `One payment of ${PRICE} covers every 1.x version of the app. A future 2.0 may be a separate purchase.`],
  ["How many PCs can I use it on?", "One key works on up to 2 PCs at the same time. You can free a PC from inside the app to move the key."],
  ["What do I need?", "A 64-bit PC with Windows 10 (version 1903 or later) or Windows 11."],
  ["Can I record Netflix or other streaming services?", "No. Videos from Netflix, Prime Video, JioHotstar and similar services are copy-protected, so Windows records them as a black screen in every screen recorder, including this one. Everything else on your screen records normally: your own apps, websites, presentations and videos that aren't copy-protected."],
  ["I lost my key.", "Use “Lost your key?” in the purchase box above and we will email it to the address you bought with."],
];

function Tick() {
  return (
    <svg viewBox="0 0 20 20" className="mt-0.5 h-5 w-5 shrink-0 text-emerald-600" fill="none" aria-hidden="true">
      <circle cx="10" cy="10" r="10" fill="currentColor" opacity="0.14" />
      <path d="M5.5 10.5l3 3 6-6.5" stroke="currentColor" strokeWidth="2" strokeLinecap="round" strokeLinejoin="round" />
    </svg>
  );
}

export default function ScreenRecorderPage() {
  return (
    <>
      <section className="pt-10 pb-8 md:pt-14 text-center bg-gradient-to-b from-teal-50/60 to-white">
        <Container className="max-w-3xl">
          <BrandTagline />
          <h1 className="text-3xl md:text-5xl font-extrabold tracking-tight mb-3">Bizzux Screen Recorder</h1>
          <p className="text-lg text-slate-600 mb-6">
            A simple, fast screen recorder for Windows. Try it free for 7 days, then pay <strong>{PRICE} once</strong> and keep it for life.
          </p>
          <div className="flex flex-wrap justify-center gap-3">
            <Link href="/screen-recorder/download" className="rounded-full bg-brand-gradient text-white font-bold px-7 py-3">Download free trial</Link>
            <a href="#buy" className="rounded-full border border-slate-300 font-bold px-7 py-3 hover:bg-slate-50">Buy lifetime licence · {PRICE}</a>
          </div>
        </Container>
      </section>

      <section className="py-10 border-t border-slate-100">
        <Container className="max-w-5xl">
          <div className="grid gap-5 sm:grid-cols-2 lg:grid-cols-3">
            {FEATURES.map(([t, d]) => (
              <div key={t} className="rounded-xl border border-slate-200 p-5">
                <h3 className="font-bold mb-1">{t}</h3>
                <p className="text-sm text-slate-600">{d}</p>
              </div>
            ))}
          </div>
        </Container>
      </section>

      <section id="buy" className="py-12 md:py-16 bg-slate-50 scroll-mt-16">
        <Container className="max-w-5xl">
          <div className="grid gap-8 md:gap-12 md:grid-cols-2 items-center">
            <div className="text-center md:text-left">
              <p className="text-sm font-bold uppercase tracking-wider text-emerald-700 mb-3">Bizzux Screen Recorder</p>
              <h2 className="text-3xl md:text-4xl font-extrabold tracking-tight mb-4">Capture Everything. Miss Nothing.</h2>
              <p className="text-lg text-slate-600 mb-6">
                A professional screen recording solution designed for work, learning, content creation and everyday use.
              </p>
              <ul className="space-y-3 text-left max-w-md mx-auto md:mx-0">
                {INCLUDED.map((f) => (
                  <li key={f} className="flex gap-3 text-slate-700">
                    <Tick />
                    <span>{f}</span>
                  </li>
                ))}
              </ul>
              <p className="mt-8 text-2xl font-extrabold text-ink">Pay Once. Record Forever.</p>
            </div>

            <div className="rounded-3xl bg-white border border-slate-200 p-6 sm:p-8 shadow-xl shadow-slate-900/5 ring-1 ring-emerald-100">
              <span className="inline-block rounded-full bg-emerald-50 text-emerald-700 text-xs font-bold uppercase tracking-wider px-3 py-1 mb-4">Lifetime License</span>
              <p className="flex items-baseline gap-1 text-5xl sm:text-6xl font-extrabold tracking-tight text-ink">
                {PRICE}<span className="text-2xl font-bold text-slate-400">/-</span>
              </p>
              <p className="mt-2 mb-6 text-slate-600">One-time payment. No recurring subscription.</p>
              <BuyLicense />
              <p className="mt-5 text-center text-xs text-slate-500">
                <Link href="/terms#refunds" className="underline hover:text-slate-700">Refund policy</Link>
              </p>
            </div>
          </div>
        </Container>
      </section>

      <section className="py-12 pb-20">
        <Container className="max-w-2xl">
          <h2 className="text-xl font-bold mb-4">Questions</h2>
          <div className="space-y-4">
            {FAQ.map(([q, a]) => (
              <div key={q}>
                <h3 className="font-semibold">{q}</h3>
                <p className="text-slate-600 text-sm">{a}</p>
              </div>
            ))}
          </div>
        </Container>
      </section>
    </>
  );
}
