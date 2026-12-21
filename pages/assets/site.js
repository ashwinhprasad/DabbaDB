(function () {
  // Copy buttons on code blocks
  document.querySelectorAll('.code').forEach(function (block) {
    var pre = block.querySelector('pre');
    if (!pre || !navigator.clipboard) return;
    var btn = document.createElement('button');
    btn.type = 'button';
    btn.className = 'copy';
    btn.textContent = 'Copy';
    btn.addEventListener('click', function () {
      var text = pre.getAttribute('data-copy') || pre.innerText;
      navigator.clipboard.writeText(text.replace(/\n$/, '')).then(function () {
        btn.textContent = 'Copied';
        setTimeout(function () { btn.textContent = 'Copy'; }, 1600);
      });
    });
    block.appendChild(btn);
  });

  // Layer stack
  var stack = document.getElementById('stack');
  if (!stack) return;
  var note = document.getElementById('layer-note');
  var trace = document.getElementById('sql-trace');
  var layers = Array.prototype.slice.call(stack.querySelectorAll('.layer'));

  function show(btn) {
    layers.forEach(function (l) { l.setAttribute('aria-expanded', l === btn ? 'true' : 'false'); });
    note.querySelector('h3').textContent = btn.dataset.title;
    note.querySelector('p').textContent = btn.dataset.text;
    var a = note.querySelector('a');
    a.href = btn.dataset.href;
  }
  layers.forEach(function (l) {
    l.addEventListener('click', function () { show(l); });
    l.addEventListener('mouseenter', function () { show(l); });
  });

  // One load-time moment: a statement travels down the stack.
  var reduce = window.matchMedia('(prefers-reduced-motion: reduce)').matches;
  var steps = [
    'UPDATE t SET name = \'Zed\' WHERE id = 2;',
    'tokens, then a typed, name-resolved plan',
    'Update(SeqScan(t, id = 2))',
    'takes an IX lock on t, X lock on the row',
    'finds t in the system catalog',
    'edits the row in its slotted page',
    'page pinned in the buffer pool, written to disk'
  ];
  show(layers[0]);
  if (reduce) { trace.textContent = steps[0]; return; }
  var i = 0;
  function tick() {
    layers.forEach(function (l, n) { l.classList.toggle('lit', n === i); });
    trace.textContent = steps[i];
    i++;
    if (i < layers.length) setTimeout(tick, 650);
    else setTimeout(function () { layers.forEach(function (l) { l.classList.remove('lit'); }); }, 900);
  }
  tick();
})();

// Docs: collapse the menu on small screens, highlight the current section in "In this page"
(function () {
  var menu = document.getElementById('docs-menu');
  if (menu) menu.open = window.matchMedia('(min-width: 60rem)').matches;
  var links = Array.prototype.slice.call(document.querySelectorAll('.docs-toc a'));
  if (!links.length || !('IntersectionObserver' in window)) return;
  var map = {};
  links.forEach(function (a) { map[a.getAttribute('href').slice(1)] = a; });
  var current = null;
  var io = new IntersectionObserver(function (entries) {
    entries.forEach(function (e) {
      if (!e.isIntersecting) return;
      if (current) current.classList.remove('active');
      current = map[e.target.id];
      if (current) current.classList.add('active');
    });
  }, { rootMargin: '0px 0px -70% 0px' });
  Object.keys(map).forEach(function (id) { var el = document.getElementById(id); if (el) io.observe(el); });
})();
