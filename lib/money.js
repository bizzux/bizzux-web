// Formats an amount in paise as Indian rupees: 199900 -> "₹1,999", 9995 -> "₹99.95". Pure; safe on server and in the browser.
export function formatRupees(paise) {
  const rupees = paise / 100;
  return "₹" + rupees.toLocaleString("en-IN", { minimumFractionDigits: Number.isInteger(rupees) ? 0 : 2, maximumFractionDigits: 2 });
}
