/* Локальное хранилище: настройки, лайки, история, очередь (localStorage Wii U Browser) */
window.SC = window.SC || {};
SC.Store = (function () {
  var KEY = 'sc-wiiu-v1';
  var defaults = { clientId: '', apiVersion: 'v2', proxy: '', token: '', autoHistory: true,
                   liked: [], history: [], queue: [], shuffle: false, repeat: false, volume: 0.8 };
  var data;
  try { data = JSON.parse(localStorage.getItem(KEY) || 'null') || {}; } catch (e) { data = {}; }
  for (var k in defaults) if (!(k in data)) data[k] = defaults[k];
  function save() { try { localStorage.setItem(KEY, JSON.stringify(data)); } catch (e) {} }
  function dedupe(arr) { var seen = {}, out = []; arr.forEach(function (t) { if (t && t.id && !seen[t.id]) { seen[t.id] = 1; out.push(t); } }); return out; }
  return {
    get: function (k) { return data[k]; },
    set: function (k, v) { data[k] = v; save(); },
    all: function () { return data; },
    isLiked: function (id) { return data.liked.some(function (t) { return t.id === id; }); },
    toggleLike: function (track) {
      var i = -1; data.liked.forEach(function (t, idx) { if (t.id === track.id) i = idx; });
      if (i >= 0) data.liked.splice(i, 1); else data.liked.unshift(track);
      save(); return i < 0;
    },
    addHistory: function (track) { if (!data.autoHistory) return; data.history.unshift(track); data.history = dedupe(data.history).slice(0, 60); save(); },
    clearHistory: function () { data.history = []; save(); },
    setQueue: function (q) { data.queue = q || []; save(); }
  };
})();
