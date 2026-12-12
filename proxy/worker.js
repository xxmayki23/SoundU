/* Cloudflare Worker-прокси для Wii U:
   - подставляет SERVER_SIDE_CLIENT_ID (не светится на консоли)
   - отдаёт /stream/:id -> редирект на стрим SoundCloud
   - добавляет CORS для старого WebKit Wii U Browser
   Установка: wrangler secret put CLIENT_ID  ИЛИ  wrangler.toml [vars]
   Деплой: npx wrangler deploy
*/
const API_V2 = 'https://api-v2.soundcloud.com';
export default {
  async fetch(req, env) {
    const cid = env.CLIENT_ID || '';
    const url = new URL(req.url);
    const cors = {
      'Access-Control-Allow-Origin': '*',
      'Access-Control-Allow-Methods': 'GET,PUT,OPTIONS',
      'Access-Control-Allow-Headers': 'Authorization, Content-Type',
      'Access-Control-Expose-Headers': 'Location, Content-Type'
    };
    if (req.method === 'OPTIONS') return new Response(null, { headers: cors });

    let target;
    if (url.pathname.startsWith('/hls/')) {
      const id = url.pathname.split('/')[2];
      const tr = await fetch(`${API_V2}/tracks/${id}?client_id=${cid}`, { headers: { 'User-Agent': 'WiiU-SoundCloud/1.0' } });
      const tj = await tr.json().catch(() => null);
      const tcs = tj && tj.media && tj.media.transcodings || [];
      const tc = tcs.find(x => x.format && x.format.protocol === 'hls' && (x.format.mime_type||'').includes('mp4')) || tcs.find(x => x.format && x.format.protocol === 'progressive');
      if (!tc) return new Response('no transcoding', { status: 404, headers: cors });
      const sep = tc.url.includes('?') ? '&' : '?';
      return Response.redirect(tc.url + sep + 'client_id=' + cid, 302);
    }
    if (url.pathname.startsWith('/stream/')) {
      const id = url.pathname.split('/')[2];
      target = `${API_V2}/tracks/${id}/streams?client_id=${cid}&protocol=progressive`;
      const r = await fetch(target, { headers: { 'User-Agent': 'WiiU-SoundCloud/1.0' } });
      const j = await r.json().catch(() => null);
      const mp3 = j && j.progressive && j.progressive.url;
      if (!mp3) return new Response('stream unavailable', { status: 502, headers: cors });
      return Response.redirect(mp3, 302);
    }

    target = new URL(url.pathname.replace(/^\//, '/'), API_V2);
    url.searchParams.forEach((v, k) => { if (k !== 'client_id') target.searchParams.set(k, v); });
    if (cid && !target.searchParams.has('client_id')) target.searchParams.set('client_id', cid);
    const headers = new Headers();
    const auth = req.headers.get('Authorization'); if (auth) headers.set('Authorization', auth);
    const r = await fetch(target.toString(), { method: req.method, headers });
    const body = await r.arrayBuffer();
    return new Response(body, { status: r.status, headers: { ...cors, 'Content-Type': r.headers.get('Content-Type') || 'application/json' } });
  }
};
