-- Scanner station: a stand-alone barcode scanner (ESP32 + scanner module + joystick)
-- that records stock in and out without a phone. Applied as migration scanner_station.
--
-- Scanners are added only here, in the Supabase SQL editor, just like logins:
--   select add_device('Front desk scanner');     -- prints the scanner's access code once
--   select reset_device('Front desk scanner');   -- new code; the old one stops working
--   select remove_device('Front desk scanner');  -- the scanner stops working, history is kept
--
-- A scanner can only record stock in / out (like Adjust mode). It cannot see costs,
-- edit products, or create anything. Each change is stamped with the name tag of the
-- person picked on the scanner ("Ali M.") and the note "Scanner: <name>".
-- Only a SHA-256 hash of the access code is stored.

create table public.devices (
  id uuid primary key default gen_random_uuid(),
  name text not null unique check (char_length(name) between 1 and 40),
  token_hash text not null unique,
  active boolean not null default true,
  created_at timestamptz not null default now(),
  last_seen_at timestamptz
);
alter table public.devices enable row level security;
revoke all on public.devices from anon, authenticated;

-- GS1 / UPC parsing, same rules as the app's barcode.ts:
-- returns {key, gtin, lot, expiry}; key is the GTIN-14 for GS1/UPC/EAN codes, else the raw code.
create or replace function public.gs1_parse(p_raw text) returns jsonb
language plpgsql immutable set search_path = '' as $$
declare
  gs constant text := chr(29);
  fixed constant jsonb := '{"00":18,"01":14,"02":14,"11":6,"12":6,"13":6,"15":6,"16":6,"17":6,"20":2}';
  s text := btrim(regexp_replace(coalesce(p_raw, ''), '[\r\n]+', '', 'g'));
  i int := 1;
  n int;
  ai text;
  len int;
  val text;
  e int;
  bad boolean := false;
  v_gtin text;
  v_lot text;
  v_exp date;
  yy int;
  mm int;
  dd int;
begin
  if s = '' then return null; end if;
  s := regexp_replace(s, '^\][A-Za-z][0-9]', '');
  if left(s, 1) = gs then s := substr(s, 2); end if;

  if s ~ '^\(\d{2,4}\)' then
    select string_agg(m[1] || btrim(m[2]), gs order by ord) into val
    from regexp_matches(s, '\((\d{2,4})\)([^(]*)', 'g') with ordinality as t(m, ord);
    if val is not null then s := val; end if;
  end if;

  if s ~ '^(\d{8}|\d{12,14})$' then
    return jsonb_build_object('key', lpad(s, 14, '0'), 'gtin', lpad(s, 14, '0'));
  end if;

  if s ~ '^01\d{14}' then
    n := length(s);
    while i <= n loop
      if substr(s, i, 1) = gs then i := i + 1; continue; end if;
      ai := substr(s, i, 2);
      if fixed ? ai then
        len := (fixed ->> ai)::int;
        val := substr(s, i + 2, len);
        if length(val) <> len or val !~ '^\d+$' then bad := true; exit; end if;
        if ai = '01' then v_gtin := val; end if;
        if ai = '17' then
          yy := substr(val, 1, 2)::int;
          mm := substr(val, 3, 2)::int;
          dd := substr(val, 5, 2)::int;
          if mm between 1 and 12 then
            begin
              if dd = 0 then
                v_exp := (make_date(2000 + yy, mm, 1) + interval '1 month - 1 day')::date;
              else
                v_exp := make_date(2000 + yy, mm, dd);
              end if;
            exception when others then
              v_exp := null;
            end;
          end if;
        end if;
        i := i + 2 + len;
        continue;
      end if;
      if substr(s, i, 3) in ('240', '241') then
        ai := substr(s, i, 3);
      elsif ai not in ('10', '21', '22', '30', '37', '90') then
        exit;
      end if;
      e := strpos(substr(s, i + length(ai)), gs);
      if e = 0 then
        val := substr(s, i + length(ai));
        i := n + 1;
      else
        val := substr(s, i + length(ai), e - 1);
        i := i + length(ai) + e;
      end if;
      if ai = '10' then v_lot := left(val, 30); end if;
    end loop;
    if not bad and v_gtin is not null then
      return jsonb_strip_nulls(jsonb_build_object('key', v_gtin, 'gtin', v_gtin, 'lot', v_lot, 'expiry', v_exp));
    end if;
  end if;

  return jsonb_build_object('key', left(regexp_replace(s, '\s+', ' ', 'g'), 80));
