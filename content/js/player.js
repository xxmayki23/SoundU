/* Плеер: очередь, shuffle/repeat, seek, volume, Media Session-подобные события, история */
window.SC = window.SC || {};
SC.Player = (function () {
  var audio = null, queue = [], index = -1, shuffle = false, repeat = false;
  var listeners = {};
  function on(ev, fn) { (listeners[ev] = listeners[ev] || []).push(fn); }
  function emit(ev, arg) { (listeners[ev] || []).forEach(function (f) { f(arg); }); }
  function current() { return index >= 0 ? queue[index] : null; }
  function saveQueue() { SC.Store.setQueue(queue.map(function (t) { return { id: t.id, title: t.title, user: t.user, artwork_url: t.artwork_url, duration: t.duration, src: t.src || '', stream_url: t.stream_url || '', uri: t.uri || '' }; })); }

  function playAt(i) {
    if (i < 0 || i >= queue.length) return;
    index = i;
    var track = queue[i];
    SC.API.resolveStream(track, function (err, src) {
      if (!src) { emit('error', 'Не удалось получить поток трека'); return; }
      audio.src = src;
      var p = audio.play();
      if (p && p.catch) p.catch(function () { emit('error', 'Браузер заблокировал воспроизведение — нажмите ▶'); });
      SC.Store.addHistory(track);
      emit('track', track); emit('queue', queue); saveQueue();
    });
  }
  function next(manual) {
    if (!queue.length) return;
    if (repeat && !manual) { audio.currentTime = 0; audio.play(); return; }
    var n = shuffle ? Math.floor(Math.random() * queue.length) : index + 1;
    if (n >= queue.length) n = 0;
    playAt(n);
  }
  function prev() {
    if (audio.currentTime > 3) { audio.currentTime = 0; return; }
    playAt(index - 1 < 0 ? queue.length - 1 : index - 1);
  }
  function init(audioEl) {
    audio = audioEl;
    shuffle = !!SC.Store.get('shuffle'); repeat = !!SC.Store.get('repeat');
    audio.volume = SC.Store.get('volume') != null ? SC.Store.get('volume') : 0.8;
    queue = SC.Store.get('queue') || [];
    audio.addEventListener('timeupdate', function () { emit('time', { cur: audio.currentTime * 1000, dur: (audio.duration || 0) * 1000 }); });
    audio.addEventListener('ended', function () { next(false); });
    audio.addEventListener('play', function () { emit('state', true); });
    audio.addEventListener('pause', function () { emit('state', false); });
    audio.addEventListener('error', function () { emit('error', 'Ошибка загрузки аудио. Попробуйте другой трек или прокси.'); });
    emit('queue', queue);
    return {
      on: on, current: current, queue: function () { return queue.slice(); }, index: function () { return index; },
      playList: function (tracks, startIdx) { queue = (tracks || []).slice(); playAt(startIdx || 0); },
      enqueue: function (tracks) { queue = queue.concat(tracks || []); emit('queue', queue); saveQueue(); },
      play: function () { if (current()) audio.play(); else if (queue.length) playAt(0); },
      pause: function () { audio.pause(); },
      toggle: function () { if (!current()) { this.play(); return; } audio.paused ? audio.play() : audio.pause(); },
      next: function () { next(true); }, prev: prev,
      seek: function (ms) { if (audio.duration) audio.currentTime = Math.min(ms / 1000, audio.duration); },
      setVolume: function (v) { audio.volume = Math.max(0, Math.min(1, v)); SC.Store.set('volume', audio.volume); },
      volume: function () { return audio.volume; },
      setShuffle: function (v) { shuffle = v; SC.Store.set('shuffle', v); emit('mode'); },
      setRepeat: function (v) { repeat = v; SC.Store.set('repeat', v); emit('mode'); },
      isShuffle: function () { return shuffle; }, isRepeat: function () { return repeat; },
      clearQueue: function () { queue = []; index = -1; audio.pause(); audio.removeAttribute('src'); emit('queue', queue); emit('track', null); saveQueue(); },
      shuffleQueue: function () { for (var i = queue.length - 1; i > 0; i--) { var j = Math.floor(Math.random() * (i + 1)); var t = queue[i]; queue[i] = queue[j]; queue[j] = t; } emit('queue', queue); saveQueue(); },
      durationMs: function () { return (audio.duration || 0) * 1000; }
    };
  }
  return { init: init };
})();
