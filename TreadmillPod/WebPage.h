// WebPage.h - the page the ESP32 serves to your phone.
//
// It is stored inside the firmware as one big string. R"HTML( ... )HTML" is a C++
// "raw string literal": everything between the brackets is taken literally, so the
// HTML doesn't need any escaping of quotes or newlines.
//
// The JavaScript at the bottom asks the ESP32 for new log text twice per second
// (GET /poll?from=N) and sends commands with GET /cmd?c=...

#pragma once

const char WEB_PAGE[] = R"HTML(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Treadmill Pod</title>
<style>
  :root { --bg:#111; --panel:#1c1c1c; --text:#e8e8e8; --dim:#888; --accent:#3fa7ff; --ok:#3ecf6e; --warn:#ffb03f; --bad:#ff5a5a; }
  @media (prefers-color-scheme: light) {
    :root { --bg:#f4f4f4; --panel:#fff; --text:#1a1a1a; --dim:#666; --accent:#0a6fd1; --ok:#14893a; --warn:#b36b00; --bad:#c62828; }
  }
  * { box-sizing:border-box; }
  html, body { margin:0; height:100%; background:var(--bg); color:var(--text);
               font-family:-apple-system, system-ui, Roboto, sans-serif; }
  body { display:flex; flex-direction:column; }
  header { padding:12px 16px; background:var(--panel); border-bottom:1px solid #8883; }
  .speed { font-size:34px; font-weight:700; }
  .speed small { font-size:16px; font-weight:400; color:var(--dim); }
  .row { display:flex; gap:12px; flex-wrap:wrap; font-size:14px; color:var(--dim); margin-top:4px; }
  .badge { padding:1px 8px; border-radius:10px; border:1px solid currentColor; }
  .ok { color:var(--ok); } .warn { color:var(--warn); } .bad { color:var(--bad); }
  #log { flex:1; margin:0; padding:10px 16px; overflow-y:auto; white-space:pre-wrap; word-break:break-word;
         font:13px/1.35 ui-monospace, Menlo, Consolas, monospace; }
  footer { padding:10px 16px 16px; background:var(--panel); border-top:1px solid #8883; }
  form { display:flex; gap:8px; }
  input { flex:1; min-width:0; font-size:16px; padding:10px; border-radius:8px; border:1px solid #8886;
          background:var(--bg); color:var(--text); }
  button { font-size:15px; padding:10px 14px; border-radius:8px; border:0; background:var(--accent); color:#fff; }
  .quick { display:flex; gap:8px; flex-wrap:wrap; margin-top:8px; }
  .quick button { background:transparent; color:var(--accent); border:1px solid var(--accent); padding:6px 12px; }
</style>
</head>
<body>
<header>
  <div class="speed"><span id="kmh">--</span> <small>km/h</small> &nbsp; <span id="pace">--:--</span> <small>/km</small></div>
  <div class="row">
    <span id="watch" class="badge">watch ?</span>
    <span id="sim" class="badge warn" hidden>SIM</span>
    <span>laps <b id="laps">0</b></span>
    <span id="link" class="badge">connecting...</span>
  </div>
</header>

<pre id="log"></pre>

<footer>
  <form id="f">
    <input id="cmd" placeholder="command, e.g. L 3.05" autocomplete="off" autocapitalize="off" autocorrect="off" spellcheck="false">
    <button>Send</button>
  </form>
  <div class="quick">
    <button data-c="s">status</button>
    <button data-c="t">lap test</button>
    <button data-c="sim 10">sim 10</button>
    <button data-c="sim 0">sim off</button>
    <button data-c="h">help</button>
  </div>
</footer>

<script>
  let next = 0;
  const $ = id => document.getElementById(id);
  const log = $('log');

  function pace(kmh) {
    if (kmh < 0.5) return '--:--';
    let total = Math.round(3600 / kmh);          // seconds per km
    return Math.floor(total / 60) + ':' + String(total % 60).padStart(2, '0');
  }

  async function poll() {
    try {
      const r = await fetch('/poll?from=' + next, { cache: 'no-store' });
      const j = await r.json();
      if (j.restarted) log.textContent = '';
      if (j.log) {
        const atBottom = log.scrollTop + log.clientHeight >= log.scrollHeight - 40;
        log.textContent += j.log;
        if (log.textContent.length > 40000) log.textContent = log.textContent.slice(-30000);
        if (atBottom) log.scrollTop = log.scrollHeight;
      }
      next = j.next;
      $('kmh').textContent  = j.kmh.toFixed(1);
      $('pace').textContent = pace(j.kmh);
      $('laps').textContent = j.laps;
      $('sim').hidden = !j.sim;
      $('watch').textContent = j.watch ? 'watch connected' : 'no watch';
      $('watch').className = 'badge ' + (j.watch ? 'ok' : 'warn');
      $('link').textContent = 'online';  $('link').className = 'badge ok';
    } catch (e) {
      $('link').textContent = 'offline'; $('link').className = 'badge bad';
    }
    setTimeout(poll, 500);
  }

  function send(c) {
    c = c.trim();
    if (c) fetch('/cmd?c=' + encodeURIComponent(c), { cache: 'no-store' });
  }

  $('f').addEventListener('submit', e => { e.preventDefault(); send($('cmd').value); $('cmd').value = ''; });
  document.querySelectorAll('.quick button').forEach(b => b.addEventListener('click', () => send(b.dataset.c)));
  poll();
</script>
</body>
</html>
)HTML";
