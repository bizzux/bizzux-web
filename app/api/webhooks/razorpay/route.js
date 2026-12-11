import { NextResponse } from "next/server";
import crypto from "crypto";
import { adminDb } from "@/lib/firebaseAdmin";
import { razorpay } from "@/lib/razorpay";
import { resolvePartnerRates } from "@/lib/referral";
import { loadSubscriptionSnapshot, customerFieldsForSnapshot } from "@/lib/pricing";
import { FieldValue } from "firebase-admin/firestore";
import { issueLicense, markPaymentRefunded, PRODUCTS } from "@/lib/licensing";
import { sendLicenseEmail } from "@/lib/licenseHttp";

export const runtime = "nodejs";
export const dynamic = "force-dynamic";

// Configure this URL (https://bizzux.com/api/webhooks/razorpay) under
// Razorpay Dashboard → Settings → Webhooks, with the same secret as
// RAZORPAY_WEBHOOK_SECRET below. Subscribe at least to: subscription.activated,
// subscription.charged, subscription.cancelled, subscription.completed,
// subscription.halted, payment.failed.
//
// This is the source of truth for subscription state — unlike the optimistic
// update in app/api/checkout/verify/route.js, this fires for every renewal,
// cancellation and failed payment for the lifetime of the subscription, not
// just the first payment.

// Idempotently counts an offer redemption: webhooks can be delivered more
// than once for the same event, so this only increments if this exact
// subscription hasn't already been counted for this code. See
// app/api/admin/offers/route.js for the offer doc shape.
async function recordOfferRedemption(offerCode, subscriptionId) {
  if (!offerCode) return;
  const ref = adminDb().doc("offers/" + offerCode);
  try {
    await adminDb().runTransaction(async (tx) => {
      const snap = await tx.get(ref);
      if (!snap.exists) return;
      const already = snap.data().redeemedSubscriptionIds || [];
      if (already.includes(subscriptionId)) return;
      tx.update(ref, {
        redeemedSubscriptionIds: FieldValue.arrayUnion(subscriptionId),
        redemptionCount: FieldValue.increment(1),
      });
    });
  } catch (e) {
    console.error("recordOfferRedemption failed:", e);
  }
}

// Tracks how many discounted billing cycles a subscription has left, and
// switches it back to the regular full-price Razorpay plan once they run
// out. sub.notes carries the ORIGINAL discount length (immutable, set once
// at subscription creation — see app/api/checkout/route.js); the live
// "how many are left" count lives on customers/{uid}.activeOffer since
// Razorpay subscription notes can't be edited after creation.
async function decrementOfferCycles(sub) {
  const uid = sub.notes?.uid;
  const offerCode = sub.notes?.offerCode;
  const totalCycles = sub.notes?.offerCyclesRemaining ? Number(sub.notes.offerCyclesRemaining) : null;
  const regularPlanId = sub.notes?.regularRazorpayPlanId;
  if (!uid || !offerCode || !totalCycles) return; // "forever" offers (no cycles note) need no tracking at all

  const custRef = adminDb().doc("customers/" + uid);
  let shouldRevert = false;

  try {
    await adminDb().runTransaction(async (tx) => {
      const snap = await tx.get(custRef);
      const existing = snap.exists ? snap.data().activeOffer : null;

      let remaining;
      if (existing && existing.subscriptionId === sub.id) {
        remaining = Number(existing.cyclesRemaining) - 1;
      } else {
        // First charge we're processing for this subscription's offer —
        // this charge itself consumes the first cycle.
        remaining = totalCycles - 1;
      }

      if (remaining <= 0) {
        shouldRevert = true;
        tx.set(custRef, { activeOffer: FieldValue.delete() }, { merge: true });
      } else {
        tx.set(custRef, { activeOffer: { code: offerCode, subscriptionId: sub.id, cyclesRemaining: remaining, regularPlanId } }, { merge: true });
      }
    });
  } catch (e) {
    console.error("decrementOfferCycles transaction failed:", e);
    return;
  }

  if (shouldRevert && regularPlanId) {
    try {
      await razorpay().subscriptions.update(sub.id, { plan_id: regularPlanId, schedule_change_at: "now" });
    } catch (e) {
      console.error("Reverting subscription to regular plan after offer expiry failed:", e);
    }
  }
}