end;
$$;

create or replace function public.barcode_key(p_code text) returns text
language sql immutable set search_path = '' as $$
  select public.gs1_parse(p_code) ->> 'key';
$$;

create or replace function public._device_auth(p_token text) returns public.devices
language plpgsql security definer set search_path = '' as $$
declare
  v_dev public.devices;
begin
  select * into v_dev from public.devices
  where active and token_hash = encode(extensions.digest(coalesce(p_token, ''), 'sha256'), 'hex');
  if not found then
    raise exception 'Scanner not recognized. Check its access code.';
  end if;
  if v_dev.last_seen_at is null or v_dev.last_seen_at < now() - interval '1 minute' then
    update public.devices set last_seen_at = now() where id = v_dev.id;
  end if;
  return v_dev;
end;
$$;

-- Startup check: scanner name + the name tags people can pick from.
create or replace function public.device_hello(p_token text) returns jsonb
language plpgsql security definer set search_path = '' as $$
declare
  v_dev public.devices := public._device_auth(p_token);
begin
  return jsonb_build_object(
    'device', v_dev.name,
    'people', coalesce((select jsonb_agg(initials order by initials) from public.staff where active and initials is not null), '[]'::jsonb)
  );
end;
$$;

-- Look up a scanned code: product, lot / expiry read from the barcode, and the product's lots.
create or replace function public.device_scan(p_token text, p_code text) returns jsonb
language plpgsql security definer set search_path = '' as $$
declare
  v_dev public.devices := public._device_auth(p_token);
  v_scan jsonb := public.gs1_parse(p_code);
  v_prod public.products;
  v_lot text;
  v_match uuid;
begin
  if v_scan is null then raise exception 'Empty scan'; end if;
  select * into v_prod from public.products
  where barcode is not null and public.barcode_key(barcode) = v_scan ->> 'key'
  order by name limit 1;
  if not found then
    return jsonb_build_object('found', false, 'key', v_scan ->> 'key');
  end if;

  v_lot := upper(btrim(v_scan ->> 'lot'));
  if v_lot <> '' then
    select id into v_match from public.product_lots where product_id = v_prod.id and lot_number = v_lot;
  end if;

  return jsonb_strip_nulls(jsonb_build_object(
    'found', true,
    'product', jsonb_build_object('id', v_prod.id, 'name', v_prod.name, 'unit', v_prod.unit,
                                  'qty', v_prod.quantity, 'track', v_prod.track_lots),
    'lot', nullif(v_lot, ''),
    'expiry', v_scan ->> 'expiry',
    'lot_match', v_match,
    'lots', coalesce((
      select jsonb_agg(jsonb_build_object('id', l.id, 'lot', l.lot_number, 'expiry', l.expiration_date,
                                          'qty', l.quantity, 'expired', l.expiration_date < current_date)
                       order by l.expiration_date, l.created_at)
      from (select * from public.product_lots where product_id = v_prod.id
            order by (quantity > 0) desc, expiration_date, created_at limit 8) l
    ), '[]'::jsonb)
  ));
end;
$$;

-- Record stock in or out from a scanner, as the person picked on the scanner.
create or replace function public.device_move(
  p_token text, p_by text, p_product_id uuid, p_direction text, p_qty numeric,
  p_reason text default null, p_lot_id uuid default null, p_lot text default null, p_expiry date default null
) returns jsonb
language plpgsql security definer set search_path = '' as $$
declare
  v_dev public.devices := public._device_auth(p_token);
  v_uid uuid;
  v_prod public.products;
  v_lotrow public.product_lots;
  v_lot text := upper(btrim(coalesce(p_lot, '')));
  v_exp date := p_expiry;
  v_reason text := coalesce(nullif(p_reason, ''), 'used');
  v_note text := 'Scanner: ' || v_dev.name;
