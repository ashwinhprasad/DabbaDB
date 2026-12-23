// Draws the roadmap as a left-to-right, hand-sketched tree that opens and closes.
//
// Markup: <figure class="roadmap"> holds a .roadmap-stage to draw into and a nested
// <ul class="roadmap-list"> with a single root item. An item's text is its label, a nested <ul>
// its children, <small> a feature's description,
// data-g a colour group (inherited by its children) and data-open starts it open.
// Without this script the list is shown as it is.
(function () {
  var figure = document.querySelector('.roadmap');
  var tree = window.DabbaTree;
  if (!figure || !tree || typeof rough === 'undefined') return;

  var NS = 'http://www.w3.org/2000/svg';
  var INK = tree.token('--ink', '#2a2118');
  var PAPER = tree.token('--paper', '#f6f2e6');
  var HAND = tree.token('--hand', 'Caveat, cursive');
  var MONO = tree.token('--mono', 'monospace');
  var FILL = { a: '#e9d6b8', b: '#cfdde8', c: '#f0cdc4', d: '#d3e0c4', e: '#e2d6ea', f: '#f3e4b8', x: '#d9d0b8' };

  var PAD_X = 10, COL_GAP = 30, ROW_GAP = 10, MARGIN = 6;
  var SIGN_W = 18; // room for the + / - on an item that has children
  var SERIF = tree.token('--serif', 'Georgia, serif');
  var TITLE_FONT = '600 15px ' + SERIF, DESC_FONT = '400 13px ' + SERIF;
  var DESC_W = 250, DESC_LINE = 17; // descriptions wrap at this width
  var HEAD_H = 28; // the coloured title band of a feature card

  var stage = figure.querySelector('.roadmap-stage');

  function hash(text) {
    var h = 7;
    for (var i = 0; i < text.length; i++) h = (h * 31 + text.charCodeAt(i)) | 0;
    return Math.abs(h) % 9973 + 1;
  }

  function read(li, depth, group, key) {
    var label = li.firstChild.textContent.trim();
    var list = li.querySelector(':scope > ul');
    var small = li.querySelector(':scope > small');
    var node = {
      desc: small ? small.textContent.trim() : '',
      label: label, depth: depth, key: key + '/' + label,
      group: li.getAttribute('data-g') || group,
      open: depth === 0 || li.hasAttribute('data-open'),
      kids: []
    };
    if (list) {
      node.kids = Array.prototype.map.call(list.children, function (kid) {
        return read(kid, depth + 1, node.group, node.key);
      });
    }
    return node;
  }

  function each(node, fn) {
    fn(node);
    node.kids.forEach(function (kid) { each(kid, fn); });
  }

  function wrap(text) {
    var lines = [''];
    text.split(' ').forEach(function (word) {
      var last = lines[lines.length - 1];
      var next = last ? last + ' ' + word : word;
      if (last && tree.measure(next, DESC_FONT) > DESC_W) lines.push(word);
      else lines[lines.length - 1] = next;
    });
    return lines;
  }

  // Items with children are handwritten; features are a title over a short description.
  function style(node) {
    if (!node.kids.length) return { family: SERIF, size: 15, weight: 600, font: TITLE_FONT };
    var size = node.depth < 2 ? 23 : 21;
    return { family: HAND, size: size, weight: 700, font: '700 ' + size + 'px ' + HAND, h: node.depth < 2 ? 38 : 34 };
  }

  function size(node) {
    var s = style(node);
    var width = tree.measure(node.label, s.font);
    node.lines = node.desc ? wrap(node.desc) : [];
    node.lines.forEach(function (line) { width = Math.max(width, tree.measure(line, DESC_FONT)); });
    node.w = Math.ceil(width) + PAD_X * 2 + (node.depth > 0 && node.kids.length ? SIGN_W : 0);
    node.h = s.h || HEAD_H + 12 + node.lines.length * DESC_LINE;
  }

  // The root and the modules share a column each. Below a module, columns are sized to that
  // module alone, so one wide branch does not push the others out. Every item counts, open or
  // not, so nothing shifts sideways as branches open. Returns the full width.
  function columns(root) {
    var right = 0;
    each(root, size);
    var moduleW = Math.max.apply(null, root.kids.map(function (kid) { return kid.w; }));
    root.x = MARGIN;
    root.kids.forEach(function (module) {
      var widths = [];
      each(module, function (node) {
        widths[node.depth] = Math.max(widths[node.depth] || 0, node.w);
      });
      widths[1] = moduleW;
      var xs = [], x = root.x + root.w + COL_GAP;
      for (var d = 1; d < widths.length; d++) {
        xs[d] = x;
        x += widths[d] + COL_GAP;
      }
      right = Math.max(right, x - COL_GAP);
      each(module, function (node) { node.x = xs[node.depth]; });
    });
    return right + MARGIN;
  }

  // Stacks the visible leaves top to bottom and centres each open parent on its children.
  // Returns the y below the subtree.
  function place(node, top) {
    var kids = node.open ? node.kids : [];
    if (!kids.length) {
      node.y = top;
      return top + node.h;
    }
    var bottom = top;
    kids.forEach(function (kid, i) { bottom = place(kid, bottom + (i ? ROW_GAP : 0)); });
    var first = kids[0], last = kids[kids.length - 1];
    node.y = (first.y + first.h / 2 + last.y + last.h / 2) / 2 - node.h / 2;
    return Math.max(bottom, node.y + node.h);
  }

  function el(name, attrs) {
    var e = document.createElementNS(NS, name);
    Object.keys(attrs || {}).forEach(function (k) { e.setAttribute(k, attrs[k]); });
    return e;
  }

  var root = read(figure.querySelector('.roadmap-list > li'), 0, 'a', '');

  function draw() {
    var width = columns(root);
    var bottom = place(root, MARGIN);
    var visible = [];
    (function walk(node) {
      visible.push(node);
      if (node.open) node.kids.forEach(walk);
    })(root);
    var height = bottom + MARGIN;

    var svg = el('svg', { viewBox: '0 0 ' + width + ' ' + height });
    svg.style.width = '100%';
    svg.style.maxWidth = width + 'px';
    svg.style.minWidth = Math.round(width * 0.8) + 'px';
    var rc = rough.svg(svg);

    visible.forEach(function (node) {
      if (!node.open) return;
      node.kids.forEach(function (kid) {
        var x1 = node.x + node.w, y1 = node.y + node.h / 2;
        var x2 = kid.x, y2 = kid.y + kid.h / 2;
        var mid = x2 - COL_GAP / 2;
        var path = 'M ' + x1 + ' ' + y1 + ' L ' + Math.max(x1, x2 - COL_GAP) + ' ' + y1 +
          ' C ' + mid + ' ' + y1 + ', ' + mid + ' ' + y2 + ', ' + x2 + ' ' + y2;
        svg.appendChild(rc.path(path, { stroke: INK, strokeWidth: 1.2, roughness: 0.7, seed: hash(kid.key), disableMultiStroke: true }));
      });
    });

    visible.forEach(function (node) {
      var s = style(node);
      var branch = node.kids.length > 0;
      var toggles = branch && node.depth > 0;
      var g = el('g', { 'data-key': node.key });
      if (toggles) {
        g.setAttribute('class', 'roadmap-toggle');
        g.setAttribute('role', 'button');
        g.setAttribute('tabindex', '0');
        g.setAttribute('aria-expanded', String(node.open));
        g.setAttribute('aria-label', node.label);
      }
      g.appendChild(rc.rectangle(node.x, node.y, node.w, node.h, {
        fill: branch ? FILL[node.group] : PAPER, fillStyle: 'solid', stroke: INK,
        strokeWidth: branch ? 1.8 : 1.1, roughness: branch ? 1.2 : 0.8, bowing: 1.1, seed: hash(node.key)
      }));
      if (!branch) {
        g.appendChild(rc.rectangle(node.x, node.y, node.w, HEAD_H, {
          fill: FILL[node.group], fillStyle: 'solid', stroke: INK, strokeWidth: 1.1,
          roughness: 0.8, seed: hash(node.key)
        }));
      }
      var text = el('text', { x: node.x + PAD_X, y: node.y + (branch ? node.h / 2 : HEAD_H / 2), 'dominant-baseline': 'central',
        'font-family': s.family, 'font-size': s.size, 'font-weight': s.weight, fill: INK });
      text.textContent = node.label;
      g.appendChild(text);
      node.lines.forEach(function (line, i) {
        var desc = el('text', { x: node.x + PAD_X, y: node.y + HEAD_H + 15 + i * DESC_LINE, 'dominant-baseline': 'central',
          'font-family': SERIF, 'font-size': 13, fill: INK });
        desc.textContent = line;
        g.appendChild(desc);
      });
      if (toggles) {
        var sign = el('text', { x: node.x + node.w - PAD_X, y: node.y + node.h / 2, 'dominant-baseline': 'central',
          'text-anchor': 'end', 'font-family': MONO, 'font-size': 15, fill: INK, 'aria-hidden': 'true' });
        sign.textContent = node.open ? '\u2212' : '+';
        g.appendChild(sign);
        g.addEventListener('click', function () { toggle(node); });
        g.addEventListener('keydown', function (event) {
          if (event.key !== 'Enter' && event.key !== ' ') return;
          event.preventDefault();
          toggle(node);
        });
      }
      svg.appendChild(g);
    });

    var scroll = stage.scrollLeft;
    stage.textContent = '';
    stage.appendChild(svg);
    stage.scrollLeft = scroll;
  }

  // On a narrow screen a newly opened branch can be out of sight: scroll it into the stage,
  // but never so far that its parent leaves on the left.
  function reveal(node) {
    var svg = stage.querySelector('svg');
    var scale = svg.getBoundingClientRect().width / svg.viewBox.baseVal.width;
    var right = Math.max.apply(null, node.kids.map(function (kid) { return kid.x + kid.w; }));
    var wanted = Math.min((right + MARGIN) * scale - stage.clientWidth, (node.x - MARGIN) * scale);
    if (wanted > stage.scrollLeft) stage.scrollLeft = wanted;
  }

  function toggle(node) {
    var focused = document.activeElement && document.activeElement.getAttribute('data-key') === node.key;
    node.open = !node.open;
    draw();
    if (node.open) reveal(node);
    if (!focused) return;
    var again = Array.prototype.filter.call(stage.querySelectorAll('[data-key]'), function (g) {
      return g.getAttribute('data-key') === node.key;
    })[0];
    if (again) again.focus({ preventScroll: true });
  }

  figure.querySelectorAll('[data-roadmap]').forEach(function (button) {
    button.addEventListener('click', function () {
      var open = button.getAttribute('data-roadmap') === 'open';
      each(root, function (node) { node.open = open || node.depth === 0; });
      draw();
    });
  });

  var fonts = document.fonts && document.fonts.load ? Promise.all([
    document.fonts.load(TITLE_FONT), document.fonts.load(DESC_FONT)
  ]).catch(function () {}) : null;

  Promise.all([tree.ready, fonts]).then(function () {
    figure.classList.add('drawn');
    draw();
  });
})();
