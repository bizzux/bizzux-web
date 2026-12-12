"use client";

import { useEffect, useState } from "react";
import { formatRupees } from "@/lib/money";

declare global {
  interface Window {
    Razorpay?: any;
  }
}

function loadRazorpayScript(): Promise<boolean> {
  return new Promise((resolve) => {
    if (typeof window === "undefined") return resolve(false);
    if (window.Razorpay) return resolve(true);
    const script = document.createElement("script");
    script.src = "https://checkout.razorpay.com/v1/checkout.js";
    script.onload = () => resolve(true);
    script.onerror = () => resolve(false);
    document.body.appendChild(script);
  });
}

type Bought = { key: string; email: string; emailed: boolean };
type Deal = { code: string; percentOff: number; listPrice: number; amount: number };

function ShieldIcon() {
  return (
    <svg viewBox="0 0 24 24" className="h-5 w-5 shrink-0 text-emerald-600" fill="none" stroke="currentColor" strokeWidth="2" strokeLinecap="round" strokeLinejoin="round" aria-hidden="true">
      <path d="M12 3l7 3v5c0 4.5-3 8.4-7 10-4-1.6-7-5.5-7-10V6l7-3z" />
      <path d="M9 12l2 2 4-4" />
    </svg>
  );
}

// The purchase box inside the pricing card. The charged amount is always worked out on the server (lib/licenses.js).
export default function BuyLicense() {
  const [email, setEmail] = useState("");
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState("");
  const [bought, setBought] = useState<Bought | null>(null);
  const [copied, setCopied] = useState(false);
  const [lost, setLost] = useState(false);
  const [lostMsg, setLostMsg] = useState("");
  const [showCode, setShowCode] = useState(false);
  const [code, setCode] = useState("");
  const [deal, setDeal] = useState<Deal | null>(null);
  const [codeMsg, setCodeMsg] = useState("");
  const [closedMsg, setClosedMsg] = useState("");

  // Ask the server whether sales are open, so the button is greyed out instead of failing after the click.
  useEffect(() => {
    fetch("/api/licenses/availability", { cache: "no-store" })
      .then((r) => r.json())
      .then((d) => { if (d && d.open === false) setClosedMsg(d.message || "Purchases are temporarily unavailable. Please try again later."); })
      .catch(() => {});
  }, []);

  async function applyCode(e: React.FormEvent) {
    e.preventDefault();
    setCodeMsg(""); setDeal(null);
    if (!code.trim()) return;
    try {
      const res = await fetch("/api/licenses/coupon", { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify({ code }) });
      const data = await res.json();
      if (!res.ok) throw new Error(data.error || "That discount code isn't valid.");
      setDeal(data);
    } catch (err) {
      setCodeMsg(err instanceof Error ? err.message : "That discount code isn't valid.");
    }
  }

  async function buy(e: React.FormEvent) {
    e.preventDefault();
    setError("");
    setBusy(true);
    try {
      const res = await fetch("/api/licenses/checkout", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ email, ...(deal ? { coupon: deal.code } : {}) }),
      });
      const order = await res.json();
      if (!res.ok) throw new Error(order.error || "Couldn't start the payment. Please try again.");
      const loaded = await loadRazorpayScript();
      if (!loaded || !window.Razorpay) throw new Error("Couldn't load the payment window. Please check your connection and try again.");
      const rzp = new window.Razorpay({
        key: order.keyId,
        order_id: order.orderId,
        amount: order.amount,
        currency: order.currency,
        name: "Bizzux",
        description: order.productName + " — lifetime licence",
        prefill: { email: order.email },
        theme: { color: "#12a695" },
        handler: async (response: { razorpay_order_id: string; razorpay_payment_id: string; razorpay_signature: string }) => {
          try {
            const v = await fetch("/api/licenses/verify", {
              method: "POST",
              headers: { "Content-Type": "application/json" },
              body: JSON.stringify(response),
            });
            const data = await v.json();
            if (!v.ok) throw new Error(data.error || "verify failed");
            setBought({ key: data.key, email: data.email, emailed: !!data.emailed });
          } catch {
            setError("Your payment went through, but we couldn't show your key here. It will be emailed to " + order.email + ". If it doesn't arrive in a few minutes, use “Lost your key?” below or contact support with payment id " + response.razorpay_payment_id + ".");
          } finally {
            setBusy(false);
          }
        },
        modal: { ondismiss: () => setBusy(false) },
      });
      rzp.on("payment.failed", () => {
        setError("The payment failed. You have not been charged for a licence. Please try again or use a different payment method.");
        setBusy(false);
      });
      rzp.open();
    } catch (err) {
      setError(err instanceof Error ? err.message : "Couldn't start the payment. Please try again.");
      setBusy(false);
    }
  }

  async function resend(e: React.FormEvent) {
    e.preventDefault();
    setLostMsg("");
    const res = await fetch("/api/licenses/resend", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ email }),
    });
    const data = await res.json().catch(() => ({}));
    setLostMsg(data.message || "If that email has a licence, we have sent the key to it.");
  }

  if (bought) {
    return (
      <div className="rounded-2xl border border-teal-200 bg-teal-50/60 p-5 text-center">
        <h3 className="text-lg font-bold mb-1">Thank you! Your licence key</h3>
        <p className="font-mono text-lg sm:text-xl font-extrabold tracking-wider my-4 select-all break-all">{bought.key}</p>
        <button
          type="button"
          onClick={async () => { await navigator.clipboard?.writeText(bought.key); setCopied(true); }}
          className="rounded-full border border-slate-300 bg-white px-4 py-1.5 text-sm font-semibold hover:bg-slate-50"
        >
          {copied ? "Copied" : "Copy key"}
        </button>
        <p className="text-sm text-slate-600 mt-4">
          {bought.emailed ? <>We also emailed it to <strong>{bought.email}</strong>.</> : <>Save this key somewhere safe. Use “Lost your key?” below if you need it sent again.</>}
        </p>
        <a href="/screen-recorder/download" className="inline-block mt-5 rounded-full bg-brand-gradient text-white font-bold px-6 py-2.5">
          Download the app
        </a>
        <p className="text-xs text-slate-500 mt-3">Open the app, click “Licence…”, paste the key and press Activate.</p>
        <p className="text-xs text-slate-500 mt-2">Not happy? You have 7 days to ask for a full refund at sales@bizzux.com.</p>
      </div>
    );
  }

  return (
    <div>
      <form onSubmit={buy} className="space-y-3">
        <label htmlFor="sr-email" className="sr-only">Email address for your key</label>
        <input
          id="sr-email"
          type="email"
          required
          value={email}
          onChange={(e) => setEmail(e.target.value)}
          placeholder="Email address for your key"
          autoComplete="email"
          className="w-full rounded-xl border border-slate-300 px-4 py-3 text-base outline-none focus:border-brand-teal focus:ring-2 focus:ring-teal-100"
        />
        <button
          type="submit"
          disabled={busy || !!closedMsg}
          className="w-full rounded-xl bg-brand-gradient text-white text-lg font-bold px-6 py-3.5 shadow-lg shadow-teal-900/10 transition hover:opacity-95 disabled:opacity-60"
        >
          {closedMsg ? "Temporarily unavailable" : busy ? "Opening payment…" : deal ? `Buy Now · ${formatRupees(deal.amount)}` : "Buy Now"}
        </button>
      </form>

      <p className="mt-3 flex items-center justify-center gap-2 text-sm font-semibold text-slate-700">
        <ShieldIcon />
        7-Day Money-Back Guarantee
      </p>

      {closedMsg && <p className="mt-3 rounded-xl bg-amber-50 border border-amber-200 px-4 py-3 text-sm font-semibold text-amber-900" role="status">{closedMsg}</p>}
      {error && <p className="mt-3 text-sm font-semibold text-red-700" role="alert">{error}</p>}
      <p className="mt-3 text-center text-xs text-slate-500">Secure payment by Razorpay (UPI, cards, netbanking).</p>

      <div className="mt-4 text-sm">
        {!showCode && !deal && (
          <button type="button" onClick={() => setShowCode(true)} className="text-brand-blue font-semibold hover:underline">Have a discount code?</button>
        )}
        {(showCode || deal) && (
          <form onSubmit={applyCode} className="flex flex-col sm:flex-row gap-2">
            <input
              value={code}
              onChange={(e) => { setCode(e.target.value); setDeal(null); setCodeMsg(""); }}
              placeholder="Discount code"
              aria-label="Discount code"
              autoCapitalize="characters"
              className="flex-1 rounded-xl border border-slate-300 px-4 py-2 text-sm uppercase outline-none focus:border-brand-teal"
            />
            <button type="submit" className="rounded-xl border border-slate-300 px-5 py-2 text-sm font-semibold hover:bg-slate-50">Apply</button>
          </form>
        )}
        {deal && <p className="mt-2 font-semibold text-emerald-700">{deal.percentOff}% off applied: {formatRupees(deal.amount)} <span className="font-normal text-slate-500 line-through">{formatRupees(deal.listPrice)}</span></p>}
        {codeMsg && <p className="mt-2 font-semibold text-red-700" role="alert">{codeMsg}</p>}
      </div>

      <div className="mt-4 text-sm">
        <button type="button" onClick={() => setLost(!lost)} className="text-brand-blue font-semibold hover:underline">
          Lost your key?
        </button>
        {lost && (
          <form onSubmit={resend} className="mt-3 flex flex-col sm:flex-row gap-2">
            <input
              type="email"
              required
              value={email}
              onChange={(e) => setEmail(e.target.value)}
              placeholder="Email you used to buy"
              aria-label="Email you used to buy"
              className="flex-1 rounded-xl border border-slate-300 px-4 py-2 text-sm outline-none focus:border-brand-teal"
            />
            <button type="submit" className="rounded-xl border border-slate-300 px-5 py-2 text-sm font-semibold hover:bg-slate-50">Email my key</button>
          </form>
        )}
        {lostMsg && <p className="mt-2 text-slate-600">{lostMsg}</p>}
      </div>
    </div>
  );
}
