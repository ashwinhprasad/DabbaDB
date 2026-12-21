// Draws hand-sketched trees (AST and plan diagrams) with rough.js.
//
// Markup: <figure class="tree-figure"> holds several <div class="tree"> elements and one
// <script type="application/json" class="tree-data"> with an array of trees, one per .tree
// in order. A node is {k: "Filter", d: "orders.total > 10", g: "a", c: [children]}:
//   k  the kind, written in handwriting      d  a detail line in monospace (optional)
//   g  colour group a|b|c|d, to show which nodes belong together or what changed
(function () {
  if (typeof rough === 'undefined') return;

  var NS = 'http://www.w3.org/2000/svg';
  var css = getComputedStyle(document.documentElement);
  function token(name, fallback) { return css.getPropertyValue(name).trim() || fallback; }

  var INK = token('--ink', '#2a2118');
  var PAPER = token('--paper', '#f6f2e6');
  var PENCIL = token('--pencil', '#3a5873');
  var HAND = token('--hand', 'Caveat, cursive');
  var MONO = token('--mono', 'monospace');
  var FILL = {
    a: token('--kraft-soft', '#e9d6b8'),
    b: '#cfdde8',
    c: '#f0cdc4',
    d: '#d3e0c4'
  };

  var KIND_PX = 22, DETAIL_PX = 12.5;
  var PAD_X = 9, PAD_Y = 7, GAP_X = 10, GAP_Y = 40, MARGIN = 10;

  var canvas = document.createElement('canvas').getContext('2d');
  function measure(text, font) { canvas.font = font; return canvas.measureText(text).width; }

  function hash(text) {
    var h = 7;
    for (var i = 0; i < text.length; i++) h = (h * 31 + text.charCodeAt(i)) | 0;
    return Math.abs(h) % 9973 + 1;
  }

  // Sizes every node, then places each parent centred over its children.
  function layout(node) {
    var kindW = measure(node.k, '700 ' + KIND_PX + 'px ' + HAND);
    var lines = node.d ? [].concat(node.d) : [];
    var detailW = Math.max.apply(null, [0].concat(lines.map(function (l) { return measure(l, DETAIL_PX + 'px ' + MONO); })));
    node.w = Math.ceil(Math.max(kindW, detailW) + PAD_X * 2);
    node.h = KIND_PX + PAD_Y * 2 + (lines.length ? lines.length * (DETAIL_PX + 3) + 1 : 0);
    var kids = node.c || [];
    kids.forEach(layout);
    var kidsW = kids.reduce(function (sum, kid) { return sum + kid.span; }, 0) + GAP_X * Math.max(0, kids.length - 1);
    node.span = Math.max(node.w, kidsW);
    node.kidsW = kidsW;
  }

  function place(node, left, top, depthHeights, depth) {
    node.x = left + (node.span - node.w) / 2;
    node.y = top;
    var kids = node.c || [];
    var x = left + (node.span - node.kidsW) / 2;
    var next = top + depthHeights[depth] + GAP_Y;
    kids.forEach(function (kid) {
      place(kid, x, next, depthHeights, depth + 1);
      x += kid.span + GAP_X;
    });
  }

  function heights(node, depth, out) {
    out[depth] = Math.max(out[depth] || 0, node.h);
    (node.c || []).forEach(function (kid) { heights(kid, depth + 1, out); });
    return out;
  }

  function el(name, attrs) {
    var e = document.createElementNS(NS, name);
    Object.keys(attrs || {}).forEach(function (k) { e.setAttribute(k, attrs[k]); });
    return e;
  }

  function describe(node, depth) {
    var line = new Array(depth + 1).join('  ') + node.k + (node.d ? ' ' + [].concat(node.d).join(' ') : '');
    return [line].concat((node.c || []).map(function (kid) { return describe(kid, depth + 1); })).join('; ');
  }

  // opts.topPad / opts.rightPad reserve room for tuple labels (node.t) that a stepper adds and removes.
  function draw(root, host, opts) {
    opts = opts || {};
    var top = MARGIN + (opts.topPad || 0);
    layout(root);
    var hs = heights(root, 0, []);
    place(root, MARGIN, top, hs, 0);
    var width = root.span + MARGIN * 2 + (opts.rightPad || 0);
    var height = hs.reduce(function (a, b) { return a + b; }, 0) + GAP_Y * (hs.length - 1) + top + MARGIN;

    var svg = el('svg', { viewBox: '0 0 ' + width + ' ' + height, width: width, role: 'img' });
    svg.setAttribute('aria-label', 'Tree: ' + describe(root, 0));
    svg.style.maxWidth = '100%';
    svg.style.height = 'auto';
    var rc = rough.svg(svg);

    function edges(node) {
      (node.c || []).forEach(function (kid) {
        var line = rc.line(node.x + node.w / 2, node.y + node.h, kid.x + kid.w / 2, kid.y,
          { stroke: INK, strokeWidth: 1.4, roughness: 1.2, seed: hash(node.k + kid.k + [].concat(kid.d || []).join()) });
        svg.appendChild(line);
        edges(kid);
      });
    }
    function boxes(node) {
      var box = rc.rectangle(node.x, node.y, node.w, node.h, {
        fill: FILL[node.g] || PAPER, fillStyle: 'solid', stroke: INK, strokeWidth: 1.8,
        roughness: 1.3, bowing: 1.2, seed: hash(node.k + [].concat(node.d || []).join() + node.x)
      });
      svg.appendChild(box);
      var cx = node.x + node.w / 2;
      var kind = el('text', { x: cx, y: node.y + PAD_Y + KIND_PX * 0.78, 'text-anchor': 'middle',
        'font-family': HAND, 'font-size': KIND_PX, 'font-weight': 700, fill: INK });
      kind.textContent = node.k;
      svg.appendChild(kind);
      [].concat(node.d || []).forEach(function (line, n) {
        var detail = el('text', { x: cx, y: node.y + PAD_Y + KIND_PX + 1 + (n + 1) * (DETAIL_PX + 3) - 3, 'text-anchor': 'middle',
          'font-family': MONO, 'font-size': DETAIL_PX, fill: INK });
        detail.textContent = line;
        svg.appendChild(detail);
      });
      (node.c || []).forEach(boxes);
    }
    // A tuple label sits beside the edge that carries the tuple up out of `node`.
    function labels(node) {
      if (node.t) {
        var label = el('text', { x: node.x + node.w / 2 + 8, y: node.y - 8, 'text-anchor': 'start',
          'font-family': HAND, 'font-size': 18, 'font-weight': 700, fill: token('--stamp', '#b5412f') });
        label.textContent = node.t;
        svg.appendChild(label);
      }
      (node.c || []).forEach(labels);
    }
    edges(root);
    boxes(root);
    labels(root);
    host.textContent = '';
    host.appendChild(svg);
    return svg;
  }

  function render() {
    document.querySelectorAll('.tree-figure').forEach(function (figure) {
      var data = figure.querySelector('script.tree-data');
      if (!data) return;
      var trees;
      try { trees = JSON.parse(data.textContent); } catch (e) { return; }
      var hosts = figure.querySelectorAll('.tree');
      trees.forEach(function (tree, i) { if (hosts[i]) draw(tree, hosts[i]); });
      figure.classList.add('drawn');
    });
  }

  var fonts = document.fonts && document.fonts.load ? Promise.all([
    document.fonts.load('700 ' + KIND_PX + 'px Caveat'),
    document.fonts.load(DETAIL_PX + 'px "JetBrains Mono"')
  ]).catch(function () {}) : Promise.resolve();
  var ready = fonts.then(function () { return document.fonts ? document.fonts.ready : null; });
  ready.then(render);
  window.DabbaTree = { draw: draw, ready: ready, measure: measure, token: token };
})();