// Credits a Partner's referral commission exactly once per referred
// customer, on their first successful payment — see the "Reseller /
// Partner program" comment in app/api/checkout/route.js. Idempotent via
// customers/{uid}.referralCommissionPaid inside the same transaction that
// writes it, so a redelivered webhook (or the customer resubscribing
// later) can't double-credit. Writes one entry to resellerCommissions as
// an audit trail — Super Admin's Partners tab reads that to mark payouts.
async function creditResellerCommission({ uid, resellerId, saleAmount, subscriptionId, promoCode }) {
  if (!uid || !resellerId || !saleAmount) return;
  const custRef = adminDb().doc("customers/" + uid);
  const resellerRef = adminDb().doc("resellers/" + resellerId);

  // Reads outside the transaction — resolvePartnerRates does its own two
  // reads (resellers/{id} + portalSettings/config) and isn't itself
  // transactional, but the actual credit below still is, so a redelivered
  // webhook can't double-credit even if this part re-runs.
  const { commissionPercent } = await resolvePartnerRates(resellerId);

  try {
    await adminDb().runTransaction(async (tx) => {
      const [custSnap, resellerSnap] = await Promise.all([tx.get(custRef), tx.get(resellerRef)]);
      if (!custSnap.exists || custSnap.data().referralCommissionPaid) return;
      if (!resellerSnap.exists) return;

      const commissionAmount = Math.round(Number(saleAmount) * (commissionPercent / 100));

      tx.set(custRef, { referralCommissionPaid: true }, { merge: true });
      tx.set(
        resellerRef,
        {
          totalReferrals: FieldValue.increment(1),
          totalEarnings: FieldValue.increment(commissionAmount),
          pendingPayout: FieldValue.increment(commissionAmount),
        },
        { merge: true }
      );
      tx.set(adminDb().collection("resellerCommissions").doc(), {
        resellerId,
        referredUid: uid,
        subscriptionId,
        promoCode: promoCode || null,
        gateway: "razorpay",
        currency: "INR",
        saleAmount,
        commissionPercent,
        commissionAmount,
        status: "pending",
        createdAt: FieldValue.serverTimestamp(),
      });
    });
  } catch (e) {
    console.error("creditResellerCommission failed:", e);
  }
}

// Marks a one-time Sales Partner promo code (see lib/referral.js's
// generatePromoCode) used, exactly once — idempotent the same way
// creditResellerCommission is, via a transaction that checks `used`
// first, so a redelivered webhook can't flip it twice or overwrite who
// actually redeemed it.
async function markPromoCodeUsed(promoCode, uid, subscriptionId) {
  if (!promoCode) return;
  const ref = adminDb().doc("promoCodes/" + promoCode);
  try {
    await adminDb().runTransaction(async (tx) => {
      const snap = await tx.get(ref);
      if (!snap.exists || snap.data().used) return;
      tx.set(ref, { used: true, usedAt: FieldValue.serverTimestamp(), usedByUid: uid, subscriptionId }, { merge: true });
    });
  } catch (e) {
    console.error("markPromoCodeUsed failed:", e);
  }
}

