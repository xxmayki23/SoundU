/* UI: рендер списков, детали трека, навигация с GamePad (стрелки + A/B/X/Y/L/R), тосты */
(function () {
  var $ = function (s, r) { return (r || document).querySelector(s); };
  var $$ = function (s, r) { return Array.prototype.slice.call((r || document).querySelectorAll(s)); };
  var audio = $('#audio');
  var player = SC.Player.init(audio);
  var currentView = 'home', lastResults = [], searchOffset = 0, searchType = 'tracks', searchQuery = '', detailTrack = null, genre = 'all', seeking = false;

  function esc(s) { return ('' + (s || '')).replace(/[<>&"]/g, function (c) { return { '<': '&lt;', '>': '&gt;', '&': '&amp;', '"': '&quot;' }[c]; }); }
  function fmtTime(ms) { ms = Math.max(0, ms || 0); var s = Math.floor(ms / 1000); return Math.floor(s / 60) + ':' + ('0' + (s % 60)).slice(-2); }
  function fmtNum(n) { n = n || 0; return n >= 1e6 ? (n / 1e6).toFixed(1) + 'M' : n >= 1e3 ? (n / 1e3).toFixed(1) + 'K' : '' + n; }
  function art(t, size) {
    var a = t.artwork_url || '';
    if (!a) return 'data:image/svg+xml;utf8,' + encodeURIComponent('<svg xmlns="http://www.w3.org/2000/svg" width="200" height="200"><rect width="200" height="200" fill="#ff5500"/><text x="50%" y="55%" font-size="42" fill="#fff" text-anchor="middle" font-family="Arial">♪</text></svg>');
    return a.replace('t500x500', size || '').replace('-large', '');
  }
  var toastTimer = null;
  function toast(msg) { var el = $('#toast'); el.textContent = msg; el.className = 'show'; clearTimeout(toastTimer); toastTimer = setTimeout(function () { el.className = ''; }, 2200); }
  function netOk(ok) { var el = $('#net-state'); el.textContent = ok ? '● сеть' : '● нет сети'; el.className = 'net' + (ok ? '' : ' bad'); }

  /* ---------- Рендер треков ---------- */
  function isPlaying(t) { var c = player.current(); return c && c.id === t.id; }
  function cardHTML(t) {
    return '<article class="card focusable'+(isPlaying(t)?' playing':'')+'" data-id="'+esc(t.id)+'" tabindex="-1">' +
      '<img src="'+esc(art(t))+'" alt="">' +
      '<div class="ct">'+esc(t.title)+'</div><div class="cu">'+esc(t.user && t.user.username)+'</div>' +
      '<div class="stats">▶ '+fmtNum(t.playback_count)+' &nbsp; ♥ '+fmtNum(t.likes_count)+' &nbsp; '+fmtTime(t.duration)+'</div></article>';
  }
  function rowHTML(t, i, listId) {
    var liked = SC.Store.isLiked(t.id);
    return '<div class="row-item focusable'+(isPlaying(t)?' playing':'')+'" data-id="'+esc(t.id)+'" data-idx="'+i+'" data-list="'+listId+'" tabindex="-1">' +
      '<img src="'+esc(art(t))+'" alt=""><div><div class="rt">'+esc(t.title)+'</div><div class="rm">'+esc(t.user && t.user.username)+' · '+esc(t.genre || '')+'</div></div>' +
      '<span class="sp"></span><span class="dur">'+fmtTime(t.duration)+'</span>' +
      '<button class="icon-btn like" data-like="'+esc(t.id)+'" title="Лайк">'+(liked?'♥':'♡')+'</button>' +
      '<button class="icon-btn play" data-play="'+esc(t.id)+'" title="Играть">▶</button></div>';
  }
  function renderList(el, tracks, listId) {
    el.innerHTML = tracks.length ? tracks.map(function (t, i) { return rowHTML(t, i, listId); }).join('') :
      '<p class="hint">Пусто. '+ (SC.API.isConfigured() ? 'Попробуйте другой запрос.' : 'Укажите Client ID в настройках или включите демо-режим.') +'</p>';
    bindTrackClicks(el, tracks);
  }
  /* клики по карточкам/строкам: делегирование на контейнере */
  function bindTrackClicks(container, tracks) {
    container.onclick = function (ev) {
      var likeBtn = ev.target.closest ? ev.target.closest('[data-like]') : null;
      var item = ev.target.closest ? ev.target.closest('[data-id]') : null;
      if (likeBtn) {
        var lt = tracks.filter(function (t) { return '' + t.id === likeBtn.getAttribute('data-like'); })[0];
        if (lt) { var on = SC.Store.toggleLike(lt); likeBtn.textContent = on ? '♥' : '♡'; toast(on ? 'Добавлено в понравившиеся' : 'Удалено из понравившихся'); renderLibrary(); }
        return;
      }
      if (!item) return;
      var idx = item.getAttribute('data-idx');
      var track = idx != null ? tracks[+idx] : tracks.filter(function (t) { return '' + t.id === item.getAttribute('data-id'); })[0];
      if (!track) return;
      if (ev.target.closest && ev.target.closest('[data-play]')) { player.playList(tracks, tracks.indexOf(track)); }
      else openDetail(track, tracks);
    };
  }

  /* ---------- Главная ---------- */
  function loadHome() {
    var grid = $('#home-grid'), list = $('#new-list');
    if (!SC.API.isConfigured()) {
      var demo = SC.API.demoTracks();
      grid.innerHTML = demo.map(cardHTML).join(''); renderList(list, demo, 'demo'); bindTrackClicks(grid, demo);
      $('#search-meta').textContent = 'Демо-режим: укажите Client ID в настройках.';
      return;
    }
    grid.innerHTML = '<p class="hint">Загрузка чартов…</p>';
    SC.API.charts(genre, function (e, tracks) {
      netOk(!e);
      if (e) { grid.innerHTML = '<p class="hint">Ошибка: '+esc(e.message)+'</p>'; return; }
      grid.innerHTML = tracks.length ? tracks.map(cardHTML).join('') : '<p class="hint">Чарты пусты для этого жанра.</p>';
      bindTrackClicks(grid, tracks); lastResults = tracks;
      $('#btn-hero-play').onclick = function () { player.playList(tracks, 0); toast('Играет подборку чартов'); };
    });
    SC.API.latest(function (e, tracks) {
      if (e) { list.innerHTML = '<p class="hint">'+esc(e.message)+'</p>'; return; }
      renderList(list, tracks, 'latest');
    });
  }

  /* ---------- Поиск ---------- */
  function doSearch(append) {
    var q = $('#search-input').value.trim();
    if (!q) { toast('Введите запрос'); return; }
    searchQuery = q; if (!append) { searchOffset = 0; lastResults = []; }
    var box = $('#search-results');
    if (!append) box.innerHTML = '<p class="hint">Поиск…</p>';
    $('#search-meta').textContent = 'Поиск: «' + q + '»';
    var cb = function (e, tracks, more) {
      netOk(!e);
      if (e) { box.innerHTML = '<p class="hint">Ошибка: ' + esc(e.message) + '</p>'; return; }
      lastResults = append ? lastResults.concat(tracks) : tracks;
      if (searchType === 'tracks') { renderList(box, lastResults, 'search'); $('#btn-more').className = 'btn focusable' + (more ? '' : ' hidden'); }
      else if (searchType === 'users') {
        box.innerHTML = tracks.length ? tracks.map(function (u) {
          return '<div class="row-item focusable" data-user="'+esc(u.id)+'"><img src="'+esc(art({artwork_url:u.avatar_url||u.artwork_url}))+'"><div><div class="rt">'+esc(u.username||u.name)+'</div><div class="rm">'+esc(u.permalink_url||'')+'</div></div></div>';
        }).join('') : '<p class="hint">Никого не найдено</p>';
        box.onclick = function (ev) {
          var it = ev.target.closest && ev.target.closest('[data-user]'); if (!it) return;
          SC.API.userTracks(it.getAttribute('data-user'), function (e2, ts) {
            if (e2) return toast(e2.message);
            if (ts.length) player.playList(ts, 0); else toast('У этого пользователя нет публичных треков');
          });
        };
      } else {
        box.innerHTML = tracks.length ? tracks.map(function (p) {
          var t = (p.tracks && p.tracks[0]) || {}; 
          return '<div class="row-item focusable" data-pl="'+esc(p.id)+'"><img src="'+esc(art({artwork_url:p.artwork_url||t.artwork_url}))+'"><div><div class="rt">'+esc(p.title)+'</div><div class="rm">'+esc(p.track_count||(p.tracks||[]).length)+' треков</div></div></div>';
        }).join('') : '<p class="hint">Плейлисты не найдены</p>';
        box.onclick = function (ev) {
          var it = ev.target.closest && ev.target.closest('[data-pl]'); if (!it) return;
          toast('Откройте плейлист на soundcloud.com — API v2 отдаёт его треки только срезом resolve');
        };
      }
      searchOffset += tracks.length;
    };
    if (searchType === 'tracks') SC.API.searchTracks(q, searchOffset, cb);
    else if (searchType === 'users') SC.API.searchUsers(q, cb);
    else SC.API.searchPlaylists(q, cb);
  }

  /* ---------- Детали трека ---------- */
  function drawWave(track) {
    var c = $('#waveform'), ctx = c.getContext && c.getContext('2d'); if (!ctx) return;
    ctx.clearRect(0, 0, c.width, c.height);
    var seed = 0; var s = '' + track.id; for (var i = 0; i < s.length; i++) seed = (seed * 31 + s.charCodeAt(i)) >>> 0;
    function rnd() { seed = (seed * 1664525 + 1013904223) >>> 0; return seed / 4294967296; }
    ctx.fillStyle = '#ff5500';
    for (var x = 6; x < c.width - 6; x += 7) {
      var h = 8 + rnd() * (c.height - 20);
      ctx.globalAlpha = 0.45 + rnd() * 0.55;
      ctx.fillRect(x, (c.height - h) / 2, 4, h);
    }
    ctx.globalAlpha = 1;
    $('#waveform').onclick = function (ev) {
      var r = c.getBoundingClientRect(); var ratio = (ev.clientX - r.left) / r.width;
      player.seek(ratio * player.durationMs()); toast('Перемотка на ' + fmtTime(ratio * player.durationMs()));
    };
  }
  function openDetail(track, list) {
    detailTrack = track;
    $('#detail-art').src = art(track, 't500x500');
    $('#detail-title').textContent = track.title;
    $('#detail-user').textContent = (track.user && track.user.username) || '';
    $('#detail-meta').textContent = fmtTime(track.duration) + '  ·  ▶ ' + fmtNum(track.playback_count) + '  ·  ♥ ' + fmtNum(track.likes_count) + (track.genre ? '  ·  ' + track.genre : '');
    $('#detail-desc').textContent = track.description || 'Без описания.';
    $('#detail-like').textContent = SC.Store.isLiked(track.id) ? '♥ В понравившихся' : '♡ Лайк';
    $('#detail-play').onclick = function () { player.playList(list && list.length ? list : [track], list ? Math.max(0, list.indexOf(track)) : 0); };
    $('#detail-queue').onclick = function () { player.enqueue([track]); toast('Добавлено в очередь'); };
    $('#detail-like').onclick = function () { var on = SC.Store.toggleLike(track); this.textContent = on ? '♥ В понравившихся' : '♡ Лайк'; if (on && SC.Store.get('token')) SC.API.like(track.id, function () {}); renderLibrary(); };
    drawWave(track);
    var d = $('#detail'); d.classList.remove('hidden');
    $('#detail-comments').innerHTML = '<p class="hint">Загрузка…</p>';
    if (SC.API.isConfigured() && /^\d+$/.test('' + track.id)) {
      SC.API.comments(track.id, function (e, cs) {
        $('#detail-comments').innerHTML = e ? '<p class="hint">'+esc(e.message)+'</p>' :
          cs.length ? cs.map(function (c) { return '<div class="comment"><div class="ca">'+esc(c.user && (c.user.username||c.user))+' · '+fmtTime(c.timestamp||0)+'</div>'+esc(c.body||'')+'</div>'; }).join('') : '<p class="hint">Комментариев нет</p>';
      });
    } else $('#detail-comments').innerHTML = '<p class="hint">В демо-режиме комментарии недоступны.</p>';
    focusFirst(d);
  }
  function closeDetail() { $('#detail').classList.add('hidden'); $('#queue-panel').classList.add('hidden'); }

  /* ---------- Библиотека ---------- */
  function renderLibrary() {
    renderList($('#liked-list'), SC.Store.get('liked') || [], 'liked');
    renderList($('#history-list'), SC.Store.get('history') || [], 'history');
    if (SC.Store.get('token')) {
      $('#profile-box').innerHTML = '<p class="hint">Загрузка профиля…</p>';
      SC.API.me(function (e, me) {
        $('#profile-box').innerHTML = e ? '<p class="hint">Профиль: '+esc(e.message)+'</p>' :
          '<div class="row-item"><img src="'+esc(art({artwork_url:me.avatar_url}))+'"><div><div class="rt">'+esc(me.username)+'</div><div class="rm">'+esc(me.permalink_url||'')+' · '+fmtNum(me.track_count)+' треков · '+fmtNum(me.followers_count)+' подписчиков</div></div></div>';
      });
    }
  }

  /* ---------- Очередь ---------- */
  function renderQueue() {
    var q = player.queue(), idx = player.index();
    var el = $('#queue-list');
    el.innerHTML = q.length ? q.map(function (t, i) { return rowHTML(t, i, 'queue') + ''; }).join('') : '<p class="hint">Очередь пуста</p>';
    el.querySelectorAll('.row-item').forEach(function (r, i) { if (i === idx) r.classList.add('playing'); });
    el.onclick = function (ev) {
      var item = ev.target.closest && ev.target.closest('.row-item'); if (!item) return;
      var i = +item.getAttribute('data-idx'); player.playList(q, i);
      SC.API && null;
    };
    $('#queue-count').textContent = q.length || '';
  }

  /* ---------- Плеер UI ---------- */
  function syncPlayerUI() {
    var t = player.current();
    $('#np-art').src = t ? art(t) : art({ artwork_url: '' });
    $('#np-title').textContent = t ? t.title : 'Ничего не играет';
    $('#np-user').textContent = t && t.user ? t.user.username : '';
    $('#btn-play').textContent = audio.paused ? '▶' : '❚❚';
    $('#btn-shuffle').className = 'pbtn focusable' + (player.isShuffle() ? ' on' : '');
    $('#btn-repeat').className = 'pbtn focusable' + (player.isRepeat() ? ' on' : '');
    $('#btn-like-current').textContent = t && SC.Store.isLiked(t.id) ? '♥' : '♡';
    $('#volume').value = Math.round(player.volume() * 100);
    renderQueue();
  }
  player.on('track', function () { syncPlayerUI(); loadHomeKeep(); });
  player.on('state', syncPlayerUI);
  player.on('queue', function () { renderQueue(); });
  player.on('mode', syncPlayerUI);
  player.on('error', function (m) { toast(m); });
  player.on('time', function (info) {
    $('#t-cur').textContent = fmtTime(info.cur); $('#t-dur').textContent = fmtTime(info.dur || (player.current() && player.current().duration));
    if (!seeking && info.dur) $('#seek').value = Math.round(info.cur / info.dur * 1000);
    updateWaveProgress(info);
  });
  var loadTick = 0;
  function loadHomeKeep() { /* обновить подсветку играющего трека без перезагрузки чартов */ if (++loadTick % 1 === 0) { if (currentView === 'library') renderLibrary(); } }
  function updateWaveProgress(info) {
    var d = $('#detail'); if (d.classList.contains('hidden') || !detailTrack || !player.current() || player.current().id !== detailTrack.id) return;
    // прогресс поверх waveform: перерисовка порции до текущей позиции
    var c = $('#waveform'); if (!c || !info.dur) return;
    var ctx = c.getContext('2d'); if (!ctx) return;
    var x = 6 + (info.cur / info.dur) * (c.width - 12);
    ctx.fillStyle = 'rgba(255,255,255,0.85)'; ctx.fillRect(x, 0, 2, c.height);
  }

  /* ---------- Навигация / вкладки ---------- */
  function showView(name) {
    closeDetail();
    currentView = name;
    $$('.tab').forEach(function (t) { t.classList.toggle('active', t.getAttribute('data-view') === name); });
    $$('.view').forEach(function (v) { v.classList.toggle('active', v.id === 'view-' + name); });
    if (name === 'library') renderLibrary();
    if (name === 'home') loadHome();
    if (name === 'settings') fillSettings();
    focusFirst($('#view-' + name));
  }
  $$('.tab').forEach(function (t) { t.addEventListener('click', function () { showView(t.getAttribute('data-view')); }); });

  /* Фокус с GamePad: стрелки двигают по геометрии видимых элементов */
  var focusedEl = null;
  function visibleFocusable(root) {
    return $$('.focusable, .card, .row-item', root || document).filter(function (el) {
      var r = el.getBoundingClientRect(); var st = getComputedStyle(el);
      return r.width > 0 && r.height > 0 && st.visibility !== 'hidden' && !el.classList.contains('hidden') &&
        el.offsetParent !== null || el.classList.contains('card');
    });
  }
  function setFocus(el) {
    if (focusedEl) focusedEl.classList.remove('focused');
    focusedEl = el;
    if (el) { el.classList.add('focused'); try { el.focus({ preventScroll: true }); } catch (e) {} el.scrollIntoView({ block: 'nearest' }); }
  }
  function focusFirst(root) { var els = visibleFocusable(root); if (els.length) setFocus(els[0]); }
  function moveFocus(dir) {
    var els = visibleFocusable(document);
    var scope = !$('#detail').classList.contains('hidden') ? $('#detail') : (!$('#queue-panel').classList.contains('hidden') ? $('#queue-panel') : null);
    if (scope) els = visibleFocusable(scope);
    if (!els.length) return;
    if (!focusedEl || els.indexOf(focusedEl) < 0) { setFocus(els[0]); return; }
    var cur = focusedEl.getBoundingClientRect(), cx = cur.left + cur.width / 2, cy = cur.top + cur.height / 2;
    var best = null, bestScore = 1e18;
    els.forEach(function (el) {
      if (el === focusedEl) return;
      var r = el.getBoundingClientRect(), x = r.left + r.width / 2, y = r.top + r.height / 2;
      var dx = x - cx, dy = y - cy;
      if (dir === 'right' && dx <= 4) return; if (dir === 'left' && dx >= -4) return;
      if (dir === 'down' && dy <= 4) return; if (dir === 'up' && dy >= -4) return;
      var primary = (dir === 'left' || dir === 'right') ? Math.abs(dx) : Math.abs(dy);
      var secondary = (dir === 'left' || dir === 'right') ? Math.abs(dy) : Math.abs(dx);
      var score = primary * 2 + secondary * 3;
      if (score < bestScore) { bestScore = score; best = el; }
    });
    if (best) setFocus(best);
  }
  function activateFocused() {
    if (!focusedEl) return;
    if (focusedEl.tagName === 'INPUT' || focusedEl.tagName === 'SELECT') { focusedEl.focus(); return; }
    focusedEl.click();
    if (focusedEl.classList.contains('card') || focusedEl.classList.contains('row-item')) {
      // клик уже обработан делегированным обработчиком контейнера
    }
  }
  document.addEventListener('keydown', function (ev) {
    var tag = (ev.target && ev.target.tagName) || '';
    var typing = tag === 'INPUT' || tag === 'TEXTAREA' || tag === 'SELECT';
    var k = ev.key;
    if (k === 'ArrowRight' || k === 'ArrowLeft' || k === 'ArrowUp' || k === 'ArrowDown') {
      if (typing && (k === 'ArrowLeft' || k === 'ArrowRight')) return; // курсор в поле ввода
      ev.preventDefault(); moveFocus(k.replace('Arrow', '').toLowerCase()); return;
    }
    if (k === 'Enter' && !typing) { ev.preventDefault(); activateFocused(); return; }
    // Wii U GamePad: B часто = Backspace/Escape вне полей ввода
    if ((k === 'Escape' || (k === 'Backspace' && !typing))) {
      ev.preventDefault();
      if (!$('#queue-panel').classList.contains('hidden') || !$('#detail').classList.contains('hidden')) closeDetail();
      else if (currentView !== 'home') showView('home');
      return;
    }
    if (typing) return;
    var views = ['home', 'search', 'library', 'settings'];
    if (k === '[' || k === 'PageUp') showView(views[(views.indexOf(currentView) + views.length - 1) % views.length]);
    if (k === ']' || k === 'PageDown') showView(views[(views.indexOf(currentView) + 1) % views.length]);
    if (k === 'y' || k === 'Y' || k === 'у' || k === 'У') { showView('search'); setTimeout(function () { $('#search-input').focus(); }, 50); }
    if (k === 'x' || k === 'X' || k === 'ч' || k === 'Ч') player.toggle();
    if (k === 'v' || k === 'V') { player.next(); }
    if (k === 'z' || k === 'Z') { player.prev(); }
    if (k === '+' || k === '=') player.setVolume(player.volume() + 0.1);
    if (k === '-' || k === '_') player.setVolume(player.volume() - 0.1);
    if (k === ' ') { ev.preventDefault(); player.toggle(); }
  });

  /* ---------- Привязка контролов ---------- */
  $('#btn-play').onclick = function () { player.toggle(); };
  $('#btn-next').onclick = function () { player.next(); };
  $('#btn-prev').onclick = function () { player.prev(); };
  $('#btn-shuffle').onclick = function () { player.setShuffle(!player.isShuffle()); toast(player.isShuffle() ? 'Shuffle: вкл' : 'Shuffle: выкл'); };
  $('#btn-repeat').onclick = function () { player.setRepeat(!player.isRepeat()); toast(player.isRepeat() ? 'Repeat: вкл' : 'Repeat: выкл'); };
  $('#btn-like-current').onclick = function () { var t = player.current(); if (!t) return toast('Сначала выберите трек'); SC.Store.toggleLike(t); syncPlayerUI(); renderLibrary(); };
  $('#btn-queue').onclick = function () { renderQueue(); $('#queue-panel').classList.remove('hidden'); focusFirst($('#queue-panel')); };
  $('#queue-close').onclick = closeDetail;
  $('#detail-close').onclick = closeDetail;
  $('#queue-clear').onclick = function () { player.clearQueue(); renderQueue(); };
  $('#queue-shuffle').onclick = function () { player.shuffleQueue(); toast('Очередь перемешана'); };
  $('#seek').addEventListener('input', function () { seeking = true; $('#t-cur').textContent = fmtTime(this.value / 1000 * player.durationMs()); });
  $('#seek').addEventListener('change', function () { seeking = false; player.seek(this.value / 1000 * player.durationMs()); });
  $('#volume').addEventListener('input', function () { player.setVolume(this.value / 100); });
  $('#btn-hero-search').onclick = function () { showView('search'); setTimeout(function () { $('#search-input').focus(); }, 50); };
  $('#btn-clear-history').onclick = function () { SC.Store.clearHistory(); renderLibrary(); toast('История очищена'); };
  document.addEventListener('click', function (ev) {
    if (ev.target.classList && ev.target.classList.contains('pill') && ev.target.parentNode.id === 'chart-pills') {
      $$('#chart-pills .pill').forEach(function (p) { p.classList.remove('active'); });
      ev.target.classList.add('active'); genre = ev.target.getAttribute('data-genre'); loadHome();
    }
    if (ev.target.classList && ev.target.classList.contains('pill') && ev.target.parentNode.id === 'search-type') {
      $$('#search-type .pill').forEach(function (p) { p.classList.remove('active'); });
      ev.target.classList.add('active'); searchType = ev.target.getAttribute('data-type');
      if (searchQuery) doSearch(false);
    }
  });
  $('#search-form').addEventListener('submit', function (ev) { ev.preventDefault(); doSearch(false); });
  $('#btn-more').onclick = function () { doSearch(true); };

  /* ---------- Настройки ---------- */
  function fillSettings() {
    $('#set-client-id').value = SC.Store.get('clientId') || '';
    $('#set-api-version').value = SC.Store.get('apiVersion') || 'v2';
    $('#set-proxy').value = SC.Store.get('proxy') || '';
    $('#set-token').value = SC.Store.get('token') || '';
    $('#set-autolike').checked = !!SC.Store.get('autoHistory');
  }
  $('#btn-save-settings').onclick = function () {
    SC.Store.set('clientId', $('#set-client-id').value.trim());
    SC.Store.set('apiVersion', $('#set-api-version').value);
    SC.Store.set('proxy', $('#set-proxy').value.trim());
    SC.Store.set('token', $('#set-token').value.trim());
    SC.Store.set('autoHistory', $('#set-autolike').checked);
    $('#settings-status').textContent = 'Сохранено. Перезагрузите главную (вкладка «Главная»).';
    $('#settings-status').className = 'status'; toast('Настройки сохранены');
  };
  $('#btn-test-api').onclick = function () {
    var st = $('#settings-status'); st.textContent = 'Проверка…'; st.className = 'status';
    SC.API.charts('all', function (e, tracks) {
      if (e) { st.textContent = 'Ошибка: ' + e.message; st.className = 'status bad'; netOk(false); }
      else { st.textContent = 'OK: получено треков — ' + tracks.length; netOk(true); }
    });
  };
  $('#btn-demo').onclick = function () {
    SC.Store.set('clientId', ''); SC.Store.set('proxy', ''); fillSettings();
    $('#settings-status').textContent = 'Демо-режим включён. Откройте «Главную».';
    toast('Демо-режим');
  };

  /* Перехват ошибок сети */
  window.addEventListener('offline', function () { netOk(false); toast('Сеть недоступна'); });
  window.addEventListener('online', function () { netOk(true); });

  fillSettings();
  syncPlayerUI();
  loadHome();
  focusFirst(document);
})();
