// Step-through diagrams: a hand-drawn stage (a tree, or a scene of boxes and arrows), a caption
// for the current step, and Prev / Next / Reset buttons.
//
// Markup (everything but the stage is in the HTML, so without JS the steps read as a list):
//   <figure class="stepper-figure">
//     <script type="application/json" class="stepper-data">{...}</script>
//     <div class="stepper-stage"></div>
//     <ol class="stepper-steps"><li>caption of step 1</li> ...</ol>
//   </figure>
//
// kind "tree":  {kind, tree, steps:[{hl:{id:group}, t:{id:"tuple"}, out:["row", ...]}], outLabel}
//   `hl` and `t` describe the whole picture for that step; `out` rows are added to the result strip.
// kind "scene": {kind, w, h, items:[...], steps:[{set:{id:{g,d,k,text,label,hide}}, out:[...]}], outLabel}
//   items are box | text | arrow; a step's `set` patches are cumulative.
(function () {
  if (typeof rough === 'undefined' || !window.DabbaTree) return;

  var NS = 'http://www.w3.org/2000/svg';
  var T = window.DabbaTree;
  var INK = T.token('--ink', '#2a2118');
  var PAPER = T.token('--paper', '#f6f2e6');
  var STAMP = T.token('--stamp', '#b5412f');
  var HAND = T.token('--hand', 'Caveat, cursive');
  var MONO = T.token('--mono', 'monospace');
  var FILL = { a: T.token('--kraft-soft', '#e9d6b8'), b: '#cfdde8', c: '#f0cdc4', d: '#d3e0c4', x: '#d9d0b8', e: '#e2d6ea', f: '#f3e4b8' };

  function el(name, attrs) {
    var e = document.createElementNS(NS, name);
    Object.keys(attrs || {}).forEach(function (k) { e.setAttribute(k, attrs[k]); });
    return e;
  }
  function hash(text) {
    var h = 11;
    for (var i = 0; i < text.length; i++) h = (h * 31 + text.charCodeAt(i)) | 0;
    return Math.abs(h) % 9973 + 1;
  }
  function clone(o) { return JSON.parse(JSON.stringify(o)); }

  // ---- tree stage ----------------------------------------------------------------------------
  function paintTree(base, step, stage) {
    var tree = clone(base);
    (function walk(n) {
      if (step.hl && step.hl[n.id]) n.g = step.hl[n.id];
      if (step.t && step.t[n.id]) n.t = step.t[n.id];
      (n.c || []).forEach(walk);
    })(tree);
    T.draw(tree, stage, { topPad: 26, rightPad: 110 });
  }

  // ---- scene stage ---------------------------------------------------------------------------
  function lines(v) { return v == null ? [] : [].concat(v); }

  function paintScene(data, upto, stage) {
    var state = {};
    data.items.forEach(function (it) { state[it.id] = clone(it); });
    for (var i = 0; i <= upto; i++) {
      var set = (data.steps[i] && data.steps[i].set) || {};
      Object.keys(set).forEach(function (id) {
        if (!state[id]) return;
        var patch = set[id];
        Object.keys(patch).forEach(function (k) { state[id][k] = patch[k]; });
      });
    }
    var svg = el('svg', { viewBox: '0 0 ' + data.w + ' ' + data.h, width: data.w, role: 'img' });
    svg.setAttribute('aria-label', data.label || 'Diagram');
    svg.style.maxWidth = '100%';
    svg.style.height = 'auto';
    var rc = rough.svg(svg);

    data.items.forEach(function (it) {
      var s = state[it.id];
      if (s.hide) return;
      var host = svg;
      if (s.href) {
        host = el('a', { href: s.href, 'class': 'map-link' });
        if (s.ext) { host.setAttribute('target', '_blank'); host.setAttribute('rel', 'noopener'); }
        var tip = el('title', {});
        tip.textContent = s.title || s.k || s.text || s.href;
        host.appendChild(tip);
        svg.appendChild(host);
      }
      if (s.type === 'box') {
        var opts = { stroke: INK, strokeWidth: s.dash ? 1.4 : 1.8, roughness: 1.2, bowing: 1, seed: hash(s.id) };
        if (s.dash) opts.strokeLineDash = [7, 6];
        if (s.g && s.g !== 'none') { opts.fill = FILL[s.g]; opts.fillStyle = 'solid'; }
        else if (!s.dash && s.g !== 'none') { opts.fill = PAPER; opts.fillStyle = 'solid'; }
        host.appendChild(rc.rectangle(s.x, s.y, s.w, s.h, opts));
        var body = lines(s.d);
        var size = s.kf || 19, mono = s.fs || 12;
        var cx = s.x + s.w / 2;
        if (s.k != null) {
          var ky = (body.length || s.top) ? s.y + size * 0.95 + 3 : s.y + s.h / 2 + size * 0.3;
          var k = el('text', { x: s.left ? s.x + 8 : cx, y: ky, 'text-anchor': s.left ? 'start' : 'middle',
            'font-family': HAND, 'font-size': size, 'font-weight': 700, fill: INK });
          k.textContent = s.k;
          host.appendChild(k);
        }
        if (s.ext) {
          var ex = el('text', { x: s.x + s.w - 6, y: s.y + 14, 'text-anchor': 'end', 'font-family': HAND, 'font-size': 15, 'font-weight': 700, fill: STAMP });
          ex.textContent = '\u2197';
          host.appendChild(ex);
        }
        body.forEach(function (line, n) {
          var ty = s.k == null ? s.y + s.h / 2 + 4 + (n - (body.length - 1) / 2) * (mono + 3) : s.y + size + 5 + (n + 1) * (mono + 3);
          var t = el('text', { x: s.left ? s.x + 8 : cx, y: ty, 'text-anchor': s.left ? 'start' : 'middle',
            'font-family': MONO, 'font-size': mono, fill: INK });
          t.textContent = line;
          host.appendChild(t);
        });
      } else if (s.type === 'text') {
        var tx = el('text', { x: s.x, y: s.y, 'text-anchor': s.anchor || 'start',
          'font-family': s.mono ? MONO : HAND, 'font-size': s.size || 18,
          'font-weight': s.mono ? 400 : 700, fill: s.color === 'stamp' ? STAMP : INK });
        tx.textContent = s.text;
        host.appendChild(tx);
      } else if (s.type === 'arrow') {
        var col = s.color === 'stamp' ? STAMP : INK;
        var ropts = { stroke: col, strokeWidth: 1.8, roughness: 1.1, seed: hash(s.id) };
        if (s.dash) ropts.strokeLineDash = [6, 5];
        host.appendChild(rc.line(s.x1, s.y1, s.x2, s.y2, ropts));
        if (s.nohead) { if (s.label) { /* label below */ } } else {
        var ang = Math.atan2(s.y2 - s.y1, s.x2 - s.x1), len = 11, spread = 0.45;
        [ang + Math.PI - spread, ang + Math.PI + spread].forEach(function (a, n) {
          host.appendChild(rc.line(s.x2, s.y2, s.x2 + len * Math.cos(a), s.y2 + len * Math.sin(a),
            { stroke: col, strokeWidth: 1.8, roughness: 0.8, seed: hash(s.id) + n }));
        });
        }
        if (s.label) {
          var lb = el('text', { x: s.lx != null ? s.lx : (s.x1 + s.x2) / 2, y: s.ly != null ? s.ly : (s.y1 + s.y2) / 2 - 6,
            'text-anchor': s.anchor || 'middle', 'font-family': HAND, 'font-size': 17, 'font-weight': 700, fill: col });
          lb.textContent = s.label;
          host.appendChild(lb);
        }
      } else if (s.type === 'poly') {
        var pc = s.color === 'stamp' ? STAMP : INK;
        var popts = { stroke: pc, strokeWidth: 1.8, roughness: 1.0, seed: hash(s.id) };
        if (s.dash) popts.strokeLineDash = [6, 5];
        host.appendChild(rc.linearPath(s.pts, popts));
        if (s.head !== false) {
          var p1 = s.pts[s.pts.length - 2], p2 = s.pts[s.pts.length - 1];
          var pang = Math.atan2(p2[1] - p1[1], p2[0] - p1[0]);
          [pang + Math.PI - 0.45, pang + Math.PI + 0.45].forEach(function (a2, n2) {
            host.appendChild(rc.line(p2[0], p2[1], p2[0] + 11 * Math.cos(a2), p2[1] + 11 * Math.sin(a2),
              { stroke: pc, strokeWidth: 1.8, roughness: 0.8, seed: hash(s.id) + n2 }));
          });
        }
        if (s.label) {
          var pl = el('text', { x: s.lx, y: s.ly, 'text-anchor': s.anchor || 'start', 'font-family': HAND,
            'font-size': s.size || 16, 'font-weight': 700, fill: pc });
          pl.textContent = s.label;
          host.appendChild(pl);
        }
      }
    });
    stage.textContent = '';
    stage.appendChild(svg);
  }

  // ---- the figure ----------------------------------------------------------------------------
  function setup(figure) {
    var script = figure.querySelector('script.stepper-data');
    var stage = figure.querySelector('.stepper-stage');
    var list = figure.querySelector('.stepper-steps');
    if (!script || !stage) return;
    var data;
    try { data = JSON.parse(script.textContent); } catch (e) { return; }
    if (data.static) {            // a plain picture: no steps, no controls
      paintScene(data, -1, stage);
      figure.classList.add('static');
      return;
    }
    if (!list) return;
    var captions = Array.prototype.map.call(list.children, function (li) { return li.innerHTML; });
    var count = data.steps.length;
    var index = 0;

    var controls = document.createElement('div');
    controls.className = 'stepper-controls';
    controls.innerHTML = '<button type="button" class="stepper-btn" data-act="prev">&larr; Back</button>' +
      '<button type="button" class="stepper-btn primary" data-act="next">Next step &rarr;</button>' +
      '<button type="button" class="stepper-btn" data-act="reset">Start over</button>' +
      '<span class="stepper-count" aria-hidden="true"></span>';
    var say = document.createElement('div');
    say.className = 'stepper-say';
    say.setAttribute('aria-live', 'polite');
    var out = null;
    if (data.outLabel) {
      out = document.createElement('div');
      out.className = 'stepper-out';
    }
    stage.after(controls);
    controls.after(say);
    if (out) say.after(out);
    figure.classList.add('stepper-js');

    function render() {
      if (data.kind === 'tree') paintTree(data.tree, data.steps[index], stage);
      else paintScene(data, index, stage);
      say.innerHTML = '<span class="stepper-num">' + (index + 1) + '.</span> ' + captions[index];
      controls.querySelector('.stepper-count').textContent = 'step ' + (index + 1) + ' of ' + count;
      controls.querySelector('[data-act="prev"]').disabled = index === 0;
      controls.querySelector('[data-act="next"]').disabled = index === count - 1;
      if (out) {
        var rows = [];
        for (var i = 0; i <= index; i++) rows = rows.concat(data.steps[i].out || []);
        out.innerHTML = '<span class="stepper-out-label">' + data.outLabel + '</span>' +
          (rows.length ? rows.map(function (r) { return '<code>' + r.replace(/&/g, '&amp;').replace(/</g, '&lt;') + '</code>'; }).join('') : '<em>nothing yet</em>');
      }
    }
    controls.addEventListener('click', function (e) {
      var act = e.target.getAttribute && e.target.getAttribute('data-act');
      if (act === 'next' && index < count - 1) index++;
      else if (act === 'prev' && index > 0) index--;
      else if (act === 'reset') index = 0;
      else return;
      render();
    });
    render();
  }

  T.ready.then(function () {
    document.querySelectorAll('.stepper-figure').forEach(setup);
  });
})();