export async function POST(req) {
  const rawBody = await req.text();
  const signature = req.headers.get("x-razorpay-signature") || "";
  const secret = process.env.RAZORPAY_WEBHOOK_SECRET;

  if (!secret) {
    console.error("RAZORPAY_WEBHOOK_SECRET is not set");
    return NextResponse.json({ error: "Webhook not configured" }, { status: 500 });
  }

  const expected = crypto.createHmac("sha256", secret).update(rawBody).digest("hex");
  if (expected !== signature) {
    return NextResponse.json({ error: "Invalid signature" }, { status: 400 });
  }

  let event;
  try {
    event = JSON.parse(rawBody);
  } catch {
    return NextResponse.json({ error: "Invalid payload" }, { status: 400 });
  }

  const sub = event.payload?.subscription?.entity;
  const uid = sub?.notes?.uid;

  try {
    switch (event.event) {
      case "subscription.activated":
      case "subscription.charged":
        if (uid) {
          // The price agreed at checkout (lib/pricing.js). Present for every
          // subscription started under App/Suite pricing; absent for older
          // plan-based ones, which keep their planId/planName from notes.
          const snapshot = await loadSubscriptionSnapshot(sub.id);
          await adminDb().doc("customers/" + uid).set(
            {
              status: "active",
              subscriptionGateway: "razorpay",
              subscriptionId: sub.id,
              planId: sub.notes?.planId || null,
              planName: sub.notes?.planName || null,
              billingCycle: sub.notes?.billingCycle === "year" ? "year" : "month",
              ...(snapshot ? customerFieldsForSnapshot(snapshot) : {}),
              currentPeriodEnd: sub.current_end ? new Date(sub.current_end * 1000) : null,
              updatedAt: FieldValue.serverTimestamp(),
            },
            { merge: true }
          );
          if (snapshot) {
            await adminDb().doc("subscriptions/" + sub.id).set({ status: "active" }, { merge: true });
          }
        }
        // Offer redemption counting + discount-cycle tracking, and the
        // paymentCount used by the Super Admin Customers list to tell a
        // first-time payer from a renewal, only run on subscription.charged
        // — that's the event guaranteed to fire for every actual successful
        // payment (activated can precede or coincide with it depending on
        // auth type; charged is the one that's actually money changing
        // hands). Webhooks can be redelivered, so paymentCount can drift
        // slightly high on a retry — fine for a display column, not used
        // for billing logic.
        if (event.event === "subscription.charged") {
          if (uid) {
            await adminDb().doc("customers/" + uid).set(
              { paymentCount: FieldValue.increment(1), lastChargedAt: FieldValue.serverTimestamp() },
              { merge: true }
            );
          }
          if (sub?.notes?.offerCode) {
            await recordOfferRedemption(sub.notes.offerCode, sub.id);
            await decrementOfferCycles(sub);
          }
          if (sub?.notes?.resellerId) {
            const paymentAmountPaise = event.payload?.payment?.entity?.amount;
            if (paymentAmountPaise) {
              await creditResellerCommission({
                uid,
                resellerId: sub.notes.resellerId,
                saleAmount: paymentAmountPaise / 100,
                subscriptionId: sub.id,
                promoCode: sub.notes.promoCode || null,
              });
            }
            if (sub?.notes?.promoCode) {
              await markPromoCodeUsed(sub.notes.promoCode, uid, sub.id);
            }
          }
        }
        break;

      case "subscription.cancelled":
      case "subscription.completed":
      case "subscription.halted":
        if (uid) {
          await adminDb().doc("customers/" + uid).set(
            { status: "cancelled", updatedAt: FieldValue.serverTimestamp() },
            { merge: true }
          );
        }
        break;

      case "payment.failed": {
        const failedUid = event.payload?.payment?.entity?.notes?.uid || uid;
        if (failedUid) {
          await adminDb().doc("customers/" + failedUid).set(
            { status: "past_due", updatedAt: FieldValue.serverTimestamp() },
            { merge: true }
          );
        }
        break;
      }

      // One-time desktop licence purchases (lib/licensing.js). Same issuing path as /api/licenses/verify, so
      // whichever of the two runs first issues the key and the other finds it already issued. Subscribe this
      // webhook to payment.captured (or order.paid) and refund.processed in the Razorpay dashboard.
      case "payment.captured":
      case "order.paid": {
        const payment = event.payload?.payment?.entity;
        const order = event.payload?.order?.entity;
        const notes = payment?.notes?.kind ? payment.notes : order?.notes || {};
        if (notes.kind !== "desktop-license") break; // a subscription payment, handled elsewhere
        const orderId = payment?.order_id || order?.id;
        const paymentId = payment?.id;
        const orderSnap = orderId ? await adminDb().doc("licenseOrders/" + orderId).get() : null;
        if (!orderSnap?.exists || !paymentId) break; // not an order we created
        const { email, productId } = orderSnap.data();
        const result = await issueLicense({ db: adminDb(), productId, email, orderId, paymentId, source: "razorpay" });
        await orderSnap.ref.set({ status: "paid", paymentId, key: result.key, paidAt: FieldValue.serverTimestamp() }, { merge: true });
        if (result.created) await sendLicenseEmail({ email: result.email, key: result.key, productName: PRODUCTS[productId].name });
        break;
      }

      // A full refund switches the licence off (a partial refund leaves it alone).
      case "refund.processed": {
        const refund = event.payload?.refund?.entity;
        const pay = event.payload?.payment?.entity;
        if (refund?.payment_id && pay && pay.amount_refunded >= pay.amount) {
          await markPaymentRefunded({ db: adminDb(), paymentId: refund.payment_id });
        }
        break;
      }

      default:
        // Other event types (invoice.*, etc.) aren't acted on.
        break;
    }
  } catch (e) {
    console.error("Razorpay webhook handling failed:", e);
    return NextResponse.json({ error: "Handler failed" }, { status: 500 });
  }

  return NextResponse.json({ ok: true });
}
