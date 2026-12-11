"use client";

import { useState } from "react";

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

export default function BuyLicense() {
  const [email, setEmail] = useState("");
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState("");
  const [bought, setBought] = useState<Bought | null>(null);
  const [copied, setCopied] = useState(false);
  const [lost, setLost] = useState(false);
  const [lostMsg, setLostMsg] = useState("");

  async function buy(e: React.FormEvent) {
    e.preventDefault();
    setError("");
    setBusy(true);
    try {
      const res = await fetch("/api/licenses/checkout", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ email }),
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
      <div className="rounded-2xl border border-teal-200 bg-teal-50/60 p-6 text-center">
        <h3 className="text-lg font-bold mb-1">Thank you! Your licence key</h3>
        <p className="font-mono text-xl font-extrabold tracking-wider my-4 select-all break-all">{bought.key}</p>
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
        <p className="text-xs text-slate-500 mt-3">Open the app, choose “Enter licence key”, and paste it.</p>
      </div>
    );
  }

  return (
    <div>
      <form onSubmit={buy} className="flex flex-col sm:flex-row gap-3">
        <input
          type="email"
          required
          value={email}
          onChange={(e) => setEmail(e.target.value)}
          placeholder="Email address for your key"
          aria-label="Email address for your key"
          className="flex-1 rounded-full border border-slate-300 px-5 py-3 text-base outline-none focus:border-brand-teal"
        />
        <button
          type="submit"
          disabled={busy}
          className="rounded-full bg-brand-gradient text-white font-bold px-7 py-3 disabled:opacity-60"
        >
          {busy ? "Opening payment…" : "Buy now · ₹999"}
        </button>
      </form>
      {error && <p className="mt-3 text-sm font-semibold text-red-700" role="alert">{error}</p>}
      <p className="mt-3 text-xs text-slate-500">Secure payment by Razorpay (UPI, cards, netbanking). One payment, no subscription.</p>

      <div className="mt-5 text-sm">
        <button type="button" onClick={() => setLost(!lost)} className="text-brand-blue font-semibold hover:underline">
          Lost your key?
        </button>
        {lost && (
          <form onSubmit={resend} className="mt-3 flex flex-col sm:flex-row gap-3">
            <input
              type="email"
              required
              value={email}
              onChange={(e) => setEmail(e.target.value)}
              placeholder="Email you used to buy"
              aria-label="Email you used to buy"
              className="flex-1 rounded-full border border-slate-300 px-4 py-2 text-sm outline-none focus:border-brand-teal"
            />
            <button type="submit" className="rounded-full border border-slate-300 px-5 py-2 text-sm font-semibold hover:bg-slate-50">Email my key</button>
          </form>
        )}
        {lostMsg && <p className="mt-2 text-slate-600">{lostMsg}</p>}
      </div>
    </div>
  );
}
