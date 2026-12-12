import Link from "next/link";
import type { Metadata } from "next";
import { Container, BrandTagline } from "@/components/Section";
import BuyLicense from "./BuyLicense";

export const metadata: Metadata = {
  title: "Bizzux Screen Recorder | Windows screen recorder, ₹999 lifetime",
  description: "Record your Windows screen with computer sound and microphone. Full screen or any area, pause and resume, saved as MP4. Try free for 7 days, then ₹999 once for a lifetime licence.",
};

const FEATURES = [
  ["Full screen or any area", "Record a whole display or drag a rectangle around just what matters."],
  ["Computer sound and microphone", "Capture what you hear and what you say, mixed and kept in sync with the video."],
  ["Pause and resume", "Cut out the boring parts while you record. Paused time never ends up in the file."],
  ["Keyboard shortcuts", "Ctrl+Alt+R to start or stop and Ctrl+Alt+P to pause, even while another program has focus."],
  ["Standard MP4 files", "H.264 video and AAC audio that play in any player and edit in any video editor."],
  ["Private by design", "Your recordings stay on your PC and are never uploaded. The app only contacts Bizzux to check your licence."],
];

const FAQ = [
  ["How does the trial work?", "Install and use every feature for 7 days. After that, recording is locked until you enter a licence key."],
  ["What does “lifetime” include?", "One payment of ₹999 covers every 1.x version of the app. A future 2.0 may be a separate purchase."],
  ["How many PCs can I use it on?", "One key works on up to 2 PCs at the same time. You can free a PC from inside the app to move the key."],
  ["What do I need?", "A 64-bit PC with Windows 10 (version 1903 or later) or Windows 11."],
  ["Can I record Netflix or other streaming services?", "No. Videos from Netflix, Prime Video, JioHotstar and similar services are copy-protected, so Windows records them as a black screen in every screen recorder, including this one. Everything else on your screen records normally: your own apps, websites, presentations and videos that aren't copy-protected."],
  ["I lost my key.", "Use “Lost your key?” in the purchase box above and we will email it to the address you bought with."],
];

export default function ScreenRecorderPage() {
  return (
    <>
      <section className="pt-10 pb-8 md:pt-14 text-center bg-gradient-to-b from-teal-50/60 to-white">
        <Container className="max-w-3xl">
          <BrandTagline />
          <h1 className="text-3xl md:text-4xl font-extrabold tracking-tight mb-3">Bizzux Screen Recorder</h1>
          <p className="text-lg text-slate-600 mb-6">
            A simple, fast screen recorder for Windows. Try it free for 7 days, then pay <strong>₹999 once</strong> and keep it for life.
          </p>
          <div className="flex flex-wrap justify-center gap-3">
            <Link href="/screen-recorder/download" className="rounded-full bg-brand-gradient text-white font-bold px-7 py-3">Download free trial</Link>
            <a href="#buy" className="rounded-full border border-slate-300 font-bold px-7 py-3 hover:bg-slate-50">Buy licence · ₹999</a>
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

      <section id="buy" className="py-12 bg-slate-50">
        <Container className="max-w-xl">
          <div className="rounded-2xl bg-white border border-slate-200 p-6 md:p-8 shadow-sm">
            <h2 className="text-2xl font-extrabold mb-1">Lifetime licence</h2>
            <p className="text-4xl font-extrabold mb-1">₹999 <span className="text-base font-semibold text-slate-500">one time</span></p>
            <ul className="text-sm text-slate-600 mb-6 space-y-1 list-disc pl-5">
              <li>Every 1.x update included</li>
              <li>Use on up to 2 of your PCs</li>
              <li>Your key is emailed to you straight away</li>
            </ul>
            <BuyLicense />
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
