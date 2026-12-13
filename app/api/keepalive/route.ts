// Called once a day by the Vercel cron in vercel.json. It makes one tiny database call
// so the free Supabase project never sits idle long enough to be paused.
const url = process.env.NEXT_PUBLIC_SUPABASE_URL || "https://epbpfkkktwwvblnzxenm.supabase.co"
const key = process.env.NEXT_PUBLIC_SUPABASE_PUBLISHABLE_KEY || "sb_publishable_retVr2FwuIk45iGf4s67JQ_mA1mbRyX"

export const dynamic = "force-dynamic"

export async function GET(request: Request) {
  // Vercel sends "Authorization: Bearer <CRON_SECRET>" with cron calls; anyone else is turned away.
  const secret = process.env.CRON_SECRET
  if (!secret || request.headers.get("authorization") !== `Bearer ${secret}`) {
    return new Response("Not found", { status: 404 })
  }
  try {
    const res = await fetch(`${url}/rest/v1/rpc/keepalive`, {
      method: "POST",
      headers: { apikey: key, "Content-Type": "application/json" },
      body: "{}",
      cache: "no-store",
    })
    return Response.json({ ok: res.ok }, { status: res.ok ? 200 : 502 })
  } catch {
    return Response.json({ ok: false }, { status: 502 })
  }
}
