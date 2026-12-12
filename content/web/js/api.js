/* Клиент SoundCloud API v1/v2 поверх XMLHttpRequest (Wii U WebKit не знает fetch/промисы повсеместно).
   Ответы приводятся к единому виду: {id,title,user:{username},artwork_url,permalink_url,duration(ms),playback_count,likes_count,genre,description,stream_url,uri} */
window.SC = window.SC || {};
SC.API = (function () {
  var Store = SC.Store;

  function base() {
    var proxy = (Store.get('proxy') || '').replace(/\/$/, '');
    if (proxy) return proxy; // proxy/worker.js: сам добавит client_id
    return Store.get('apiVersion') === 'v1' ? 'https://api.soundcloud.com' : 'https://api-v2.soundcloud.com';
  }
  function withAuth(url) {
    var proxy = Store.get('proxy');
    var cid = Store.get('clientId');
    if (!proxy && cid) url += (url.indexOf('?') < 0 ? '?' : '&') + 'client_id=' + encodeURIComponent(cid);
    var tok = Store.get('token');
    if (tok) url += (url.indexOf('?') < 0 ? '?' : '&') + 'oauth_token=' + encodeURIComponent(tok);
    return url;
  }
  function get(path, params, cb) {
    var url = base() + path, qs = [];
    for (var k in (params || {})) qs.push(encodeURIComponent(k) + '=' + encodeURIComponent(params[k]));
    if (qs.length) url += '?' + qs.join('&');
    url = withAuth(url);
    var xhr = new XMLHttpRequest();
    xhr.open('GET', url, true);
    if (Store.get('token')) xhr.setRequestHeader('Authorization', 'OAuth ' + Store.get('token'));
    xhr.onreadystatechange = function () {
      if (xhr.readyState !== 4) return;
      if (xhr.status >= 200 && xhr.status < 300) {
        try { cb(null, JSON.parse(xhr.responseText)); } catch (e) { cb(new Error('Плохой JSON от API')); }
      } else cb(new Error('API: HTTP ' + xhr.status + ' ' + (xhr.status === 401 ? '(проверьте Client ID)' : '')));
    };
    xhr.onerror = function () { cb(new Error('Нет сети / CORS. Включите прокси в настройках.')); };
    xhr.send(null);
  }
  /* v1 и v2 отдают разную структуру — нормализуем */
  function normTrack(t) {
    if (!t) return null;
    var user = t.user || {};
    var art = t.artwork_url || (t.artwork && t.artwork.miniurl) || '';
    return {
      id: t.id,
      title: t.title || 'Без названия',
      user: { id: user.id, username: user.username || user.name || '—' },
      artwork_url: art ? art.replace('large', 't500x500').replace('-large', '-t500x500') : '',
      permalink_url: t.permalink_url || '',
      duration: t.duration || 0,
      playback_count: t.playback_count || 0,
      likes_count: t.likes_count || t.favoritings_count || 0,
      comment_count: t.comment_count || 0,
      genre: t.genre || '',
      description: t.description || '',
      stream_url: t.stream_url || '',
      uri: t.uri || (t.permalink_url || ''),
      downloadable: !!t.downloadable
    };
  }
  function normList(data, key) {
    var arr = Array.isArray(data) ? data : (data && data.collection) || (key && data[key]) || [];
    return arr.map(normTrack).filter(Boolean);
  }
  function streamUrl(track) {
    if (!track) return '';
    var cid = Store.get('clientId'), proxy = Store.get('proxy');
    if (proxy) {
      // прокси сам резолвит /tracks/:id/stream
      return proxy.replace(/\/$/, '') + '/stream/' + track.id;
    }
    if (track.stream_url) {
      return track.stream_url + (track.stream_url.indexOf('?') < 0 ? '?' : '&') +
        (cid ? 'client_id=' + encodeURIComponent(cid) : '');
    }
    // v2: progressive stream
    return 'https://api-v2.soundcloud.com/tracks/' + track.id + '/streams?client_id=' +
      encodeURIComponent(cid || '') + '&protocol=progressive';
  }
  /* Демо-треки: чтобы клиент работал без Client ID (публичные тестовые MP3) */
  var DEMO = [
    { id: 'demo1', title: 'Demo: Midnight_drive (sample)', user: { username: 'Wii U Demo' }, genre: 'electronic', duration: 60000,
      artwork_url: '', playback_count: 1234, likes_count: 42, description: 'Демо-режим: укажите Client ID в настройках для настоящего SoundCloud.',
      src: 'https://www2.cs.uic.edu/~i101/SoundFiles/BabyElephantWalk60.wav' },
    { id: 'demo2', title: 'Demo: Roger that (sample)', user: { username: 'Wii U Demo' }, genre: 'hiphop', duration: 45000,
      artwork_url: '', playback_count: 987, likes_count: 31, description: 'Демо-режим.',
      src: 'https://www2.cs.uic.edu/~i101/SoundFiles/PinkPanther60.wav' },
    { id: 'demo3', title: 'Demo: Stars (sample)', user: { username: 'Wii U Demo' }, genre: 'ambient', duration: 30000,
      artwork_url: '', playback_count: 654, likes_count: 19, description: 'Демо-режим.',
      src: 'https://www2.cs.uic.edu/~i101/SoundFiles/StarWars60.wav' }
  ];

  return {
    isConfigured: function () { return !!(Store.get('clientId') || Store.get('proxy')); },
    demoTracks: function () { return DEMO.slice(); },
    normTrack: normTrack, streamUrl: streamUrl,
    charts: function (genre, cb) {
      var g = genre && genre !== 'all' ? genre : 'all-music';
      get('/charts/top', { genre: g, limit: 24, kind: 'trending', chart_kind: 'top' }, function (e, d) {
        if (e) return cb(e);
        var items = (d.collection || []).map(function (c) { return normTrack(c.track || c); }).filter(Boolean);
        cb(null, items.length ? items : normList(d));
      });
    },
    latest: function (cb) {
      get('/tracks', { limit: 12, order: 'created_at' }, function (e, d) { cb(e, e ? [] : normList(d)); });
    },
    searchTracks: function (q, offset, cb) {
      var v2 = Store.get('apiVersion') !== 'v1';
      get(v2 ? '/search/tracks' : '/tracks', v2 ? { q: q, limit: 20, offset: offset || 0, app_locale: 'ru' } : { q: q, limit: 20, offset: offset || 0 },
        function (e, d) { cb(e, e ? [] : normList(d), d && d.next_href ? true : false); });
    },
    searchUsers: function (q, cb) { get('/search/users', { q: q, limit: 20 }, function (e, d) { cb(e, e ? [] : (d.collection || d)); }); },
    searchPlaylists: function (q, cb) { get('/search/playlists', { q: q, limit: 20 }, function (e, d) { cb(e, e ? [] : (d.collection || d)); }); },
    track: function (idOrUrl, cb) {
      if (/^\d+$/.test('' + idOrUrl)) get('/tracks/' + idOrUrl, {}, function (e, d) { cb(e, e ? null : normTrack(d)); });
      else get('/resolve', { url: idOrUrl }, function (e, d) { cb(e, e ? null : normTrack(d)); });
    },
    comments: function (id, cb) {
      get('/tracks/' + id + '/comments', { limit: 20 }, function (e, d) {
        if (e) return cb(e, []);
        cb(null, (Array.isArray(d) ? d : d.collection || []).slice(0, 20));
      });
    },
    userTracks: function (userId, cb) { get('/users/' + userId + '/tracks', { limit: 20 }, function (e, d) { cb(e, e ? [] : normList(d)); }); },
    me: function (cb) {
      if (!Store.get('token')) return cb(new Error('Нет OAuth-токена'));
      get('/me', {}, cb);
    },
    like: function (id, cb) { // v1: PUT /me/favorites/:id (нужен токен)
      var xhr = new XMLHttpRequest();
      xhr.open('PUT', withAuth(base() + '/me/favorites/' + id), true);
      xhr.onreadystatechange = function () { if (xhr.readyState === 4) cb(xhr.status < 300 ? null : new Error('HTTP ' + xhr.status)); };
      xhr.onerror = function () { cb(new Error('Сеть')); };
      xhr.send(null);
    },
    resolveStream: function (track, cb) { // v2 progressive: вернуть прямую ссылку на mp3
      if (!track || track.src) return cb(null, track && track.src);
      if (Store.get('apiVersion') !== 'v1' && !Store.get('proxy')) {
        get('/tracks/' + track.id + '/streams', { client_id: Store.get('clientId') }, function (e, d) {
          if (!e && d && d.progressive && d.progressive.url) return cb(null, d.progressive.url);
          cb(null, streamUrl(track)); // fallback: редирект на stream-эндпоинт
        });
      } else cb(null, streamUrl(track));
    }
  };
})();