begin
  select user_id into v_uid from public.staff where active and initials = p_by limit 1;
  if v_uid is null then raise exception 'Pick who is scanning'; end if;
  if p_direction not in ('in', 'out') then raise exception 'Choose In or Out'; end if;
  if p_qty is null or p_qty <= 0 or p_qty > 999 then raise exception 'Enter how many'; end if;
  if p_direction = 'out' and v_reason not in ('used', 'wasted', 'expired') then raise exception 'Unknown reason'; end if;

  select * into v_prod from public.products where id = p_product_id;
  if not found then raise exception 'Product not found'; end if;

  -- Act as that person for this call so the existing rules and name-tag stamps apply.
  perform set_config('request.jwt.claims', jsonb_build_object('sub', v_uid, 'role', 'authenticated')::text, true);
  perform set_config('request.jwt.claim.sub', v_uid::text, true);

  if p_lot_id is not null then
    select * into v_lotrow from public.product_lots where id = p_lot_id and product_id = v_prod.id;
    if not found then raise exception 'Lot not found'; end if;
  elsif v_lot <> '' then
    select * into v_lotrow from public.product_lots where product_id = v_prod.id and lot_number = v_lot;
  end if;

  if v_prod.track_lots then
    if p_direction = 'in' then
      if v_lotrow.id is not null then
        v_lot := v_lotrow.lot_number;
        v_exp := coalesce(v_exp, v_lotrow.expiration_date);
      end if;
      if v_lot = '' then raise exception 'Scan the 2D code that has the lot, or pick a lot'; end if;
      if v_exp is null then raise exception 'No expiration for lot %. Receive it on the phone.', v_lot; end if;
      perform public.receive_stock(v_prod.id, v_lot, v_exp, p_qty, v_note);
    else
      if v_lotrow.id is null then raise exception 'Confirm the lot first'; end if;
      perform public.use_stock(v_lotrow.id, p_qty, v_reason, v_note);
    end if;
  elsif p_direction = 'in' then
    perform public.adjust_stock(v_prod.id, p_qty, 'received', v_note);
  else
    perform public.adjust_stock(v_prod.id, -p_qty, v_reason, v_note);
  end if;

  perform set_config('request.jwt.claims', '', true);
  perform set_config('request.jwt.claim.sub', '', true);

  select * into v_prod from public.products where id = p_product_id;
  return jsonb_build_object('ok', true, 'name', v_prod.name, 'qty', v_prod.quantity, 'unit', v_prod.unit);
end;
$$;

-- SQL-editor only: add / reset / remove scanners.
create or replace function public.add_device(p_name text) returns text
language plpgsql security definer set search_path = '' as $$
declare
  v_token text := 'msd_' || encode(extensions.gen_random_bytes(24), 'hex');
begin
  insert into public.devices (name, token_hash)
  values (btrim(p_name), encode(extensions.digest(v_token, 'sha256'), 'hex'));
  return 'Access code for ' || btrim(p_name) || ' (shown only once): ' || v_token;
end;
$$;

create or replace function public.reset_device(p_name text) returns text
language plpgsql security definer set search_path = '' as $$
declare
  v_token text := 'msd_' || encode(extensions.gen_random_bytes(24), 'hex');
begin
  update public.devices set token_hash = encode(extensions.digest(v_token, 'sha256'), 'hex'), active = true
  where name = btrim(p_name);
  if not found then raise exception 'No scanner named %', p_name; end if;
  return 'New access code for ' || btrim(p_name) || ' (shown only once): ' || v_token;
end;
$$;

create or replace function public.remove_device(p_name text) returns text
language plpgsql security definer set search_path = '' as $$
begin
  update public.devices set active = false where name = btrim(p_name);
  if not found then raise exception 'No scanner named %', p_name; end if;
  return 'Removed scanner ' || btrim(p_name) || ' (history is kept)';
end;
$$;

revoke execute on function public._device_auth(text) from public, anon, authenticated;
revoke execute on function public.add_device(text) from public, anon, authenticated;
revoke execute on function public.reset_device(text) from public, anon, authenticated;
revoke execute on function public.remove_device(text) from public, anon, authenticated;
revoke execute on function public.gs1_parse(text) from public, anon;
revoke execute on function public.barcode_key(text) from public, anon;
grant execute on function public.gs1_parse(text) to authenticated;
grant execute on function public.barcode_key(text) to authenticated;
revoke execute on function public.device_hello(text) from public;
revoke execute on function public.device_scan(text, text) from public;
revoke execute on function public.device_move(text, text, uuid, text, numeric, text, uuid, text, date) from public;
grant execute on function public.device_hello(text) to anon, authenticated;
grant execute on function public.device_scan(text, text) to anon, authenticated;
grant execute on function public.device_move(text, text, uuid, text, numeric, text, uuid, text, date) to anon, authenticated;
